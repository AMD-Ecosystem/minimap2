// MIT License
//
// Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

/**
 * gpu_align_batch.cpp
 *
 * GpuAlignBatcher: batched GPU alignment dispatcher using HIP streams.
 *
 * Each worker thread owns a thread_local GpuAlignBatcher.  Callers push
 * alignment requests via push(); flush() dispatches all pending kernels
 * concurrently on per-alignment HIP streams and waits via per-stream
 * hipStreamSynchronize() — avoiding a device-wide stall from
 * hipDeviceSynchronize() that would block other GPU workers.
 *
 * The standard ksw_extd2_gpu kernel is used (not the packed variant) because
 * its p-buffer layout (p[r * n_col_ * 16 + col]) matches what the CPU
 * ksw_backtrack implementation expects.
 *
 * Current flush policy: ksw_extd2_gpu_batch_wrapper() flushes immediately
 * (N=1) so that ez results are synchronously available to the caller.
 * True cross-call batching requires restructuring mm_align1 into a two-pass
 * (launch / retrieve) design — tracked as future work.
 *
 * GpuAlignBatcher carries no static state, so it can also be instantiated
 * directly in a future worker-pool design where each GPU worker owns its own
 * instance with pre-allocated device memory.
 */

#include <hip/hip_runtime.h>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <vector>

#ifdef HAVE_KALLOC
#include "kalloc.h"
#endif

#include "ksw2.h"
#include "mm_log.h"
#include "mm_profiler.h"

/* Forward declaration of the standard single-alignment GPU kernel.
 * p-buffer layout: p[r * n_col_ * 16 + col] — compatible with ksw_backtrack. */
__global__ void ksw_extd2_gpu(
    int8_t* __restrict__ const u,
    int8_t* __restrict__ const v,
    int8_t* __restrict__ const x,
    int8_t* __restrict__ const y,
    int8_t* __restrict__ const x2,
    int8_t* __restrict__ const y2,
    int8_t* __restrict__ const s,
    int8_t* __restrict__ const p,
    int32_t* __restrict__ const H,
    int* __restrict__ const off,
    int* __restrict__ const off_end,
    const int qlen,
    const uint8_t* __restrict__ const query,
    const int tlen,
    const uint8_t* __restrict__ const target,
    int8_t m,
    const int8_t* __restrict__ const mat,
    int8_t q, int8_t e, int8_t q2, int8_t e2,
    int w, const int zdrop, const int end_bonus,
    const int flag,
    ksw_extz_t* __restrict__ const ez);

