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
 * @file chain_priv.h
 * @brief Private types and functions for the chaining stage
 *
 * This header contains internal structures and functions used by the
 * chaining stage of the mapping pipeline (anchor chaining using
 * dynamic programming or RMQ-based algorithms).
 */

#ifndef CHAIN_PRIV_H
#define CHAIN_PRIV_H

#include "minimap.h"
#include "seed_priv.h"
#include "chain_read.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Chain anchors using dynamic programming
 * @param max_dist_x  Maximum distance in reference
 * @param max_dist_y  Maximum distance in query
 * @param bw          Bandwidth
 * @param max_skip    Maximum number of anchors to skip
 * @param max_iter    Maximum iterations
 * @param min_cnt     Minimum anchor count per chain
 * @param min_sc      Minimum chain score
 * @param gap_scale   Gap penalty scaling factor
 * @param is_cdna     cDNA mode flag
 * @param n_segs      Number of segments
 * @param n           Number of anchors
 * @param a           Anchor array (sorted by reference position)
 * @param n_u_        Output: number of chains
 * @param _u          Output: chain scores and counts
 * @param km          Memory pool
 * @return            Reordered anchor array
 */
mm128_t *mm_chain_dp(int max_dist_x, int max_dist_y, int bw, int max_skip, int max_iter,
                     int min_cnt, int min_sc, float gap_scale, int is_cdna, int n_segs,
                     int64_t n, mm128_t *a, int *n_u_, uint64_t **_u, void *km);

/**
 * @brief Chain anchors using linear gap penalty DP
 * @param max_dist_x    Maximum distance in reference
 * @param max_dist_y    Maximum distance in query
 * @param bw            Bandwidth
 * @param max_skip      Maximum number of anchors to skip
 * @param max_iter      Maximum iterations
 * @param min_cnt       Minimum anchor count per chain
 * @param min_sc        Minimum chain score
 * @param chn_pen_gap   Chain gap penalty
 * @param chn_pen_skip  Chain skip penalty
 * @param is_cdna       cDNA mode flag
 * @param n_segs        Number of segments
 * @param n             Number of anchors
 * @param a             Anchor array
 * @param n_u_          Output: number of chains
 * @param _u            Output: chain scores and counts
 * @param km            Memory pool
 * @return              Reordered anchor array
 */
mm128_t *mg_lchain_dp(int max_dist_x, int max_dist_y, int bw, int max_skip, int max_iter,
                      int min_cnt, int min_sc, float chn_pen_gap, float chn_pen_skip,
                      int is_cdna, int n_segs, int64_t n, mm128_t *a, int *n_u_,
                      uint64_t **_u, void *km);

/**
 * @brief Chain anchors using RMQ (Range Maximum Query)
 * @param max_dist        Maximum distance
 * @param max_dist_inner  Maximum inner distance
 * @param bw              Bandwidth
 * @param max_chn_skip    Maximum chain skip
 * @param cap_rmq_size    RMQ size cap
 * @param min_cnt         Minimum anchor count per chain
 * @param min_sc          Minimum chain score
 * @param chn_pen_gap     Chain gap penalty
 * @param chn_pen_skip    Chain skip penalty
 * @param n               Number of anchors
 * @param a               Anchor array
 * @param n_u_            Output: number of chains
 * @param _u              Output: chain scores and counts
 * @param km              Memory pool
 * @return                Reordered anchor array
 */
mm128_t *mg_lchain_rmq(int max_dist, int max_dist_inner, int bw, int max_chn_skip,
                       int cap_rmq_size, int min_cnt, int min_sc, float chn_pen_gap,
                       float chn_pen_skip, int64_t n, mm128_t *a, int *n_u_,
                       uint64_t **_u, void *km);

/**
 * @brief Main chaining stage entry point - link seed hits into chains
 * @param mi minimap2 index (used for k-mer size and re-seeding)
 * @param opt mapping options
 * @param read_ query read structure (containing seed anchors from Stage 1)
 * @param t_chain pointer to chain timer (can be NULL to skip timing)
 * @param km memory pool for allocation
 *
 * Second stage of the mapping pipeline:
 * 1. Calculates chaining gap parameters based on query/reference spans
 * 2. Calls chaining algorithm (mg_lchain_dp or mg_lchain_rmq)
 * 3. Handles long-range chaining if bw_long mode is enabled
 * 4. Re-chains with higher max_occ threshold if chains incomplete (short reads)
 *
 * Links individual seed anchors into chains that represent colinear matches.
 * Output stored in read_->u (chain info) and chains point back into read_->a.
 */
void mm_map_chain(const mm_idx_t* mi, const mm_mapopt_t* opt,
    chain_read_t* read_, mm_stage_timer_t* t_chain, void* km);

/* GPU chain context getters used by the mapping pipeline (map.c) to size
 * per-thread batches without dereferencing chain-internal struct fields.
 * Declared here -- not in chain/include/gpu/plutils.h, which is HIP-only --
 * because map.c calls gpu_chain_ctx_min_n unconditionally regardless of
 * MM_ENABLE_HIP. The HIP build resolves these to the real implementations
 * in plchain.cu; CPU-only builds resolve them to the 0-returning stubs in
 * chain_ctx.c. Using the public opaque type mm_gpu_chain_ctx_t (from
 * minimap.h) so map.c needs no chain-internal headers at all.
 *
 * The chain library's own TUs (plchain.cu, etc.) include both this header
 * and plutils.h; plutils.h declares the same functions with the equivalent
 * gpu_chain_ctx_t typedef (which aliases the same struct as
 * mm_gpu_chain_ctx_t), so the two declarations are compatible. */
size_t gpu_chain_ctx_max_anchors(const mm_gpu_chain_ctx_t* ctx);
int    gpu_chain_ctx_max_reads  (const mm_gpu_chain_ctx_t* ctx);
int    gpu_chain_ctx_min_n      (const mm_gpu_chain_ctx_t* ctx);

#ifdef __cplusplus
}
#endif

#endif /* CHAIN_PRIV_H */
