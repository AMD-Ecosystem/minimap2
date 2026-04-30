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

#ifndef _PLUTILS_H_
#define _PLUTILS_H_

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kalloc.h"
#include "minimap.h"
#include "mm2_seed.h"    /* For collect_seed_hits, collect_seed_hits_heap wrappers */
#include "misc.h"        /* For radix_sort_128x */
#include "chain_read.h"

/* Chaining Options */

typedef struct {
    int max_iter, max_dist_x, max_dist_y, max_skip, bw, min_cnt, min_score,
        is_cdna, n_seg;
    float chn_pen_gap, chn_pen_skip;
} Misc;

typedef struct seg_t {
    size_t start_idx;
    size_t end_idx;
//DEBUG: used for debug plchain_cal_long_seg_range_dis LONG_SEG_RANGE_DIS
#ifdef DEBUG_VERBOSE 
    size_t start_segid;
    size_t end_segid;
#endif // DEBUG_VERBOSE
} seg_t;

// Build Misc structure with chaining parameters
static inline Misc build_misc(const mm_idx_t *mi, const mm_mapopt_t *opt, const int64_t qlen_sum, const int n_seg) {
    int max_chain_gap_qry, max_chain_gap_ref, is_splice = !!(opt->flag & MM_F_SPLICE), is_sr = !!(opt->flag & MM_F_SR);
    float chn_pen_gap, chn_pen_skip;

    // set max chaining gap on the query and the reference sequence
    if (is_sr)
        max_chain_gap_qry = qlen_sum > opt->max_gap ? qlen_sum : opt->max_gap;
    else
        max_chain_gap_qry = opt->max_gap;
    if (opt->max_gap_ref > 0) {
        max_chain_gap_ref = opt->max_gap_ref; // always honor mm_mapopt_t::max_gap_ref if set
    } else if (opt->max_frag_len > 0) {
        max_chain_gap_ref = opt->max_frag_len - qlen_sum;
        if (max_chain_gap_ref < opt->max_gap) max_chain_gap_ref = opt->max_gap;
    } else
        max_chain_gap_ref = opt->max_gap;

    chn_pen_gap = opt->chain_gap_scale * 0.01 * mi->k;
    chn_pen_skip = opt->chain_skip_scale * 0.01 * mi->k;

    Misc misc;
    misc.max_iter = opt->max_chain_iter;
    misc.max_dist_y = max_chain_gap_qry;
    misc.max_dist_x = max_chain_gap_ref;
    misc.max_skip = opt->max_chain_skip;
    misc.bw = opt->bw;
    misc.min_cnt = opt->min_cnt;
    misc.min_score = opt->min_chain_score;
    misc.is_cdna = is_splice;
    misc.n_seg = n_seg;
    misc.chn_pen_gap = chn_pen_gap;
    misc.chn_pen_skip = chn_pen_skip;

    return misc;
}

/* GPU stream configuration - all values parsed from a JSON config file.
 * Can also be constructed directly (e.g. in tests) to avoid file I/O. */
typedef struct {
    // batch config
    int min_n;                    // queries with fewer anchors go to CPU
    size_t max_total_n;           // max anchors per micro batch (0 = auto-detect)
    int max_read;                 // max reads per micro batch (0 = auto-detect)
    size_t long_seg_buffer_size;  // max anchors in long segment buffer
    size_t avg_read_n;            // avg anchors per read (used when auto-detecting)

    // range kernel config
    int range_blockdim;
    int range_cut_check_anchors;
    int range_anchor_per_block;

    // score kernel config
    int score_micro_batch;
    int score_mid_blockdim;
    int score_short_griddim;
    int score_long_griddim;
    int score_mid_griddim;
    int score_long_seg_cutoff;
    int score_mid_seg_cutoff;
} gpu_stream_config_t;

