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
	std::vector<gpu_align_accum_t*> accums;
	hipMemPool_t mem_pool;
	bool owns_pool;
	int n_threads;

	int64_t resolved_batch_max_mem;
	int resolved_batch_max_align;
	int resolved_flush_threshold;

	explicit mm_gpu_align_ctx_s(int n_threads, const mm_mapopt_t* opt)
	    : accums(n_threads, nullptr),
	      mem_pool(nullptr), owns_pool(false), n_threads(n_threads)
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
		derive_config(opt);

		if (mem_pool) {
			uint64_t threshold = 0;
			HIP_OK(hipMemPoolSetAttribute(mem_pool,
			    hipMemPoolAttrReleaseThreshold, &threshold));
		}
	}

	~mm_gpu_align_ctx_s()
	{
		mm_log_debug("[GPU align] destroying ctx: {} accums, pool={:p} owns={}",
		    n_threads, (void*)mem_pool, owns_pool);
		for (int i = 0; i < n_threads; i++) {
			if (accums[i]) {
				mm_log_debug("[GPU align] destroying accum[{}]", i);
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
	void derive_config(const mm_mapopt_t* opt)
	{
		resolved_batch_max_mem = opt->gpu_batch_max_mem;
		resolved_batch_max_align = opt->gpu_batch_max_align;
		resolved_flush_threshold = opt->gpu_flush_threshold;

		bool need_auto = (resolved_batch_max_mem <= 0) || (resolved_batch_max_align <= 0) || (resolved_flush_threshold <= 0);
		if (!need_auto) return;

		hipDeviceProp_t prop;
		if (hipGetDeviceProperties(&prop, 0) != hipSuccess) {
			mm_log_warn("[GPU align] hipGetDeviceProperties failed; "
				    "using compile-time defaults");
			if (resolved_batch_max_mem <= 0)
				resolved_batch_max_mem = MM_GPU_BATCH_DEFAULT_MEM;
			if (resolved_batch_max_align <= 0)
				resolved_batch_max_align = MM_GPU_BATCH_MAX_ALIGNMENTS_DEFAULT;
			if (resolved_flush_threshold <= 0)
				resolved_flush_threshold = MM_GPU_FLUSH_THRESHOLD_DEFAULT;
			return;
		}

		int n_cus = prop.multiProcessorCount;
		size_t total_vram = prop.totalGlobalMem;

		if (resolved_batch_max_mem <= 0) {
			size_t free_mem = 0, total_mem = 0;
			if (hipMemGetInfo(&free_mem, &total_mem) != hipSuccess)
				free_mem = total_vram;
			size_t usable = (free_mem < total_vram) ? free_mem : total_vram;

			int xnack_on = 0;
			(void)hipDeviceGetAttribute(&xnack_on,
			    hipDeviceAttributePageableMemoryAccess, 0);
			double util_frac = xnack_on ? MM_GPU_VRAM_UTIL_FRAC_XNACK
						    : MM_GPU_VRAM_UTIL_FRAC;

			int64_t budget = (int64_t)(usable * util_frac);
			int64_t per_thread = budget / n_threads;
			if (per_thread > MM_GPU_BATCH_MAX_MEM_CAP)
				per_thread = MM_GPU_BATCH_MAX_MEM_CAP;
			resolved_batch_max_mem = per_thread;

			if (per_thread < MM_GPU_VRAM_BUDGET_FLOOR)
				mm_log_warn("[GPU align] per-thread VRAM budget "
					    "{:.0f}MB < floor {:.0f}MB; "
					    "alignment batches will be smaller "
					    "(total budget={:.1f}GB, threads={})",
				    per_thread / (1024.0 * 1024),
				    MM_GPU_VRAM_BUDGET_FLOOR / (1024.0 * 1024),
				    budget / (1024.0 * 1024 * 1024),
				    n_threads);

			if (xnack_on)
				mm_log_debug("[GPU align] XNACK enabled — using "
					    "reduced VRAM utilization ({:.0f}% vs {:.0f}%)",
				    util_frac * 100,
				    MM_GPU_VRAM_UTIL_FRAC * 100);
		}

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

		if (resolved_flush_threshold <= 0) {
			if (resolved_batch_max_mem < MM_GPU_VRAM_BUDGET_FLOOR)
				resolved_flush_threshold = resolved_batch_max_align / 4;
			else
				resolved_flush_threshold = resolved_batch_max_align / 2;
			if (resolved_flush_threshold < 512)
				resolved_flush_threshold = 512;
		}

		size_t free_log = 0, total_log = 0;
		(void)hipMemGetInfo(&free_log, &total_log);
		mm_log_debug("[GPU align] auto-derived config: "
			     "batch_max_mem={}MB (aggregate={:.1f}GB), max_align={}, "
			     "flush={} (VRAM={:.1f}GB, free={:.1f}GB, CUs={}, "
			     "threads={}, pool_threshold=UINT64_MAX)",
		    (long long)(resolved_batch_max_mem / (1024 * 1024)),
		    (double)resolved_batch_max_mem * n_threads / (1024.0 * 1024 * 1024),
		    resolved_batch_max_align,
		    resolved_flush_threshold,
		    total_vram / (1024.0 * 1024 * 1024),
		    free_log / (1024.0 * 1024 * 1024),
		    n_cus, n_threads);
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

int64_t mm_gpu_align_ctx_get_mem_budget(const mm_gpu_align_ctx_t* ctx)
{
	if (!ctx) return MM_GPU_BATCH_DEFAULT_MEM;
	return ctx->resolved_batch_max_mem;
}

} // extern "C"
