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
 * Batched GPU alignment dispatcher using HIP streams.
 *
 * Accumulates mm_align_pair calls for a read into a thread-local batch, then
 * dispatches all of them as concurrent ksw_extd2_gpu kernel launches in
 * separate HIP streams.  A single hipDeviceSynchronize() waits for the entire
 * batch to finish, then CPU backtracking runs sequentially for each alignment.
 *
 * The original single-alignment kernel (ksw_extd2_gpu) is used because its
 * p-buffer layout (p[r * n_col_ * 16 + col]) is compatible with the CPU
 * ksw_backtrack implementation.  The packed kernel (ksw_extd2_gpu_packed) uses
 * a different compressed layout that is not.
 *
 * Current flush policy: one kernel launch per mm_align_pair call (N=1 batch)
 * so that results are visible immediately.  True cross-call batching requires
 * lifting the flush boundary to the step_t level (future work); the
 * infrastructure already supports N>1.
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

/* Forward declaration: original single-alignment GPU kernel.
 * Uses the same p-buffer layout as ksw_extd2_sse (r * n_col_ * 16 indexing),
 * so CPU ksw_backtrack can consume its output directly. */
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

/* Device buffers for one alignment in the batch */
struct AlignDevBufs {
    uint8_t  *qseq_d  = nullptr;
    uint8_t  *tseq_d  = nullptr;
    int8_t   *mat_d   = nullptr;
    int8_t   *u       = nullptr;
    int8_t   *v       = nullptr;
    int8_t   *x       = nullptr;
    int8_t   *y       = nullptr;
    int8_t   *x2      = nullptr;
    int8_t   *y2      = nullptr;
    int8_t   *s       = nullptr;
    int8_t   *p       = nullptr;
    int32_t  *H       = nullptr;
    int      *off_d   = nullptr;
    int      *off_r_d = nullptr;
    ksw_extz_t *ez_d  = nullptr;
    hipStream_t stream = nullptr;

    void free_all() {
        hipFree(qseq_d); hipFree(tseq_d); hipFree(mat_d);
        hipFree(u); hipFree(v); hipFree(x); hipFree(y);
        hipFree(x2); hipFree(y2); hipFree(s); hipFree(p);
        hipFree(H); hipFree(off_d); hipFree(off_r_d); hipFree(ez_d);
        if (stream) hipStreamDestroy(stream);
        *this = AlignDevBufs{};
    }
};

/* One pending alignment request */
struct AlignRequest {
    /* Input (host copies) */
    std::vector<uint8_t> qseq_rev; /* reversed query */
    std::vector<uint8_t> tseq;
    int qlen, tlen, w, zdrop, end_bonus, flag;
    int8_t m, q, e, q2, e2;
    int8_t mat[25];
    /* Derived sizes */
    int tlen_rounded; /* tlen_ * 16 */
    int qlen_rounded; /* qlen_ * 16 */
    int n_col_;
    size_t p_bytes;  /* (qlen+tlen-1)*n_col_+1)*16 */
    int n_diag;      /* qlen + tlen - 1 */
    /* Output */
    ksw_extz_t *ez;
    void *km;
};

struct AlignBatch {
    std::vector<AlignRequest> requests;
    void clear() { requests.clear(); }
    bool empty() const { return requests.empty(); }
    size_t size() const { return requests.size(); }
};

static thread_local AlignBatch tl_batch;

