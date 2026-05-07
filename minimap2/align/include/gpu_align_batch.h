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
 * @file gpu_align_batch.h
 * @brief Internal types for GPU alignment cross-read batching
 *
 * Defines per-gap and per-region state structs used by the GPU
 * multialign batch path in align.c.  These are internal to the
 * alignment stage and not part of the public API.
 *
 * Implementation: align/src/align.c, align/src/gpu/gpu_align_dispatch.cpp
 */

#ifndef GPU_ALIGN_BATCH_H
#define GPU_ALIGN_BATCH_H

#include "mm2_align.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifdef HAVE_GPU_ALIGNMENT

/* Per-gap metadata for cross-read GPU batching. */
typedef struct {
	int32_t rs, qs, re, qe;
	int bw1, a_idx;
} GapMeta;

/* Per-region state spanning all 4 GPU alignment phases.
 * Created by mm_align1_gpu_submit; freed by caller after mm_align1_gpu_finish. */
typedef struct {
	/* Gap state (allocated and freed by submit/finish helpers) */
	GapMeta* gmeta;
	ksw_extz_t* ez_arr;
	int* zdrop_codes;
	int n_gaps;
	int n_sp1, n_sp2;
	/* Working coordinates — updated by finish */
	int32_t re1, qe1;
	int dropped;
	/* Pre-GPU setup state — needed by zdrop/finish phases */
	int32_t as1, cnt1;
	int extra_flag;
	int rev, rid;
	/* Back-references */
	void* km;
	const mm_mapopt_t* opt;
	const mm_idx_t* mi;
	int qlen;
	uint8_t** qseq0;
	mm_reg1_t *r, *r2;
	int n_a;
	mm128_t* a;
	mm_gpu_align_ctx_t* gpu_align_ctx;
	int tid;
} GpuAlignState;

/* Full per-region state for cross-read batching.
 * Holds pre-GPU setup state so the finalize phase can run right extension.
 * Created by mm_align1_setup; freed by mm_align1_finalize. */
typedef struct {
	/* Fields mirroring mm_align1 locals needed after GPU phases */
	int32_t rs1, qs1;
	int32_t re0, qe0;
	int32_t re1, qe1;
	int32_t bw, bw_long;
	int32_t rs, qs; /* first-anchor positions (start of gap fill) */
	int32_t re_last, qe_last; /* last-anchor positions (start of right ext) */
	int32_t as1, cnt1;
	int extra_flag;
	int rev, rid;
	int dropped;
	int is_sr, is_splice;
	int8_t mat[25];
	/* GPU sub-state (null if no GPU gaps) */
	GpuAlignState* gpu;
	/* Back-references */
	void* km;
	const mm_mapopt_t* opt;
	const mm_idx_t* mi;
	int qlen;
	uint8_t** qseq0;
	mm_reg1_t *r, *r2;
	int n_a;
	mm128_t* a;
	ksw_extz_t* ez;
	int splice_flag;
	/* rs0 for tseq/junc re-allocation in finalize */
	int32_t rs0_orig;
} Mm1RegionState;

#endif /* HAVE_GPU_ALIGNMENT */

#ifdef __cplusplus
}
#endif

#endif /* GPU_ALIGN_BATCH_H */
