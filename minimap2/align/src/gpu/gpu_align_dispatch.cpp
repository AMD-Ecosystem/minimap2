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
 * gpu_align_dispatch.cpp
 *
 * Two-level GPU alignment dispatch:
 *
 * 1. GpuAlignWorkerPool (legacy single-alignment path, kept for reference)
 *    N_GPU_WORKERS worker threads each own one HIP stream.  CPU threads submit
 *    one alignment at a time and wait on a future.  Used when GPU alignment is
 *    enabled but the multialign batch path is not taken (e.g. splice mode).
 *
 * 2. Multialign batch path (Option A — the primary fast path)
 *    mm_align1 calls ksw_extd2_gpu_multialign_submit() once per gap, then
 *    ksw_extd2_gpu_multialign_run() to batch-launch all gaps in a single
 *    ksw_extd2_gpu_multialign<<<N, 64>>> kernel call.  A single
 *    hipStreamSynchronize per mm_align1 replaces N serial syncs.
 *
 *    The batch state is stored in a thread-local MultialignBatch object that
 *    grows device buffers to a per-thread high-water mark.
 *
 * p-buffer layout (both paths)
 * ----------------------------
 * p[r * n_col_ * 16 + col] — compatible with ksw_backtrack_with_gpu.
 * For the multialign path the per-alignment p slice starts at p_ps_d[bid].
 */

#include <hip/hip_runtime.h>

#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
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

/* Forward declaration of the single-affine GPU kernel. */
__global__ void ksw_extz2_gpu(
    int8_t* __restrict__ const u,
    int8_t* __restrict__ const v,
    int8_t* __restrict__ const x,
    int8_t* __restrict__ const y,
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
    int8_t q, int8_t e,
    int w, const int zdrop, const int end_bonus,
    const int flag,
    ksw_extz_t* __restrict__ const ez);

/* Forward declaration of the multi-alignment GPU kernel (Anik's Option A kernel).
 * Each block (blockIdx.x) handles one alignment independently.
 * Sequence data and DP arrays are stored contiguously; prefix-sum arrays
 * (_ps_d) give each block its slice offset. */
__launch_bounds__(64, 1)
    __global__ __attribute__((amdgpu_waves_per_eu(5, 8))) void ksw_extd2_gpu_multialign(
	int8_t* __restrict__ const u_d,
	int8_t* __restrict__ const v_d,
	int8_t* __restrict__ const x_d,
	int8_t* __restrict__ const y_d,
	int8_t* __restrict__ const x2_d,
	int8_t* __restrict__ const y2_d,
	uint8_t* __restrict__ const p_d,
	int32_t* __restrict__ const H_d,
	int* __restrict__ const off_d,
	int* __restrict__ const off_end_d,
	const int* __restrict__ const qlen_d,
	const uint8_t* __restrict__ const query_d,
	const int* __restrict__ const tlen_d,
	const uint8_t* __restrict__ const target_d,
	const int8_t* const mat_d,
	const int8_t q, const int8_t e,
	const int8_t q2, const int8_t e2,
	const int w_d, const int zdrop,
	const int end_bonus, const int flag,
	ksw_extz_t* __restrict__ const ez_d,
	const uint32_t* __restrict__ const tlen_ps_d,
	const uint32_t* __restrict__ const qlen_ps_d,
	const uint32_t* __restrict__ const p_ps_d,
	const uint32_t* __restrict__ const off_ps_d,
	const int8_t min_sc);

/* Number of GPU worker threads in the pool. */
static constexpr int N_GPU_WORKERS = 4;

/* ============================================================================
 * Option A — multialign batch infrastructure
 *
 * GapJob: one gap's alignment inputs accumulated before kernel launch.
 * MultialignBatch: thread-local device buffers + per-batch job list.
 *
 * Usage in mm_align1:
 *   1. For each gap:  ksw_extd2_gpu_multialign_submit(...)
 *   2. After all gaps: ksw_extd2_gpu_multialign_run(first_pass_flag)
 *   3. Read results:  ksw_extd2_gpu_multialign_results()
 *   4. For second-pass gaps: submit + run again with exact flag
 *   5. Clean up:      ksw_extd2_gpu_multialign_reset()
 * ============================================================================ */

struct GapJob {
	/* Reversed query (qlen elements) and target (tlen elements). */
	std::vector<uint8_t> qseq_rev;
	std::vector<uint8_t> tseq;

	int qlen, tlen, w;
	int tlen_rounded; /* ceil(tlen/16)*16 */
	int qlen_rounded; /* ceil(qlen/16)*16 */
	int n_col_;
	size_t p_bytes; /* ((qlen+tlen-1)*n_col_+1)*16 */
	int n_diag; /* qlen + tlen - 1 */

	/* Output ez written by the caller after D2H. */
	ksw_extz_t* ez;
	void* km;

