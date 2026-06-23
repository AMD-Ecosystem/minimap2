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
 * gpu_align_ctx.cpp
 *
 * GPU alignment context manager.  Owns per-thread gpu_align_accum_t objects
 * (cross-read accumulator path) and the device hipMemPool.
 *
 * The accumulator path (gpu_accum.c) handles all GPU alignment work:
 * each thread accumulates reads, then flushes them through its own
 * gpu_batch_t.  The legacy worker-pool and multialign-batch paths
 * have been removed.
 */

#include <hip/hip_runtime.h>

#include <new>
#include <vector>
#include <mutex>
#include <condition_variable>

#include "gpu/gpu_align_ctx.h"
#include "mm2_align.h"
#include "mm_log.h"
#include "option.h"

static inline bool hip_ok_impl(hipError_t err, const char* file, int line, const char* func)
{
	if (err == hipSuccess) return true;
	mm_log_error("[GPU align] HIP error {} ({}) at {}:{}:{}", (int)err,
	    hipGetErrorString(err), file, line, func);
	return false;
}
#define HIP_OK(x) hip_ok_impl((x), __FILE__, __LINE__, __FUNCTION__)

struct mm_gpu_align_ctx_s {
	/* Legacy per-thread accumulators (used when pool_size == n_threads) */
	std::vector<gpu_align_accum_t*> accums;

	/* Shared accumulator pool */
	std::vector<gpu_align_accum_t*> pool;
	std::vector<bool> pool_available;
	std::mutex pool_mtx;
	std::condition_variable pool_cv;
	int pool_size;

	hipMemPool_t mem_pool;
	bool owns_pool;
	int n_threads;

	int64_t resolved_batch_max_mem;
	int resolved_batch_max_align;
	int resolved_flush_threshold;

	explicit mm_gpu_align_ctx_s(int n_threads, const mm_mapopt_t* opt)
	    : accums(n_threads, nullptr),
	      mem_pool(nullptr), owns_pool(false), n_threads(n_threads),
	      pool_size(0)
	{
		hipMemPoolProps props = {};
		props.allocType = hipMemAllocationTypePinned;
		props.location.id = 0;
		props.location.type = hipMemLocationTypeDevice;
		if (HIP_OK(hipMemPoolCreate(&mem_pool, &props))) {
			owns_pool = true;
			mm_log_debug("[GPU align] created dedicated mem pool {:p}", (void*)mem_pool);
		} else {
			HIP_OK(hipDeviceGetDefaultMemPool(&mem_pool, 0));
			owns_pool = false;
			mm_log_warn("[GPU align] fell back to default pool {:p}", (void*)mem_pool);
		}
		derive_pool_config(opt);

		if (mem_pool) {
			uint64_t threshold = 0;
			HIP_OK(hipMemPoolSetAttribute(mem_pool,
			    hipMemPoolAttrReleaseThreshold, &threshold));
		}
	}

	~mm_gpu_align_ctx_s()
	{
		mm_log_debug("[GPU align] destroying ctx: pool_size={}, pool={:p} owns={}",
		    pool_size, (void*)mem_pool, owns_pool);
		for (int i = 0; i < pool_size; i++) {
			if (pool[i]) {
				mm_log_debug("[GPU align] destroying pool accum[{}]", i);
				mm_gpu_accum_destroy(pool[i]);
			}
		}
		for (int i = 0; i < n_threads; i++) {
			if (accums[i]) {
				mm_log_debug("[GPU align] destroying legacy accum[{}]", i);
				mm_gpu_accum_destroy(accums[i]);
			}
		}
		mm_log_debug("[GPU align] all accums destroyed, calling hipDeviceSynchronize");
		HIP_OK(hipDeviceSynchronize());
		if (owns_pool && mem_pool) {
			mm_log_debug("[GPU align] destroying dedicated pool {:p}", (void*)mem_pool);
			HIP_OK(hipMemPoolDestroy(mem_pool));
		}
		mm_log_debug("[GPU align] ctx destroyed");
	}