static void batch_push(void *km, int qlen, const uint8_t *query, int tlen,
                       const uint8_t *target, int8_t m, const int8_t *mat,
                       int8_t q, int8_t e, int8_t q2, int8_t e2,
                       int w, int zdrop, int end_bonus, int flag,
                       ksw_extz_t *ez)
{
    AlignRequest req;

    if (w < 0) w = (tlen > qlen) ? tlen : qlen;

    int tlen_ = (tlen + 15) / 16;
    int qlen_ = (qlen + 15) / 16;
    int n_col_ = (qlen < tlen) ? qlen : tlen;
    n_col_ = ((n_col_ < w + 1 ? n_col_ : w + 1) + 15) / 16 + 1;

    req.qlen        = qlen;
    req.tlen        = tlen;
    req.w           = w;
    req.zdrop       = zdrop;
    req.end_bonus   = end_bonus;
    req.flag        = flag;
    req.m           = m;
    req.q  = q;  req.e  = e;
    req.q2 = q2; req.e2 = e2;
    memcpy(req.mat, mat, 25);
    req.ez          = ez;
    req.km          = km;
    req.tlen_rounded = tlen_ * 16;
    req.qlen_rounded = qlen_ * 16;
    req.n_col_      = n_col_;
    req.p_bytes     = (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16;
    req.n_diag      = qlen + tlen - 1;

    /* Reversed query (kernel expects reversed) */
    req.qseq_rev.resize(req.qlen_rounded, 0);
    for (int i = 0; i < qlen; i++)
        req.qseq_rev[i] = query[qlen - 1 - i];

    req.tseq.resize(req.tlen_rounded, 0);
    memcpy(req.tseq.data(), target, tlen);

    /* Initialize ez — reset m_cigar/cigar to avoid stale krealloc pointer */
    ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
    ez->max = 0; ez->mqe = ez->mte = KSW_NEG_INF;
    ez->n_cigar = 0; ez->m_cigar = 0; ez->cigar = nullptr;
    ez->zdropped = 0; ez->reach_end = 0;
    ez->score = KSW_NEG_INF;

    tl_batch.requests.push_back(std::move(req));
}

static void batch_flush_impl()
{
    AlignBatch &batch = tl_batch;
    if (batch.empty()) return;

    MM_PROFILE_SCOPE_ALIGN("gpu_align_batch_flush");

    const uint32_t N = (uint32_t)batch.size();

    /* Allocate per-alignment device buffers and launch N kernels concurrently
     * in separate HIP streams. */
    std::vector<AlignDevBufs> devs(N);
    bool alloc_ok = true;

    for (uint32_t i = 0; i < N && alloc_ok; i++) {
        const AlignRequest &r = batch.requests[i];
        AlignDevBufs &d = devs[i];

        if (hipStreamCreate(&d.stream) != hipSuccess) { alloc_ok = false; break; }

        auto alloc = [&](void **ptr, size_t bytes) -> bool {
            return hipMalloc(ptr, bytes) == hipSuccess;
        };
        const bool need_cigar = !(r.flag & KSW_EZ_SCORE_ONLY);

        alloc_ok =
            alloc((void**)&d.qseq_d,  r.qlen_rounded)             &&
            alloc((void**)&d.tseq_d,  r.tlen_rounded)             &&
            alloc((void**)&d.mat_d,   25)                          &&
            alloc((void**)&d.u,       r.tlen_rounded)              &&
            alloc((void**)&d.v,       r.tlen_rounded)              &&
            alloc((void**)&d.x,       r.tlen_rounded)              &&
            alloc((void**)&d.y,       r.tlen_rounded)              &&
            alloc((void**)&d.x2,      r.tlen_rounded)              &&
            alloc((void**)&d.y2,      r.tlen_rounded)              &&
            alloc((void**)&d.s,       r.tlen_rounded)              &&
            alloc((void**)&d.p,       r.p_bytes)                   &&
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

        /* H2D transfers (async on stream) */
        hipMemcpyAsync(d.qseq_d, r.qseq_rev.data(), r.qlen_rounded,
                       hipMemcpyHostToDevice, d.stream);
        hipMemcpyAsync(d.tseq_d, r.tseq.data(),     r.tlen_rounded,
                       hipMemcpyHostToDevice, d.stream);
        hipMemcpyAsync(d.mat_d,  r.mat,              25,
                       hipMemcpyHostToDevice, d.stream);
        /* Zero s, H, and ez on device (async) */
        hipMemsetAsync(d.s,    0, r.tlen_rounded,              d.stream);
        hipMemsetAsync(d.H,    0, r.tlen_rounded * sizeof(int32_t), d.stream);
        hipMemsetAsync(d.ez_d, 0, sizeof(ksw_extz_t),          d.stream);
        hipMemsetAsync(d.qseq_d, 0, r.qlen_rounded,            d.stream); /* pad with 0 */
        hipMemsetAsync(d.tseq_d, 0, r.tlen_rounded,            d.stream);
        /* Overwrite with actual data (async after the zero) */
        hipMemcpyAsync(d.qseq_d, r.qseq_rev.data(), r.qlen,
                       hipMemcpyHostToDevice, d.stream);
        hipMemcpyAsync(d.tseq_d, r.tseq.data(),     r.tlen,
                       hipMemcpyHostToDevice, d.stream);
        hipMemcpyAsync(d.mat_d,  r.mat,              25,
                       hipMemcpyHostToDevice, d.stream);

        /* Launch kernel on its own stream */
        ksw_extd2_gpu<<<1, BLOCK_DIM, 0, d.stream>>>(
            d.u, d.v, d.x, d.y, d.x2, d.y2, d.s, d.p, d.H,
            d.off_d, d.off_r_d,
            r.qlen, d.qseq_d,
            r.tlen, d.tseq_d,
            r.m, d.mat_d,
            r.q, r.e, r.q2, r.e2, r.w, r.zdrop, r.end_bonus, r.flag,
            d.ez_d);
    }

    /* Single host-side sync: waits for all N streams */
    if (alloc_ok)
        CHECK_HIP(hipDeviceSynchronize());

    /* D2H + backtrack for each alignment */
    for (uint32_t i = 0; i < N; i++) {
        const AlignRequest &r = batch.requests[i];
        AlignDevBufs &d = devs[i];
        ksw_extz_t *ez = r.ez;

        if (!d.ez_d) {
            /* Allocation failed for this entry — leave ez with KSW_NEG_INF score */
            continue;
        }

        ksw_extz_t ez_tmp;
        if (hipMemcpy(&ez_tmp, d.ez_d, sizeof(ksw_extz_t),
                      hipMemcpyDeviceToHost) != hipSuccess) {
            continue;
        }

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
            /* D2H: backtrack arrays */
            std::vector<int8_t> h_p(r.p_bytes);
            std::vector<int>    h_off(r.n_diag), h_off_end(r.n_diag);

            if (hipMemcpy(h_p.data(),       d.p,       r.p_bytes,
                          hipMemcpyDeviceToHost) != hipSuccess) continue;
            if (hipMemcpy(h_off.data(),     d.off_d,   r.n_diag * sizeof(int),
                          hipMemcpyDeviceToHost) != hipSuccess) continue;
            if (hipMemcpy(h_off_end.data(), d.off_r_d, r.n_diag * sizeof(int),
                          hipMemcpyDeviceToHost) != hipSuccess) continue;

            int rev_cigar = !!(r.flag & KSW_EZ_REV_CIGAR);
            const uint8_t *p_host = (const uint8_t *)h_p.data();
            const int     *off    = h_off.data();
            const int     *offe   = h_off_end.data();
            const int      ncol   = r.n_col_ * 16;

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

    /* Free any remaining device buffers (e.g. if alloc failed mid-batch) */
    for (uint32_t i = 0; i < N; i++) {
        if (devs[i].stream || devs[i].ez_d)
            devs[i].free_all();
    }

    batch.clear();
}

/* ============================================================================
 * Public C-callable interface
 * ============================================================================ */

extern "C" {

/**
 * Batched drop-in replacement for ksw_extd2_gpu_wrapper.
 *
 * Pushes the alignment request and immediately flushes, because each
 * mm_align_pair call reads ez synchronously.  True cross-read batching
 * requires lifting the flush boundary to step_t level (future work).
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

    batch_push(km, qlen, query, tlen, target, m, mat,
               gapo, gape, gapo2, gape2, w, zdrop, end_bonus, flag, ez);
    batch_flush_impl();
}

/**
 * Flush pending alignment requests for the calling thread.
 * Called after mm_align_skeleton completes for a read.  No-op when batch
 * is empty.
 */
void ksw_extd2_gpu_batch_flush(void)
{
    batch_flush_impl();
}

} // extern "C"