#ifdef __cplusplus
extern "C" {
#endif // __cplusplus

/* Opaque GPU chaining context handle.
 * Real definition lives in plmem.cuh; non-chain TUs see only the typedef. */
typedef struct mm_gpu_chain_ctx_s gpu_chain_ctx_t;

/* Heap allocate / free a zeroed gpu_chain_ctx_t. Used by
 * mm_gpu_chain_ctx_create (in C-only map.c, which cannot sizeof the
 * opaque struct because cudaDeviceProp / pthread_* live in HIP-only
 * headers). gpu_chain_init must be called before the ctx is used;
 * gpu_chain_free returns it to a zeroed state, after which gpu_chain_dealloc
 * frees the struct itself. dealloc is NULL-safe. */
gpu_chain_ctx_t *gpu_chain_alloc(void);
void             gpu_chain_dealloc(gpu_chain_ctx_t *ctx);

// configuration parsing (file path -> config struct)
gpu_stream_config_t parse_gpu_config(const char *gpu_config_file);
// initialization and cleanup
//
// gpu_chain_init now owns the post-derivation batch sizing on the ctx; the
// previous size_t*/int*/int* out-parameters that wrote back into
// mm_mapopt_t::gpu_chain_* are gone. Callers that need those values read them
// via the getters below (gpu_chain_ctx_max_anchors / _max_reads / _min_n).
//
// init no longer touches device __constant__ memory; the chaining Misc
// parameters are uploaded lazily on the first gpu_chain_submit via the
// per-device cache, so init does not need a Misc argument at all.
void gpu_chain_init(gpu_chain_ctx_t *ctx, const gpu_stream_config_t *config,
                    int n_threads, int n_gpu_workers);
void gpu_chain_finish(gpu_chain_ctx_t *ctx, const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t **batches,
                        int *num_reads, int num_batch, void *km);  // for stream_gpu
void gpu_chain_free(gpu_chain_ctx_t *ctx, int n_threads); // for stream_gpu free pinned memory
// chaining method
void gpu_chain_submit(gpu_chain_ctx_t *ctx, const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t **in_arr_ptr, int *n_read_ptr, int thread_id, void* km);

// Internal getters used by map.c so the chaining pipeline can size per-thread
// batches without touching mm_mapopt_t::gpu_chain_* (which gpu_chain_init no
// longer writes). NULL ctx returns 0 (CPU-only fast path).
size_t gpu_chain_ctx_max_anchors(const gpu_chain_ctx_t *ctx);
int    gpu_chain_ctx_max_reads  (const gpu_chain_ctx_t *ctx);
int    gpu_chain_ctx_min_n      (const gpu_chain_ctx_t *ctx);

// Pool dimensions resolved by plmem_stream_initialize -- exposed for tests
// that exercise the worker pool with explicit n_threads / n_gpu_workers and
// want to assert the values stuck. NULL ctx returns 0.
int    gpu_chain_ctx_n_workers  (const gpu_chain_ctx_t *ctx);
int    gpu_chain_ctx_n_threads  (const gpu_chain_ctx_t *ctx);

/* Per-device constant-memory upload + cache. See plconst.cu for details.
 *
 * gpu_chain_apply_constants(ctx, misc):
 *   Acquires the per-device reader-writer lock and ensures the device-side
 *   __constant__ memory matches `misc` (plus the cutoff fields read off ctx).
 *   The lock is RETAINED on return so the caller's subsequent kernel launches
 *   are protected from concurrent constant uploads on the same device.
 *
 *   Behaviour:
 *     - NULL ctx -> no lock taken; returns false.
 *     - Cache HIT (params already resident): read lock acquired and held;
 *       returns true. Concurrent same-params submitters all hold the read
 *       lock simultaneously and queue their kernels in parallel.
 *     - Cache MISS: write lock acquired, cudaMemcpyToSymbol for every
 *       relevant field, cache updated, write lock held; returns true.
 *
 *   In ALL non-NULL cases the caller MUST call gpu_chain_release_constants
 *   AFTER plchain_cal_score_async has finished queueing kernels (which
 *   ends with cudaEventRecord(w->stopevent, w->cudastream)). The HIT path
 *   holds the lock across queueing too because plchain_cal_score_async
 *   includes host-blocking cudaStreamSynchronize calls during which a
 *   concurrent miss-upload from another ctx with different params could
 *   otherwise overwrite the constants before our long kernel is queued.
 *
 *   Compile with -DMM_GPU_CHAIN_CONST_CACHE=0 to disable the read-lock
 *   fast path (every submit takes the write path under the rwlock).
 *
 * gpu_chain_release_constants(ctx):
 *   Releases whichever side of the rwlock was acquired by apply_constants.
 *   pthread_rwlock_unlock handles both readers and writers; no state needed.
 *
 * mm_gpu_chain_const_upload_count: process-wide atomic counter of
 *   miss-path uploads since process start; used by tests.
 */
bool gpu_chain_apply_constants(const gpu_chain_ctx_t *ctx, Misc misc);
void gpu_chain_release_constants(const gpu_chain_ctx_t *ctx);
uint64_t mm_gpu_chain_const_upload_count(void);

/* Maximum number of concurrent CUDA/HIP devices supported by the per-device
 * cache + rwlock array. Asserted at gpu_chain_init time. The static
 * PTHREAD_RWLOCK_INITIALIZER list in plconst.cu is sized to this constant;
 * extend the list there if you raise this. */
#ifndef MM_MAX_DEVICES
#define MM_MAX_DEVICES 16
#endif

#ifndef MM_GPU_CHAIN_CONST_CACHE
#define MM_GPU_CHAIN_CONST_CACHE 1
#endif

/* <lchain.c> Chaining backtracking methods */
uint64_t *mg_chain_backtrack(void *km, int64_t n, const int32_t *f,
                             const int64_t *p, int32_t *v, int32_t *t,
                             int32_t min_cnt, int32_t min_sc, int32_t max_drop,
                             int32_t *n_u_, int32_t *n_v_);
mm128_t *compact_a(void *km, int32_t n_u, uint64_t *u, int32_t n_v, int32_t *v, mm128_t *a);

#ifdef __cplusplus
}
#endif  // __cplusplus

#endif  // _PLUTILS_H_