      private:
	void derive_pool_config(const mm_mapopt_t* opt)
	{
		resolved_batch_max_mem = opt->gpu_batch_max_mem;
		resolved_batch_max_align = opt->gpu_batch_max_align;
		resolved_flush_threshold = opt->gpu_flush_threshold;

		/* Query device properties */
		hipDeviceProp_t prop;
		int n_cus = 48;
		size_t total_vram = 0;
		if (hipGetDeviceProperties(&prop, 0) == hipSuccess) {
			n_cus = prop.multiProcessorCount;
			total_vram = prop.totalGlobalMem;
		} else {
			mm_log_warn("[GPU align] hipGetDeviceProperties failed; "
				    "using compile-time defaults");
		}

		size_t free_mem = 0, total_mem = 0;
		if (hipMemGetInfo(&free_mem, &total_mem) != hipSuccess)
			free_mem = total_vram;
		size_t usable = (free_mem > 0) ? free_mem : total_vram;
		if (usable == 0)
			usable = MM_GPU_BATCH_DEFAULT_MEM * n_threads;

		int xnack_on = 0;
		(void)hipDeviceGetAttribute(&xnack_on,
		    hipDeviceAttributePageableMemoryAccess, 0);
		double util_frac = xnack_on ? MM_GPU_VRAM_UTIL_FRAC_XNACK
					    : MM_GPU_VRAM_UTIL_FRAC;
		int64_t total_budget = (int64_t)(usable * util_frac);

		/* --- Pool size --- */
		pool_size = opt->gpu_accum_pool_size;
		if (pool_size <= 0) {
			int auto_size = (int)(total_budget / MM_GPU_VRAM_BUDGET_FLOOR);
			if (auto_size < 2) auto_size = 2;
			if (auto_size > n_threads) auto_size = n_threads;
			pool_size = auto_size;
		}
		if (pool_size > n_threads) pool_size = n_threads;

		/* --- Per-accum memory budget --- */
		if (resolved_batch_max_mem <= 0) {
			int64_t mem_cap = opt->gpu_batch_max_mem_cap > 0
			    ? opt->gpu_batch_max_mem_cap
			    : MM_GPU_BATCH_MAX_MEM_CAP;
			int64_t per_accum = total_budget / pool_size;
			if (per_accum > mem_cap)
				per_accum = mem_cap;
			resolved_batch_max_mem = per_accum;
		}

		/* --- Max alignments per batch --- */
		if (resolved_batch_max_align <= 0) {
			int target = n_cus * 4;
			resolved_batch_max_align = (target > 16384) ? target : 16384;
			if (resolved_batch_max_mem < MM_GPU_VRAM_BUDGET_FLOOR) {
				double scale = (double)resolved_batch_max_mem / MM_GPU_VRAM_BUDGET_FLOOR;
				resolved_batch_max_align = (int)(resolved_batch_max_align * scale);
				if (resolved_batch_max_align < 1024)
					resolved_batch_max_align = 1024;
			}
		}

		/* --- Flush threshold --- */
		if (resolved_flush_threshold <= 0) {
			if (resolved_batch_max_mem < MM_GPU_VRAM_BUDGET_FLOOR)
				resolved_flush_threshold = resolved_batch_max_align / 4;
			else
				resolved_flush_threshold = resolved_batch_max_align / 2;
			if (resolved_flush_threshold < 512)
				resolved_flush_threshold = 512;
		}

		/* Initialize pool vectors */
		pool.resize(pool_size, nullptr);
		pool_available.resize(pool_size, true);

		/* Single consolidated log */
		mm_log_debug("[GPU align] pool_size={}, per_accum={}MB, "
			     "max_align={}, flush={}, aggregate={:.1f}GB "
			     "(VRAM={:.1f}GB free={:.1f}GB CUs={} threads={}{})",
		    pool_size,
		    (long long)(resolved_batch_max_mem / (1024 * 1024)),
		    resolved_batch_max_align,
		    resolved_flush_threshold,
		    (double)resolved_batch_max_mem * pool_size / (1024.0 * 1024 * 1024),
		    total_mem / (1024.0 * 1024 * 1024),
		    free_mem / (1024.0 * 1024 * 1024),
		    n_cus, n_threads,
		    xnack_on ? " XNACK" : "");

		if (resolved_batch_max_mem < MM_GPU_VRAM_BUDGET_FLOOR)
			mm_log_warn("[GPU align] per-accum budget {}MB < floor {}MB; "
				    "batches will be smaller",
			    (long long)(resolved_batch_max_mem / (1024 * 1024)),
			    (long long)(MM_GPU_VRAM_BUDGET_FLOOR / (1024 * 1024)));
	}
};