	GapJob(void* km_, int qlen_, const uint8_t* query,
	    int tlen_, const uint8_t* target, int w_,
	    ksw_extz_t* ez_)
	    : qlen(qlen_), tlen(tlen_), ez(ez_), km(km_)
	{
		if (w_ < 0) w_ = (tlen_ > qlen_) ? tlen_ : qlen_;
		w = w_;

		const int tlen_b = (tlen_ + 15) / 16;
		const int qlen_b = (qlen_ + 15) / 16;
		int nc = (qlen_ < tlen_) ? qlen_ : tlen_;
		nc = ((nc < w + 1 ? nc : w + 1) + 15) / 16 + 1;

		tlen_rounded = tlen_b * 16;
		qlen_rounded = qlen_b * 16;
		n_col_ = nc;
		p_bytes = (((size_t)(qlen_ + tlen_ - 1)) * nc + 1) * 16;
		n_diag = qlen_ + tlen_ - 1;

		qseq_rev.resize(qlen_rounded, 0);
		for (int i = 0; i < qlen_; i++)
			qseq_rev[i] = query[qlen_ - 1 - i];

		tseq.resize(tlen_rounded, 0);
		memcpy(tseq.data(), target, tlen_);
	}
};

/* Device buffers for a batch of N alignments.  Contiguous layout:
 *   query_d  [sum of qlen_rounded bytes]
 *   target_d [sum of tlen_rounded bytes]
 *   u/v/x/y/x2/y2_d [sum of tlen_rounded bytes each]
 *   H_d      [sum of tlen_rounded * sizeof(int32_t)]
 *   p_d      [sum of p_bytes]
 *   off_d / off_end_d [sum of n_diag * sizeof(int)]
 *   qlen_d / tlen_d   [N * sizeof(int)]
 *   tlen_ps_d / qlen_ps_d / p_ps_d / off_ps_d  [N * sizeof(uint32_t)]
 *   ez_d     [N * sizeof(ksw_extz_t)]
 *   mat_d    [25 bytes — always] */
struct MultialignBatch {
	/* Accumulated jobs for the current batch. */
	std::vector<GapJob> jobs;

	/* Batch-wide params (constant across all gaps in one mm_align1 call). */
	int8_t q = 0, e = 0, q2 = 0, e2 = 0;
	int zdrop = 0, end_bonus = 0;
	int8_t mat[25] = {};

	/* Device buffers — grow to high-water mark, never freed mid-run. */
	uint8_t* query_d = nullptr;
	uint8_t* target_d = nullptr;
	int8_t *u_d = nullptr, *v_d = nullptr;
	int8_t *x_d = nullptr, *y_d = nullptr;
	int8_t *x2_d = nullptr, *y2_d = nullptr;
	int32_t* H_d = nullptr;
	uint8_t* p_d = nullptr;
	int* off_d = nullptr;
	int* off_end_d = nullptr;
	int* qlen_d = nullptr;
	int* tlen_d = nullptr;
	uint32_t *tlen_ps_d = nullptr, *qlen_ps_d = nullptr;
	uint32_t *p_ps_d = nullptr, *off_ps_d = nullptr;
	ksw_extz_t* ez_d = nullptr;
	int8_t* mat_d = nullptr;
	hipStream_t stream = nullptr;

	/* Host-side ez results written back after D2H. */
	std::vector<ksw_extz_t> ez_host;

	/* Capacities in bytes — all must be members so grow_buf skips realloc. */
	size_t cap_query = 0, cap_target = 0;
	size_t cap_dp = 0; /* tlen_rounded bytes for u/v/x/y/x2/y2 */
	size_t cap_v = 0, cap_x = 0, cap_y = 0, cap_x2 = 0, cap_y2 = 0;
	size_t cap_H = 0;
	size_t cap_p = 0;
	size_t cap_off = 0, cap_offe = 0; /* n_diag * sizeof(int) */
	size_t cap_meta = 0, cap_tlen = 0; /* N * sizeof(int) for qlen_d/tlen_d */
	size_t cap_ps = 0; /* N * sizeof(uint32_t) for tlen_ps */
	size_t cap_qps = 0, cap_pps = 0, cap_ops = 0;
	size_t cap_ez = 0; /* N * sizeof(ksw_extz_t) */

	bool init()
	{
		if (stream) return true;
		if (hipStreamCreate(&stream) != hipSuccess) return false;
		if (hipMalloc(&mat_d, 25) != hipSuccess) return false;
		return true;
	}

	/* Grow one device pointer to at least `need` bytes; track cap independently. */
	static bool grow_buf(void** ptr, size_t need, size_t& cap)
	{
		if (need <= cap) return true;
		hipFree(*ptr);
		*ptr = nullptr;
		if (hipMalloc(ptr, need) != hipSuccess) return false;
		cap = need;
		return true;
	}

