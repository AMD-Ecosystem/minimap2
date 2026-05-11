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
 * @file align_gpu.h
 * @brief GPU alignment exports consumed by callers (align.c, map.c, tests).
 *
 * Two groups:
 *   - "Dispatch primitives" (gpu_align_dispatch.cpp): worker pool wrappers,
 *     multialign batch API, context lifecycle.
 *   - "High-level orchestrators" (align_gpu.cpp): per-region inline path
 *     (mm_align1_gpu_inplace) and cross-region batched skeleton
 *     (mm_align_skeleton_batched).
 *
 * Mirror of align_internal.h: this header carries the align_gpu.cpp → align.c
 * direction; align_internal.h carries the align.c → align_gpu.cpp direction.
 *
 * GPU-only header: include only from translation units that are part of the
 * GPU build, or from CPU-side code wrapped in #ifdef HAVE_GPU_ALIGNMENT.
 * Including this header in a non-GPU build will produce link errors at use
 * sites.
 */

#ifndef ALIGN_GPU_H
#define ALIGN_GPU_H

#include <stdint.h>

#include "ksw2.h"
#include "mm2_align.h" /* mm_gpu_align_ctx_t fwd typedef (and mm_idx_t, mm_mapopt_t, mm_reg1_t, mm128_t via minimap.h) */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Context-managed worker pool wrappers ---- */
void ksw_extd2_gpu_worker_wrapper(mm_gpu_align_ctx_t* ctx, void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target, int8_t m, const int8_t* mat, int8_t gapo, int8_t gape,
    int8_t gapo2, int8_t gape2, int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);
void ksw_extz2_gpu_worker_wrapper(mm_gpu_align_ctx_t* ctx, void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target, int8_t m, const int8_t* mat, int8_t gapo, int8_t gape, int w,
    int zdrop, int end_bonus, int flag, ksw_extz_t* ez);

/* ---- Multialign batch API (per-thread, indexed by tid) ---- */
void ksw_extd2_gpu_multialign_init_batch(mm_gpu_align_ctx_t* ctx, int tid, int8_t q, int8_t e,
    int8_t q2, int8_t e2, const int8_t* mat, int zdrop, int end_bonus);
void ksw_extd2_gpu_multialign_submit(mm_gpu_align_ctx_t* ctx, int tid, void* km, int qlen,
    const uint8_t* query, int tlen, const uint8_t* target, int w, ksw_extz_t* ez);
int ksw_extd2_gpu_multialign_run(mm_gpu_align_ctx_t* ctx, int tid, int flag);
const ksw_extz_t* ksw_extd2_gpu_multialign_results(mm_gpu_align_ctx_t* ctx, int tid);
void ksw_extd2_gpu_multialign_reset(mm_gpu_align_ctx_t* ctx, int tid);

/* ---- Context lifecycle ---- */
mm_gpu_align_ctx_t* mm_gpu_align_ctx_create(int n_workers, int n_threads);
void mm_gpu_align_ctx_destroy(mm_gpu_align_ctx_t* ctx);

/* ---- High-level orchestrators (defined in align_gpu.cpp) ---- */

/* Cross-region batched skeleton — collects all regions' first-pass gaps before
 * firing a single GPU run(). */
mm_reg1_t* mm_align_skeleton_batched(void* km, const mm_mapopt_t* opt, const mm_idx_t* mi,
    int qlen, const char* qstr, int* n_regs_, mm_reg1_t* regs, mm128_t* a,
    const mm_core_ctx_t* ctx, mm_gpu_align_ctx_t* gpu_align_ctx, int tid);

/* Per-region GPU multialign — runs all 4 GPU phases inline for one region.
 * On success, re1 / qe1 / dropped are written.  When n_gaps == 0 (no gaps
 * to align), this is a silent no-op leaving the out-pointers untouched.
 * On unrecoverable GPU failure (memory alloc or kernel launch error), this
 * function logs the error and calls exit(EXIT_FAILURE). */
void mm_align1_gpu_inplace(void* km, const mm_mapopt_t* opt, const mm_idx_t* mi, int qlen,
    uint8_t* qseq0[2], mm_reg1_t* r, mm_reg1_t* r2, int n_a, mm128_t* a, int extra_flag, int rev,
    int rid, int32_t as1, int32_t cnt1, int32_t rs, int32_t qs, uint8_t* tseq, int8_t* mat,
    int bw_long, int32_t* re1, int32_t* qe1, int* dropped, mm_gpu_align_ctx_t* gpu_align_ctx,
    int tid);

#ifdef __cplusplus
}
#endif

#endif /* ALIGN_GPU_H */