extern "C" {

int mm_gpu_check_available(void)
{
	int count = 0;
	hipError_t err = hipGetDeviceCount(&count);
	return (err == hipSuccess && count > 0) ? 1 : 0;
}

mm_gpu_align_ctx_t* mm_gpu_align_ctx_create(int n_threads,
    const mm_mapopt_t* opt)
{
	if (n_threads < 1) n_threads = 1;
	return new (std::nothrow) mm_gpu_align_ctx_t(n_threads, opt);
}

void mm_gpu_align_ctx_destroy(mm_gpu_align_ctx_t* ctx)
{
	delete ctx;
}

gpu_align_accum_t* mm_gpu_align_ctx_get_accum(mm_gpu_align_ctx_t* ctx,
    int tid, const mm_mapopt_t* opt, const mm_idx_t* mi)
{
	if (!ctx || tid < 0 || tid >= ctx->n_threads) return NULL;
	if (!ctx->accums[tid]) {
		ctx->accums[tid] = mm_gpu_accum_init(opt, mi, ctx->mem_pool,
		    ctx->resolved_batch_max_mem,
		    ctx->resolved_batch_max_align,
		    ctx->resolved_flush_threshold);
	}
	return ctx->accums[tid];
}

gpu_align_accum_t* mm_gpu_align_ctx_acquire_accum(mm_gpu_align_ctx_t* ctx,
    const mm_mapopt_t* opt, const mm_idx_t* mi)
{
	if (!ctx) return NULL;
	std::unique_lock<std::mutex> lock(ctx->pool_mtx);
	ctx->pool_cv.wait(lock, [&] {
		for (int i = 0; i < ctx->pool_size; i++)
			if (ctx->pool_available[i]) return true;
		return false;
	});
	for (int i = 0; i < ctx->pool_size; i++) {
		if (ctx->pool_available[i]) {
			ctx->pool_available[i] = false;
			if (!ctx->pool[i]) {
				ctx->pool[i] = mm_gpu_accum_init(opt, mi, ctx->mem_pool,
				    ctx->resolved_batch_max_mem,
				    ctx->resolved_batch_max_align,
				    ctx->resolved_flush_threshold);
				if (!ctx->pool[i]) {
					/* Lazy init failed (e.g. OOM). Release the
					 * slot so it is not permanently lost, which
					 * would eventually deadlock acquire(). */
					ctx->pool_available[i] = true;
					ctx->pool_cv.notify_one();
					return NULL;
				}
			}
			return ctx->pool[i];
		}
	}
	return NULL; /* unreachable */
}

void mm_gpu_align_ctx_release_accum(mm_gpu_align_ctx_t* ctx,
    gpu_align_accum_t* accum)
{
	if (!ctx || !accum) return;
	std::lock_guard<std::mutex> lock(ctx->pool_mtx);
	for (int i = 0; i < ctx->pool_size; i++) {
		if (ctx->pool[i] == accum) {
			ctx->pool_available[i] = true;
			ctx->pool_cv.notify_one();
			return;
		}
	}
}

void mm_gpu_align_ctx_flush_all(mm_gpu_align_ctx_t* ctx,
    mm_stage_timer_t* t_align, const mm_core_ctx_t* core_ctx)
{
	if (!ctx) return;
	/* Acquire all pool accums, flush any with pending work, release */
	for (int i = 0; i < ctx->pool_size; i++) {
		std::unique_lock<std::mutex> lock(ctx->pool_mtx);
		ctx->pool_cv.wait(lock, [&] { return ctx->pool_available[i]; });
		ctx->pool_available[i] = false;
		lock.unlock();

		/* Drain unconditionally: any accumulator with pending reads must be
		 * flushed before its originating step_t is freed. Gating this on
		 * mm_gpu_accum_should_flush() would leave sub-threshold reads pending,
		 * whose out_regs point into a step_t that is freed at end of step,
		 * causing a use-after-free on the next flush. mm_gpu_accum_flush() is
		 * a no-op when there is no pending work. */
		if (ctx->pool[i])
			mm_gpu_accum_flush(ctx->pool[i], t_align, core_ctx);

		std::lock_guard<std::mutex> rel(ctx->pool_mtx);
		ctx->pool_available[i] = true;
		ctx->pool_cv.notify_one();
	}
}

int64_t mm_gpu_align_ctx_get_mem_budget(const mm_gpu_align_ctx_t* ctx)
{
	if (!ctx) return MM_GPU_BATCH_DEFAULT_MEM;
	return ctx->resolved_batch_max_mem;
}

} // extern "C"