	/* Grow device buffers to fit the accumulated jobs.  Returns false on OOM. */
	bool ensure_capacity(size_t total_q, size_t total_t, size_t total_dp,
	    size_t total_H, size_t total_p, size_t total_off,
	    size_t n_jobs)
	{
		/* Sequence buffers. */
		if (!grow_buf((void**)&query_d, total_q, cap_query)) return false;
		if (!grow_buf((void**)&target_d, total_t, cap_target)) return false;

		/* DP working arrays — each needs total_dp bytes. */
		if (!grow_buf((void**)&u_d, total_dp, cap_dp)) return false;
		if (!grow_buf((void**)&v_d, total_dp, cap_v)) return false;
		if (!grow_buf((void**)&x_d, total_dp, cap_x)) return false;
		if (!grow_buf((void**)&y_d, total_dp, cap_y)) return false;
		if (!grow_buf((void**)&x2_d, total_dp, cap_x2)) return false;
		if (!grow_buf((void**)&y2_d, total_dp, cap_y2)) return false;

		if (!grow_buf((void**)&H_d, total_H, cap_H)) return false;
		if (!grow_buf((void**)&p_d, total_p, cap_p)) return false;
		if (!grow_buf((void**)&off_d, total_off, cap_off)) return false;
		if (!grow_buf((void**)&off_end_d, total_off, cap_offe)) return false;

		/* Per-alignment scalar arrays (qlen, tlen, prefix sums, ez). */
		const size_t meta = n_jobs * sizeof(int);
		const size_t ps = n_jobs * sizeof(uint32_t);
		const size_t ez_sz = n_jobs * sizeof(ksw_extz_t);

		if (!grow_buf((void**)&qlen_d, meta, cap_meta)) return false;
		if (!grow_buf((void**)&tlen_d, meta, cap_tlen)) return false;
		if (!grow_buf((void**)&tlen_ps_d, ps, cap_ps)) return false;
		if (!grow_buf((void**)&qlen_ps_d, ps, cap_qps)) return false;
		if (!grow_buf((void**)&p_ps_d, ps, cap_pps)) return false;
		if (!grow_buf((void**)&off_ps_d, ps, cap_ops)) return false;
		if (!grow_buf((void**)&ez_d, ez_sz, cap_ez)) return false;
		return true;
	}

	void free_all()
	{
		hipFree(query_d);
		hipFree(target_d);
		hipFree(u_d);
		hipFree(v_d);
		hipFree(x_d);
		hipFree(y_d);
		hipFree(x2_d);
		hipFree(y2_d);
		hipFree(H_d);
		hipFree(p_d);
		hipFree(off_d);
		hipFree(off_end_d);
		hipFree(qlen_d);
		hipFree(tlen_d);
		hipFree(tlen_ps_d);
		hipFree(qlen_ps_d);
		hipFree(p_ps_d);
		hipFree(off_ps_d);
		hipFree(ez_d);
		hipFree(mat_d);
		if (stream) hipStreamDestroy(stream);
		*this = MultialignBatch{};
	}
};

/* One MultialignBatch per calling thread (kt_for worker). */
static thread_local MultialignBatch tl_batch;

/* ============================================================================
 * AlignTask — one alignment request with pre-computed host data and a
 * completion promise written by the worker after ez is populated.
 * ============================================================================ */

struct AlignTask {
	/* Host-side sequence data (zero-padded to rounded sizes). */
	std::vector<uint8_t> qseq_rev;
	std::vector<uint8_t> tseq;

	int qlen, tlen, w, zdrop, end_bonus, flag;
	int8_t m, q, e, q2, e2;
	bool single_affine;
	int8_t mat[25];

	/* Derived sizes computed once at construction. */
	int tlen_rounded; /* ceil(tlen/16)*16 */
	int qlen_rounded; /* ceil(qlen/16)*16 */
	int n_col_;
	size_t p_bytes; /* ((qlen+tlen-1)*n_col_+1)*16 */
	int n_diag; /* qlen + tlen - 1 */

	/* Output pointer and per-thread kalloc pool. */
	ksw_extz_t* ez;
	void* km;

	/* Signalled by the worker after ez is fully written. */
	std::promise<void> ready;

	AlignTask(void* km_, int qlen_, const uint8_t* query,
	    int tlen_, const uint8_t* target,
	    int8_t m_, const int8_t* mat_,
	    int8_t q_, int8_t e_, int8_t q2_, int8_t e2_,
	    int w_, int zdrop_, int end_bonus_, int flag_,
	    ksw_extz_t* ez_, bool single_affine_ = false)
	    : qlen(qlen_), tlen(tlen_),
	      zdrop(zdrop_), end_bonus(end_bonus_), flag(flag_),
	      m(m_), q(q_), e(e_), q2(q2_), e2(e2_),
	      single_affine(single_affine_),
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
		n_col_ = nc;
		p_bytes = (((size_t)(qlen_ + tlen_ - 1)) * nc + 1) * 16;
		n_diag = qlen_ + tlen_ - 1;

		memcpy(mat, mat_, 25);

		/* Reversed query, zero-padded to qlen_rounded. */
		qseq_rev.resize(qlen_rounded, 0);
		for (int i = 0; i < qlen_; i++)
			qseq_rev[i] = query[qlen_ - 1 - i];

		/* Target, zero-padded to tlen_rounded. */
		tseq.resize(tlen_rounded, 0);
		memcpy(tseq.data(), target, tlen_);

		/* Sentinel so the caller sees a defined state even if the worker
		 * fails before writing results. */
		ez_->max_q = ez_->max_t = ez_->mqe_t = ez_->mte_q = -1;
		ez_->max = 0;
		ez_->mqe = ez_->mte = KSW_NEG_INF;
		ez_->n_cigar = 0;
		ez_->m_cigar = 0;
		ez_->cigar = nullptr;
		ez_->zdropped = 0;
		ez_->reach_end = 0;
		ez_->score = KSW_NEG_INF;
	}
};

