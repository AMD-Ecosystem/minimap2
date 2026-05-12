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

struct mm_gpu_align_ctx_s {
	std::vector<gpu_align_accum_t*> accums;
	hipMemPool_t mem_pool;
	int n_threads;

	explicit mm_gpu_align_ctx_s(int n_threads)
	    : accums(n_threads, nullptr),
	      mem_pool(nullptr), n_threads(n_threads)
	{
		if (hipDeviceGetDefaultMemPool(&mem_pool, 0) == hipSuccess) {
			uint64_t threshold = UINT64_MAX;
			hipMemPoolSetAttribute(mem_pool,
			    hipMemPoolAttrReleaseThreshold, &threshold);
		}
	}

	~mm_gpu_align_ctx_s()
	{
		for (int i = 0; i < n_threads; i++) {
			if (accums[i]) mm_gpu_accum_destroy(accums[i]);
		}
	}
};

extern "C" {

mm_gpu_align_ctx_t* mm_gpu_align_ctx_create(int n_threads)
{
	if (n_threads < 1) n_threads = 1;
	return new (std::nothrow) mm_gpu_align_ctx_t(n_threads);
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
		ctx->accums[tid] = mm_gpu_accum_init(opt, mi, opt->gpu_flush_threshold, ctx->mem_pool);
	}
	return ctx->accums[tid];
}

} // extern "C"
