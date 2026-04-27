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
 * GpuAlignWorkerPool: a fixed pool of GPU worker threads for alignment.
 *
 * Design
 * ------
 * N_GPU_WORKERS worker threads each own one HIP stream and a set of device
 * buffers that grow to a per-worker high-water mark.  After warm-up there are
 * no per-alignment hipMalloc / hipFree calls.
 *
 * CPU threads (from kt_for) call ksw_extd2_gpu_batch_wrapper(), which wraps
 * the alignment parameters in an AlignTask and submits it to the pool via a
 * round-robin assignment.  submit() returns a std::future<void>; the caller
 * waits on it before reading ez, preserving the synchronous interface that
 * mm_align1 requires (z-drop reads ez between calls).
 *
 * Because multiple CPU threads can submit concurrently, multiple GPU workers
 * run kernels simultaneously on separate streams, improving CU utilisation
 * compared with the previous single-stream-per-call design.
 *
 * p-buffer layout
 * ---------------
 * ksw_extd2_gpu uses p[r * n_col_ * 16 + col], which is compatible with the
 * CPU ksw_backtrack_with_gpu implementation.
 *
 * Future work (Option A)
 * ----------------------
 * ksw_extd2_gpu_batch_flush() is currently a no-op because each submit()
 * already blocks.  In a two-pass mm_align1 restructure, submits will be
 * non-blocking and flush() will drain all in-flight tasks.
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

/* Number of GPU worker threads in the pool. */
static constexpr int N_GPU_WORKERS = 4;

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
	    ksw_extz_t* ez_)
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
void ksw_extd2_gpu_batch_wrapper(void* km, int qlen, const uint8_t* query,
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
 * No-op in the current submit-then-wait design.  Reserved for Option A
 * (two-pass mm_align1 restructure) where submits will be non-blocking and
 * this call will drain all in-flight tasks before ez results are consumed.
 */
void ksw_extd2_gpu_batch_flush(void)
{
}

} // extern "C"