/* ============================================================================
 * WorkerDevBufs — device-side buffers owned by one GPU worker.
 *
 * Buffers grow to a per-worker high-water mark: hipMalloc is called only when
 * a task exceeds the current capacity, and hipFree is never called until the
 * worker shuts down.  After a short warm-up period all tasks run without any
 * device memory allocation.
 * ============================================================================ */

struct WorkerDevBufs {
	uint8_t* qseq_d = nullptr;
	uint8_t* tseq_d = nullptr;
	int8_t* mat_d = nullptr; /* always 25 bytes; allocated once in init() */
	int8_t *u = nullptr, *v = nullptr, *x = nullptr, *y = nullptr;
	int8_t *x2 = nullptr, *y2 = nullptr;
	int8_t* s = nullptr;
	int8_t* p = nullptr;
	int32_t* H = nullptr;
	int* off_d = nullptr;
	int* off_r_d = nullptr;
	ksw_extz_t* ez_d = nullptr; /* always sizeof(ksw_extz_t); allocated in init() */
	hipStream_t stream = nullptr;

	/* Current capacities (in logical units matching the field sizes). */
	int cap_qlen_rounded = 0;
	int cap_tlen_rounded = 0;
	size_t cap_p_bytes = 0;
	int cap_n_diag = 0;

	/* Create the stream and allocate the fixed-size buffers. */
	bool init()
	{
		if (hipStreamCreate(&stream) != hipSuccess) return false;
		if (hipMalloc(&ez_d, sizeof(ksw_extz_t)) != hipSuccess) return false;
		if (hipMalloc(&mat_d, 25) != hipSuccess) return false;
		return true;
	}

	/* Grow any buffer that is too small for the current task.
	 * Returns false (and leaves ez at sentinel) on allocation failure. */
	bool ensure_capacity(int qlen_rounded, int tlen_rounded,
	    size_t p_bytes, int n_diag, bool need_cigar)
	{
		if (qlen_rounded > cap_qlen_rounded) {
			hipFree(qseq_d);
			if (hipMalloc(&qseq_d, qlen_rounded) != hipSuccess) return false;
			cap_qlen_rounded = qlen_rounded;
		}

		if (tlen_rounded > cap_tlen_rounded) {
			/* Reallocate all tlen-sized buffers together. */
			auto grow = [](void** ptr, size_t bytes) -> bool {
				hipFree(*ptr);
				*ptr = nullptr;
				return hipMalloc(ptr, bytes) == hipSuccess;
			};
			if (!grow((void**)&tseq_d, tlen_rounded)) return false;
			if (!grow((void**)&u, tlen_rounded)) return false;
			if (!grow((void**)&v, tlen_rounded)) return false;
			if (!grow((void**)&x, tlen_rounded)) return false;
			if (!grow((void**)&y, tlen_rounded)) return false;
			if (!grow((void**)&x2, tlen_rounded)) return false;
			if (!grow((void**)&y2, tlen_rounded)) return false;
			if (!grow((void**)&s, tlen_rounded)) return false;
			if (!grow((void**)&H,
				(size_t)tlen_rounded * sizeof(int32_t)))
				return false;
			cap_tlen_rounded = tlen_rounded;
		}

		if (p_bytes > cap_p_bytes) {
			hipFree(p);
			if (hipMalloc(&p, p_bytes) != hipSuccess) return false;
			cap_p_bytes = p_bytes;
		}

		if (need_cigar && n_diag > cap_n_diag) {
			hipFree(off_d);
			if (hipMalloc(&off_d, (size_t)n_diag * sizeof(int)) !=
			    hipSuccess)
				return false;
			hipFree(off_r_d);
			if (hipMalloc(&off_r_d, (size_t)n_diag * sizeof(int)) !=
			    hipSuccess)
				return false;
			cap_n_diag = n_diag;
		}

		return true;
	}

	void free_all()
	{
		hipFree(qseq_d);
		hipFree(tseq_d);
		hipFree(mat_d);
		hipFree(u);
		hipFree(v);
		hipFree(x);
		hipFree(y);
		hipFree(x2);
		hipFree(y2);
		hipFree(s);
		hipFree(p);
		hipFree(H);
		hipFree(off_d);
		hipFree(off_r_d);
		hipFree(ez_d);
		if (stream) hipStreamDestroy(stream);
		*this = WorkerDevBufs{};
	}
};

/* ============================================================================
 * GpuWorker — one worker thread with its own device buffers and task queue.
 * ============================================================================ */

struct GpuWorker {
	WorkerDevBufs dev;
	std::thread thr;
	std::mutex mtx;
	std::condition_variable cv;
	std::deque<std::unique_ptr<AlignTask>> queue;
	bool stop = false;

	void start()
	{
		if (!dev.init()) {
			mm_log_error("GpuWorker: failed to initialise device buffers");
			return;
		}
		thr = std::thread([this] { run(); });
	}

	void run()
	{
		while (true) {
			std::unique_ptr<AlignTask> task;
			{
				std::unique_lock<std::mutex> lk(mtx);
				cv.wait(lk, [this] {
					return stop || !queue.empty();
				});
				if (stop && queue.empty()) break;
				task = std::move(queue.front());
				queue.pop_front();
			}
			try {
				process(*task);
				task->ready.set_value();
			} catch (...) {
				task->ready.set_exception(
				    std::current_exception());
			}
		}
		dev.free_all();
	}