#define CHECK_HIP(call)                                                      \
{                                                                            \
    const hipError_t _err = (call);                                          \
    if (_err != hipSuccess) {                                                \
        mm_log_error("GPU Error in {}: {}", #call, hipGetErrorString(_err)); \
        return;                                                              \
    }                                                                        \
}

/* ============================================================================
 * AlignDevBufs — device-side buffers for one in-flight alignment
 * ============================================================================ */

struct AlignDevBufs {
    uint8_t    *qseq_d  = nullptr;
    uint8_t    *tseq_d  = nullptr;
    int8_t     *mat_d   = nullptr;
    int8_t     *u       = nullptr;
    int8_t     *v       = nullptr;
    int8_t     *x       = nullptr;
    int8_t     *y       = nullptr;
    int8_t     *x2      = nullptr;
    int8_t     *y2      = nullptr;
    int8_t     *s       = nullptr;
    int8_t     *p       = nullptr;
    int32_t    *H       = nullptr;
    int        *off_d   = nullptr;
    int        *off_r_d = nullptr;
    ksw_extz_t *ez_d    = nullptr;
    hipStream_t stream  = nullptr;

    void free_all() {
        hipFree(qseq_d); hipFree(tseq_d); hipFree(mat_d);
        hipFree(u); hipFree(v); hipFree(x); hipFree(y);
        hipFree(x2); hipFree(y2); hipFree(s); hipFree(p);
        hipFree(H); hipFree(off_d); hipFree(off_r_d); hipFree(ez_d);
        if (stream) hipStreamDestroy(stream);
        *this = AlignDevBufs{};
    }
};

/* ============================================================================
 * AlignRequest — one pending alignment with all host-side data pre-computed
 *
 * The constructor pre-computes derived sizes, reverses the query sequence,
 * zero-pads both sequences to the rounded length required by the kernel, and
 * initialises ez to a defined sentinel state before the kernel runs.
 * ============================================================================ */

struct AlignRequest {
    /* Host-side sequence data (zero-padded to rounded sizes) */
    std::vector<uint8_t> qseq_rev;
    std::vector<uint8_t> tseq;

    int    qlen, tlen, w, zdrop, end_bonus, flag;
    int8_t m, q, e, q2, e2;
    int8_t mat[25];

    /* Derived sizes computed once at construction */
    int    tlen_rounded; /* ceil(tlen/16)*16 */
    int    qlen_rounded; /* ceil(qlen/16)*16 */
    int    n_col_;
    size_t p_bytes;      /* ((qlen+tlen-1)*n_col_+1)*16 */
    int    n_diag;       /* qlen + tlen - 1 */

    /* Output pointer and memory pool */
    ksw_extz_t *ez;
    void       *km;

    AlignRequest(void *km_, int qlen_, const uint8_t *query,
                 int tlen_, const uint8_t *target,
                 int8_t m_, const int8_t *mat_,
                 int8_t q_, int8_t e_, int8_t q2_, int8_t e2_,
                 int w_, int zdrop_, int end_bonus_, int flag_,
                 ksw_extz_t *ez_)
        : qlen(qlen_), tlen(tlen_),
          zdrop(zdrop_), end_bonus(end_bonus_), flag(flag_),
          m(m_), q(q_), e(e_), q2(q2_), e2(e2_),
          ez(ez_), km(km_)
    {
        if (w_ < 0) w_ = (tlen_ > qlen_) ? tlen_ : qlen_;
        w = w_;

        const int tlen_b = (tlen_ + 15) / 16;
        const int qlen_b = (qlen_ + 15) / 16;
        int nc = (qlen_ < tlen_) ? qlen_ : tlen_;
        nc = ((nc < w + 1 ? nc : w + 1) + 15) / 16 + 1;

        tlen_rounded = tlen_b * 16;
        qlen_rounded = qlen_b * 16;
        n_col_  = nc;
        p_bytes = (((size_t)(qlen_ + tlen_ - 1)) * nc + 1) * 16;
        n_diag  = qlen_ + tlen_ - 1;

        memcpy(mat, mat_, 25);

        /* Reversed query, zero-padded to qlen_rounded */
        qseq_rev.resize(qlen_rounded, 0);
        for (int i = 0; i < qlen_; i++)
            qseq_rev[i] = query[qlen_ - 1 - i];

        /* Target, zero-padded to tlen_rounded */
        tseq.resize(tlen_rounded, 0);
        memcpy(tseq.data(), target, tlen_);

        /* Initialise ez to sentinel so callers see a defined state even if
         * flush() hasn't run yet. */
        ez_->max_q = ez_->max_t = ez_->mqe_t = ez_->mte_q = -1;
        ez_->max = 0; ez_->mqe = ez_->mte = KSW_NEG_INF;
        ez_->n_cigar = 0; ez_->m_cigar = 0; ez_->cigar = nullptr;
        ez_->zdropped = 0; ez_->reach_end = 0;
        ez_->score = KSW_NEG_INF;
    }
};

/* ============================================================================
 * GpuAlignBatcher — owns a batch of alignment requests for one thread
 * ============================================================================ */

class GpuAlignBatcher {
public:
    void push(void *km, int qlen, const uint8_t *query,
              int tlen, const uint8_t *target,
              int8_t m, const int8_t *mat,
              int8_t q, int8_t e, int8_t q2, int8_t e2,
              int w, int zdrop, int end_bonus, int flag,
              ksw_extz_t *ez)
    {
        requests_.emplace_back(km, qlen, query, tlen, target, m, mat,
                               q, e, q2, e2, w, zdrop, end_bonus, flag, ez);
    }

    void flush()
    {
        if (requests_.empty()) return;
        MM_PROFILE_SCOPE_ALIGN("gpu_align_batch_flush");

        const uint32_t N = (uint32_t)requests_.size();
        std::vector<AlignDevBufs> devs(N);
        bool alloc_ok = true;

        /* Allocate device buffers, transfer data, and launch kernels.
         * All operations are issued on each alignment's private HIP stream so
         * kernels run concurrently. */
        for (uint32_t i = 0; i < N && alloc_ok; i++) {
            const AlignRequest &r = requests_[i];
            AlignDevBufs       &d = devs[i];

            if (hipStreamCreate(&d.stream) != hipSuccess) {
                alloc_ok = false;
                break;
            }

            auto alloc = [&](void **ptr, size_t bytes) -> bool {
                return hipMalloc(ptr, bytes) == hipSuccess;
            };
            const bool need_cigar = !(r.flag & KSW_EZ_SCORE_ONLY);

            alloc_ok =
                alloc((void**)&d.qseq_d,  r.qlen_rounded)                 &&
                alloc((void**)&d.tseq_d,  r.tlen_rounded)                 &&
                alloc((void**)&d.mat_d,   25)                              &&
                alloc((void**)&d.u,       r.tlen_rounded)                  &&
                alloc((void**)&d.v,       r.tlen_rounded)                  &&
                alloc((void**)&d.x,       r.tlen_rounded)                  &&
                alloc((void**)&d.y,       r.tlen_rounded)                  &&
                alloc((void**)&d.x2,      r.tlen_rounded)                  &&
                alloc((void**)&d.y2,      r.tlen_rounded)                  &&
                alloc((void**)&d.s,       r.tlen_rounded)                  &&
                alloc((void**)&d.p,       r.p_bytes)                       &&
                alloc((void**)&d.H,       r.tlen_rounded * sizeof(int32_t)) &&
                alloc((void**)&d.ez_d,    sizeof(ksw_extz_t));

            if (alloc_ok && need_cigar) {
                alloc_ok =
                    alloc((void**)&d.off_d,   r.n_diag * sizeof(int)) &&
                    alloc((void**)&d.off_r_d, r.n_diag * sizeof(int));
            }

            if (!alloc_ok) {
                mm_log_error("GPU align batch: hipMalloc failed for alignment {}", i);
                break;
            }

            /* Zero working buffers; qseq_rev and tseq are already zero-padded
             * to rounded size in the AlignRequest constructor, so a single
             * memcpy of the full rounded length is sufficient. */
            hipMemsetAsync(d.s,      0, r.tlen_rounded,                   d.stream);
            hipMemsetAsync(d.H,      0, r.tlen_rounded * sizeof(int32_t), d.stream);
            hipMemsetAsync(d.ez_d,   0, sizeof(ksw_extz_t),               d.stream);
            hipMemcpyAsync(d.qseq_d, r.qseq_rev.data(), r.qlen_rounded,
                           hipMemcpyHostToDevice, d.stream);
            hipMemcpyAsync(d.tseq_d, r.tseq.data(),     r.tlen_rounded,
                           hipMemcpyHostToDevice, d.stream);
            hipMemcpyAsync(d.mat_d,  r.mat,              25,
                           hipMemcpyHostToDevice, d.stream);

            ksw_extd2_gpu<<<1, BLOCK_DIM, 0, d.stream>>>(
                d.u, d.v, d.x, d.y, d.x2, d.y2, d.s, d.p, d.H,
                d.off_d, d.off_r_d,
                r.qlen, d.qseq_d,
                r.tlen, d.tseq_d,
                r.m, d.mat_d,
                r.q, r.e, r.q2, r.e2, r.w, r.zdrop, r.end_bonus, r.flag,
                d.ez_d);
        }

        /* Per-stream sync: waits for each kernel individually without stalling
         * other GPU workers on the device. */
        for (uint32_t i = 0; i < N; i++) {
            if (devs[i].stream)
                hipStreamSynchronize(devs[i].stream);
        }

        /* D2H + CPU backtracking for each alignment */
        for (uint32_t i = 0; i < N; i++) {
            const AlignRequest &r = requests_[i];
            AlignDevBufs       &d = devs[i];
            ksw_extz_t         *ez = r.ez;

            if (!d.ez_d) continue;

            ksw_extz_t ez_tmp;
            if (hipMemcpy(&ez_tmp, d.ez_d, sizeof(ksw_extz_t),
                          hipMemcpyDeviceToHost) != hipSuccess)
                continue;

            ez->max       = ez_tmp.max;
            ez->zdropped  = ez_tmp.zdropped;
            ez->max_q     = ez_tmp.max_q;
            ez->max_t     = ez_tmp.max_t;
            ez->mqe       = ez_tmp.mqe;
            ez->mqe_t     = ez_tmp.mqe_t;
            ez->mte       = ez_tmp.mte;
            ez->mte_q     = ez_tmp.mte_q;
            ez->score     = ez_tmp.score;
            ez->reach_end = ez_tmp.reach_end;
            ez->n_cigar   = 0;

            if (!(r.flag & KSW_EZ_SCORE_ONLY) && d.p && d.off_d && d.off_r_d) {
                std::vector<int8_t> h_p(r.p_bytes);
                std::vector<int>    h_off(r.n_diag), h_off_end(r.n_diag);

                if (hipMemcpy(h_p.data(),       d.p,       r.p_bytes,
                              hipMemcpyDeviceToHost) != hipSuccess) { d.free_all(); continue; }
                if (hipMemcpy(h_off.data(),     d.off_d,   r.n_diag * sizeof(int),
                              hipMemcpyDeviceToHost) != hipSuccess) { d.free_all(); continue; }
                if (hipMemcpy(h_off_end.data(), d.off_r_d, r.n_diag * sizeof(int),
                              hipMemcpyDeviceToHost) != hipSuccess) { d.free_all(); continue; }

                const int      rev_cigar = !!(r.flag & KSW_EZ_REV_CIGAR);
                const uint8_t *p_host    = (const uint8_t *)h_p.data();
                const int     *off       = h_off.data();
                const int     *offe      = h_off_end.data();
                const int      ncol      = r.n_col_ * 16;

                if (!ez->zdropped && !(r.flag & KSW_EZ_EXTZ_ONLY)) {
                    ksw_backtrack_with_gpu(r.km, 1, rev_cigar, 0,
                        p_host, off, offe, ncol,
                        r.tlen - 1, r.qlen - 1,
                        &ez->m_cigar, &ez->n_cigar, &ez->cigar);
                } else if (!ez->zdropped && (r.flag & KSW_EZ_EXTZ_ONLY) &&
                           ez->mqe + r.end_bonus > (int)ez->max) {
                    ez->reach_end = 1;
                    ksw_backtrack_with_gpu(r.km, 1, rev_cigar, 0,
                        p_host, off, offe, ncol,
                        ez->mqe_t, r.qlen - 1,
                        &ez->m_cigar, &ez->n_cigar, &ez->cigar);
                } else if (ez->max_t >= 0 && ez->max_q >= 0) {
                    ksw_backtrack_with_gpu(r.km, 1, rev_cigar, 0,
                        p_host, off, offe, ncol,
                        ez->max_t, ez->max_q,
                        &ez->m_cigar, &ez->n_cigar, &ez->cigar);
                }
            }

            d.free_all();
        }

        /* Free device buffers for any slots not freed during D2H loop
         * (e.g. allocation failed mid-batch). */
        for (uint32_t i = 0; i < N; i++) {
            if (devs[i].stream || devs[i].ez_d)
                devs[i].free_all();
        }

        requests_.clear();
    }

    bool empty() const { return requests_.empty(); }

private:
    std::vector<AlignRequest> requests_;
};

/* One GpuAlignBatcher per worker thread.  The class carries no static state
 * and can be instantiated directly in a future worker-pool design. */
static thread_local GpuAlignBatcher tl_batcher;

/* ============================================================================
 * Public C-callable interface
 * ============================================================================ */

extern "C" {

/**
 * Drop-in replacement for ksw_extd2_gpu_wrapper.
 *
 * Pushes the alignment and flushes immediately (N=1) so that ez is populated
 * before returning.  True cross-call batching requires restructuring mm_align1
 * into a two-pass (launch / retrieve) design — tracked as future work.
 */
void ksw_extd2_gpu_batch_wrapper(void *km, int qlen, const uint8_t *query,
                                  int tlen, const uint8_t *target,
                                  int8_t m, const int8_t *mat,
                                  int8_t gapo, int8_t gape,
                                  int8_t gapo2, int8_t gape2,
                                  int w, int zdrop, int end_bonus,
                                  int flag, ksw_extz_t *ez)
{
    if (m <= 1 || qlen <= 0 || tlen <= 0) {
        ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
        ez->max = 0; ez->mqe = ez->mte = KSW_NEG_INF;
        ez->n_cigar = 0; ez->zdropped = 0; ez->reach_end = 0;
        ez->score = KSW_NEG_INF;
        return;
    }

    tl_batcher.push(km, qlen, query, tlen, target, m, mat,
                    gapo, gape, gapo2, gape2, w, zdrop, end_bonus, flag, ez);
    tl_batcher.flush();
}

/**
 * Flush any pending alignment requests for the calling thread.
 * Called after mm_align_skeleton completes for a read.  No-op when empty.
 */
void ksw_extd2_gpu_batch_flush(void)
{
    tl_batcher.flush();
}

} // extern "C"