	/* Execute one alignment on this worker's stream.
	 * On any GPU error ez stays at the sentinel set by AlignTask(). */
	void process(AlignTask& r)
	{
		MM_PROFILE_SCOPE_ALIGN("gpu_worker_process");

		const bool need_cigar = !(r.flag & KSW_EZ_SCORE_ONLY);

		if (!dev.ensure_capacity(r.qlen_rounded, r.tlen_rounded,
			r.p_bytes, r.n_diag, need_cigar)) {
			mm_log_error("GpuWorker: ensure_capacity failed");
			return;
		}

		/* Zero the working buffers; qseq_rev and tseq were already
		 * zero-padded in AlignTask(), so a single memcpy of the full
		 * rounded length is sufficient.
		 * p must be zeroed because the buffer is reused across alignments;
		 * stale traceback bits cause ksw_backtrack_with_gpu to follow the
		 * wrong path when the current alignment is shorter than the prior. */
		hipMemsetAsync(dev.s, 0, r.tlen_rounded, dev.stream);
		hipMemsetAsync(dev.H, 0,
		    (size_t)r.tlen_rounded * sizeof(int32_t), dev.stream);
		hipMemsetAsync(dev.ez_d, 0, sizeof(ksw_extz_t), dev.stream);
		if (dev.p) hipMemsetAsync(dev.p, 0, r.p_bytes, dev.stream);
		hipMemcpyAsync(dev.qseq_d, r.qseq_rev.data(), r.qlen_rounded,
		    hipMemcpyHostToDevice, dev.stream);
		hipMemcpyAsync(dev.tseq_d, r.tseq.data(), r.tlen_rounded,
		    hipMemcpyHostToDevice, dev.stream);
		hipMemcpyAsync(dev.mat_d, r.mat, 25,
		    hipMemcpyHostToDevice, dev.stream);

		if (r.single_affine)
			ksw_extz2_gpu<<<1, BLOCK_DIM, 0, dev.stream>>>(
			    dev.u, dev.v, dev.x, dev.y,
			    dev.s, dev.p, dev.H,
			    dev.off_d, dev.off_r_d,
			    r.qlen, dev.qseq_d,
			    r.tlen, dev.tseq_d,
			    r.m, dev.mat_d,
			    r.q, r.e,
			    r.w, r.zdrop, r.end_bonus, r.flag,
			    dev.ez_d);
		else
			ksw_extd2_gpu<<<1, BLOCK_DIM, 0, dev.stream>>>(
			    dev.u, dev.v, dev.x, dev.y, dev.x2, dev.y2,
			    dev.s, dev.p, dev.H,
			    dev.off_d, dev.off_r_d,
			    r.qlen, dev.qseq_d,
			    r.tlen, dev.tseq_d,
			    r.m, dev.mat_d,
			    r.q, r.e, r.q2, r.e2,
			    r.w, r.zdrop, r.end_bonus, r.flag,
			    dev.ez_d);

		if (hipStreamSynchronize(dev.stream) != hipSuccess) return;

		/* D2H: scalar results */
		ksw_extz_t ez_tmp;
		if (hipMemcpy(&ez_tmp, dev.ez_d, sizeof(ksw_extz_t),
			hipMemcpyDeviceToHost) != hipSuccess)
			return;

		ksw_extz_t* ez = r.ez;
		ez->max = ez_tmp.max;
		ez->zdropped = ez_tmp.zdropped;
		ez->max_q = ez_tmp.max_q;
		ez->max_t = ez_tmp.max_t;
		ez->mqe = ez_tmp.mqe;
		ez->mqe_t = ez_tmp.mqe_t;
		ez->mte = ez_tmp.mte;
		ez->mte_q = ez_tmp.mte_q;
		ez->score = ez_tmp.score;
		ez->reach_end = ez_tmp.reach_end;
		ez->n_cigar = 0;

		if (!need_cigar || !dev.p || !dev.off_d || !dev.off_r_d) return;

		/* D2H: traceback arrays, then CPU backtrack. */
		std::vector<int8_t> h_p(r.p_bytes);
		std::vector<int> h_off(r.n_diag), h_off_end(r.n_diag);

		if (hipMemcpy(h_p.data(), dev.p, r.p_bytes,
			hipMemcpyDeviceToHost) != hipSuccess)
			return;
		if (hipMemcpy(h_off.data(), dev.off_d,
			(size_t)r.n_diag * sizeof(int),
			hipMemcpyDeviceToHost) != hipSuccess)
			return;
		if (hipMemcpy(h_off_end.data(), dev.off_r_d,
			(size_t)r.n_diag * sizeof(int),
			hipMemcpyDeviceToHost) != hipSuccess)
			return;

		const int rev_cigar = !!(r.flag & KSW_EZ_REV_CIGAR);
		const uint8_t* p_host = (const uint8_t*)h_p.data();
		const int* off = h_off.data();
		const int* offe = h_off_end.data();
		const int ncol = r.n_col_ * 16;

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
};

/* ============================================================================
 * GpuAlignWorkerPool — manages N_GPU_WORKERS worker threads.
 *
 * Tasks are dispatched round-robin so concurrent CPU threads (kt_for) fill
 * different GPU streams simultaneously.
 * ============================================================================ */

class GpuAlignWorkerPool
{
      public:
	explicit GpuAlignWorkerPool(int n_workers)
	{
		workers_.resize(n_workers);
		for (auto& w : workers_) {
			w = std::make_unique<GpuWorker>();
			w->start();
		}
	}

	~GpuAlignWorkerPool()
	{
		for (auto& w : workers_) {
			{
				std::lock_guard<std::mutex> lk(w->mtx);
				w->stop = true;
			}
			w->cv.notify_one();
		}
		for (auto& w : workers_)
			if (w->thr.joinable()) w->thr.join();
	}

	std::future<void> submit(std::unique_ptr<AlignTask> task)
	{
		auto fut = task->ready.get_future();
		const uint32_t idx =
		    rr_.fetch_add(1, std::memory_order_relaxed) %
		    (uint32_t)workers_.size();
		{
			std::lock_guard<std::mutex> lk(workers_[idx]->mtx);
			workers_[idx]->queue.push_back(std::move(task));
		}
		workers_[idx]->cv.notify_one();
		return fut;
	}

      private:
	std::vector<std::unique_ptr<GpuWorker>> workers_;
	std::atomic<uint32_t> rr_{0};
};

/* Singleton: constructed on first call, destroyed at program exit. */
static GpuAlignWorkerPool& get_pool()
{
	static GpuAlignWorkerPool pool(N_GPU_WORKERS);
	return pool;
}

/* ============================================================================
 * Public C-callable interface
 * ============================================================================ */

extern "C" {

/**
 * Submit one dual-affine alignment to the worker pool and block until the
 * worker has written results into ez.  Preserves the synchronous contract
 * required by mm_align1 (ez is read immediately after return).
 */
void ksw_extd2_gpu_worker_wrapper(void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t gapo, int8_t gape,
    int8_t gapo2, int8_t gape2,
    int w, int zdrop, int end_bonus,
    int flag, ksw_extz_t* ez)
{
	if (m <= 1 || qlen <= 0 || tlen <= 0) {
		ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
		ez->max = 0;
		ez->mqe = ez->mte = KSW_NEG_INF;
		ez->n_cigar = 0;
		ez->zdropped = 0;
		ez->reach_end = 0;
		ez->score = KSW_NEG_INF;
		return;
	}

	auto task = std::make_unique<AlignTask>(
	    km, qlen, query, tlen, target, m, mat,
	    gapo, gape, gapo2, gape2,
	    w, zdrop, end_bonus, flag, ez);

	get_pool().submit(std::move(task)).wait();
}

/**
 * Submit one single-affine alignment to the worker pool and block until the
 * worker has written results into ez.
 */
void ksw_extz2_gpu_worker_wrapper(void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t gapo, int8_t gape,
    int w, int zdrop, int end_bonus,
    int flag, ksw_extz_t* ez)
{
	if (m <= 1 || qlen <= 0 || tlen <= 0) {
		ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
		ez->max = 0;
		ez->mqe = ez->mte = KSW_NEG_INF;
		ez->n_cigar = 0;
		ez->zdropped = 0;
		ez->reach_end = 0;
		ez->score = KSW_NEG_INF;
		return;
	}

	auto task = std::make_unique<AlignTask>(
	    km, qlen, query, tlen, target, m, mat,
	    gapo, gape, gapo, gape,
	    w, zdrop, end_bonus, flag, ez, true);

	get_pool().submit(std::move(task)).wait();
}

/* ============================================================================
 * Option A — multialign batch public API
 *
 * ksw_extd2_gpu_multialign_init_batch
 *   Called once at the start of mm_align1 to record the batch-wide params
 *   (scoring, zdrop, mat) that are constant across all gaps in one call.
 *
 * ksw_extd2_gpu_multialign_submit
 *   Add one gap's alignment to the thread-local batch.  Sequences are copied
 *   here; the caller's buffers are safe to modify after return.
 *
 * ksw_extd2_gpu_multialign_run
 *   Compute prefix sums, H2D transfer all jobs, launch
 *   ksw_extd2_gpu_multialign<<<N, 64>>>, hipStreamSynchronize, D2H ez.
 *   Returns the number of alignments completed (== batch size on success).
 *
 * ksw_extd2_gpu_multialign_results
 *   Return pointer to the host-side ez array written by the last run().
 *
 * ksw_extd2_gpu_multialign_reset
 *   Clear the job list so the batch can be reused for the second pass.
 * ============================================================================ */

void ksw_extd2_gpu_multialign_init_batch(
    int8_t q, int8_t e, int8_t q2, int8_t e2,
    const int8_t* mat,
    int zdrop, int end_bonus)
{
	MultialignBatch& b = tl_batch;
	b.jobs.clear();
	b.q = q;
	b.e = e;
	b.q2 = q2;
	b.e2 = e2;
	b.zdrop = zdrop;
	b.end_bonus = end_bonus;
	memcpy(b.mat, mat, 25);
}

void ksw_extd2_gpu_multialign_submit(
    void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target,
    int w, ksw_extz_t* ez)
{
	tl_batch.jobs.emplace_back(km, qlen, query, tlen, target, w, ez);
}

int ksw_extd2_gpu_multialign_run(int flag)
{
	MultialignBatch& b = tl_batch;
	const int N = (int)b.jobs.size();
	if (N == 0) return 0;

	if (!b.init()) {
		mm_log_error("MultialignBatch: stream/mat init failed");
		return 0;
	}

	/* ---- Compute prefix sums and total buffer sizes ---- */
	std::vector<uint32_t> h_tlen_ps(N), h_qlen_ps(N);
	std::vector<uint32_t> h_p_ps(N), h_off_ps(N);
	std::vector<int> h_tlen(N), h_qlen(N);

	size_t total_t = 0, total_q = 0, total_dp = 0;
	size_t total_H = 0, total_p = 0, total_off = 0;
	/* off_ps_d is used as an int* element offset in the kernel (not bytes),
	 * so track the element count separately. */
	size_t total_off_elems = 0;
	/* max bandwidth across all jobs — kernel takes a single scalar w_d. */
	int max_w = 0;

	/* First pass: accumulate everything except p (p depends on max_w). */
	for (int i = 0; i < N; i++) {
		const GapJob& j = b.jobs[i];
		h_tlen_ps[i] = (uint32_t)total_t;
		h_qlen_ps[i] = (uint32_t)total_q;
		/* off_ps_d is int* element count (kernel: off_d + offset_o_ps). */
		h_off_ps[i] = (uint32_t)total_off_elems;
		h_tlen[i] = j.tlen;
		h_qlen[i] = j.qlen;
		total_t += j.tlen_rounded;
		total_q += j.qlen_rounded;
		total_dp += j.tlen_rounded;
		total_H += (size_t)j.tlen_rounded * sizeof(int32_t);
		total_off += (size_t)j.n_diag * sizeof(int);
		total_off_elems += (size_t)j.n_diag;
		if (j.w > max_w) max_w = j.w;
	}
	/* Second pass: compute p prefix sums using max_w so the kernel's n_col
	 * matches the allocated buffer size for every alignment in the batch. */
	for (int i = 0; i < N; i++) {
		const GapJob& j = b.jobs[i];
		h_p_ps[i] = (uint32_t)total_p;
		int nc = (j.qlen < j.tlen) ? j.qlen : j.tlen;
		nc = ((nc < max_w + 1 ? nc : max_w + 1) + 15) / 16 + 1;
		total_p += (((size_t)(j.qlen + j.tlen - 1)) * nc + 1) * 16;
	}

	if (!b.ensure_capacity(total_q, total_t, total_dp,
		total_H, total_p, total_off, (size_t)N)) {
		mm_log_error("MultialignBatch: ensure_capacity failed (N=%d)", N);
		return 0;
	}

	/* ---- H2D: interleaved memcpyAsync per job ---- */
	hipMemsetAsync(b.u_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.v_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.x_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.y_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.x2_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.y2_d, 0, total_dp, b.stream);
	hipMemsetAsync(b.H_d, 0, total_H, b.stream);
	hipMemsetAsync(b.ez_d, 0, (size_t)N * sizeof(ksw_extz_t), b.stream);
	if (!(flag & KSW_EZ_SCORE_ONLY))
		hipMemsetAsync(b.p_d, 0, total_p, b.stream);

	for (int i = 0; i < N; i++) {
		const GapJob& j = b.jobs[i];
		hipMemcpyAsync(b.query_d + h_qlen_ps[i], j.qseq_rev.data(),
		    j.qlen_rounded, hipMemcpyHostToDevice, b.stream);
		hipMemcpyAsync(b.target_d + h_tlen_ps[i], j.tseq.data(),
		    j.tlen_rounded, hipMemcpyHostToDevice, b.stream);
	}

	hipMemcpyAsync(b.qlen_d, h_qlen.data(), (size_t)N * sizeof(int), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.tlen_d, h_tlen.data(), (size_t)N * sizeof(int), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.tlen_ps_d, h_tlen_ps.data(), (size_t)N * sizeof(uint32_t), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.qlen_ps_d, h_qlen_ps.data(), (size_t)N * sizeof(uint32_t), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.p_ps_d, h_p_ps.data(), (size_t)N * sizeof(uint32_t), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.off_ps_d, h_off_ps.data(), (size_t)N * sizeof(uint32_t), hipMemcpyHostToDevice, b.stream);
	hipMemcpyAsync(b.mat_d, b.mat, 25, hipMemcpyHostToDevice, b.stream);

	/* ---- Compute min_sc = min element of mat (5x5 scoring matrix) ---- */
	int8_t min_sc = b.mat[0];
	for (int k = 1; k < 25; k++)
		if (b.mat[k] < min_sc) min_sc = b.mat[k];

	/* ---- Launch: one block per alignment, 64 threads per block ---- */
	ksw_extd2_gpu_multialign<<<N, BLOCK_DIM, 0, b.stream>>>(
	    b.u_d, b.v_d, b.x_d, b.y_d, b.x2_d, b.y2_d,
	    b.p_d, b.H_d,
	    b.off_d, b.off_end_d,
	    b.qlen_d, b.query_d,
	    b.tlen_d, b.target_d,
	    b.mat_d,
	    b.q, b.e, b.q2, b.e2,
	    max_w, b.zdrop, b.end_bonus, flag,
	    b.ez_d,
	    b.tlen_ps_d, b.qlen_ps_d, b.p_ps_d, b.off_ps_d,
	    min_sc);

	if (hipStreamSynchronize(b.stream) != hipSuccess) {
		mm_log_error("MultialignBatch: kernel launch or sync failed (N=%d)", N);
		return 0;
	}

	/* ---- D2H ez results ---- */
	b.ez_host.resize(N);
	if (hipMemcpy(b.ez_host.data(), b.ez_d,
		(size_t)N * sizeof(ksw_extz_t),
		hipMemcpyDeviceToHost) != hipSuccess) {
		mm_log_error("MultialignBatch: D2H ez failed");
		return 0;
	}

	/* ---- CPU backtrack: copy scalar results into caller's ez pointers,
	 *      then run ksw_backtrack_with_gpu for traceback.
	 *      For SCORE_ONLY passes ez->n_cigar stays 0. ---- */
	const bool need_cigar = !(flag & KSW_EZ_SCORE_ONLY);

	for (int i = 0; i < N; i++) {
		const GapJob& j = b.jobs[i];
		const ksw_extz_t& src = b.ez_host[i];
		ksw_extz_t* dst = j.ez;

		dst->max = src.max;
		dst->zdropped = src.zdropped;
		dst->max_q = src.max_q;
		dst->max_t = src.max_t;
		dst->mqe = src.mqe;
		dst->mqe_t = src.mqe_t;
		dst->mte = src.mte;
		dst->mte_q = src.mte_q;
		dst->score = src.score;
		dst->reach_end = src.reach_end;
		dst->n_cigar = 0;

		if (!need_cigar) continue;

		/* D2H p and off arrays for this job.
		 * p_bytes must use max_w-based n_col to match the kernel's writes. */
		int nc_p = (j.qlen < j.tlen) ? j.qlen : j.tlen;
		nc_p = ((nc_p < max_w + 1 ? nc_p : max_w + 1) + 15) / 16 + 1;
		const size_t p_bytes = (((size_t)(j.qlen + j.tlen - 1)) * nc_p + 1) * 16;
		const int n_diag = j.n_diag;
		std::vector<int8_t> h_p(p_bytes);
		std::vector<int> h_off(n_diag), h_off_end(n_diag);

		/* p_ps is in bytes (uint8_t* arithmetic); off_ps is in int elements. */
		uint8_t* p_slice = b.p_d + h_p_ps[i];
		int* off_slice = b.off_d + h_off_ps[i];
		int* off_end_slice = b.off_end_d + h_off_ps[i];

		if (hipMemcpy(h_p.data(), p_slice,
			p_bytes, hipMemcpyDeviceToHost) != hipSuccess) continue;
		if (hipMemcpy(h_off.data(), off_slice,
			(size_t)n_diag * sizeof(int),
			hipMemcpyDeviceToHost) != hipSuccess) continue;
		if (hipMemcpy(h_off_end.data(), off_end_slice,
			(size_t)n_diag * sizeof(int),
			hipMemcpyDeviceToHost) != hipSuccess) continue;

		const int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
		const uint8_t* p_host = (const uint8_t*)h_p.data();
		const int* off = h_off.data();
		const int* offe = h_off_end.data();
		/* ncol must match what the kernel computed using max_w. */
		int nc_bt = (j.qlen < j.tlen) ? j.qlen : j.tlen;
		nc_bt = ((nc_bt < max_w + 1 ? nc_bt : max_w + 1) + 15) / 16 + 1;
		const int ncol = nc_bt * 16;

		if (!dst->zdropped && !(flag & KSW_EZ_EXTZ_ONLY)) {
			ksw_backtrack_with_gpu(j.km, 1, rev_cigar, 0,
			    p_host, off, offe, ncol,
			    j.tlen - 1, j.qlen - 1,
			    &dst->m_cigar, &dst->n_cigar, &dst->cigar);
		} else if (!dst->zdropped && (flag & KSW_EZ_EXTZ_ONLY) &&
		    dst->mqe + b.end_bonus > (int)dst->max) {
			dst->reach_end = 1;
			ksw_backtrack_with_gpu(j.km, 1, rev_cigar, 0,
			    p_host, off, offe, ncol,
			    dst->mqe_t, j.qlen - 1,
			    &dst->m_cigar, &dst->n_cigar, &dst->cigar);
		} else if (dst->max_t >= 0 && dst->max_q >= 0) {
			ksw_backtrack_with_gpu(j.km, 1, rev_cigar, 0,
			    p_host, off, offe, ncol,
			    dst->max_t, dst->max_q,
			    &dst->m_cigar, &dst->n_cigar, &dst->cigar);
		}
	}

	return N;
}

const ksw_extz_t* ksw_extd2_gpu_multialign_results(void)
{
	return tl_batch.ez_host.data();
}

void ksw_extd2_gpu_multialign_reset(void)
{
	tl_batch.jobs.clear();
	tl_batch.ez_host.clear();
}

} // extern "C"
