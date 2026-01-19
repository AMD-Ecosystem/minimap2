/**
 * @file mm2_chain.h
 * @brief Public API for the mm2_chain library
 *
 * This header provides the public interface for the mm2_chain library,
 * which implements the chaining stage of the minimap2 mapping pipeline.
 * Chaining links individual seed anchors into colinear chains that
 * represent potential alignments.
 *
 * Main entry point: mm_map_chain()
 *
 * Usage (with full minimap2 pipeline):
 * @code
 *   // After seeding stage has populated read_ structure
 *   mm_map_chain(mi, opt, read_, &t_chain, km);
 *   // Process read_->n_u chains in read_->u[], anchors in read_->a[]
 * @endcode
 *
 * Thread safety: mm_map_chain() is thread-safe when each thread uses its own
 * memory pool (km).
 *
 * Library dependencies: mm2_seed (for mm128_t, chain_read_t), mm2_core (for kalloc)
 */

#ifndef MM2_CHAIN_H
#define MM2_CHAIN_H

#include <stdint.h>
#include "mm2_seed.h"  /* Provides mm128_t, chain_read_t, and other seed types */

#ifdef __cplusplus
extern "C" {
#endif

/* API export macro */
#ifndef MM_CHAIN_API
#define MM_CHAIN_API
#endif

/* Forward declarations - full definitions in minimap.h */
struct mm_idx_s;
typedef struct mm_idx_s mm_idx_t;
struct mm_mapopt_s;
typedef struct mm_mapopt_s mm_mapopt_t;

/**
 * @brief Main chaining stage entry point - link seed hits into chains
 *
 * Second stage of the mapping pipeline. Links individual seed anchors
 * (from mm_map_seed) into colinear chains using dynamic programming
 * or RMQ algorithms.
 *
 * Input/Output through chain_read_t structure:
 * - Input: read_->a (anchors), read_->n (anchor count)
 * - Output: read_->u (chain info), read_->n_u (chain count)
 *
 * @param mi minimap2 index (used for k-mer size and re-seeding)
 * @param opt mapping options (controls chaining parameters)
 * @param read_ query read structure (containing seed anchors from Stage 1)
 * @param t_chain pointer to chain timer (can be NULL to skip timing)
 * @param km memory pool for allocation (NULL uses malloc)
 *
 * Algorithm selection:
 * - MM_F_RMQ flag in opt: Use RMQ-based chaining (faster for ultra-long reads)
 * - Otherwise: Use DP-based chaining (default, suitable for most cases)
 *
 * Special handling:
 * - Long-join re-chaining: When bw_long > bw and sequence appears fragmented,
 *   automatically re-chains with wider bandwidth
 * - Short read re-chaining: When chains incomplete, re-seeds with higher max_occ
 *
 * Thread safety: Thread-safe when each thread uses its own memory pool.
 *
 * @note The anchors array (read_->a) is modified in-place and reordered.
 */
MM_CHAIN_API void mm_map_chain(const mm_idx_t* mi, const mm_mapopt_t* opt,
    chain_read_t* read_, double* t_chain, void* km);

/* ============================================================================
 * Utility macros for chain result processing
 * ============================================================================ */

/** Extract chain score from u[i] - score is in upper 32 bits */
#define MM_CHAIN_SCORE(u) ((int32_t)((u) >> 32))

/** Extract anchor count from u[i] - count is in lower 32 bits */
#define MM_CHAIN_COUNT(u) ((int32_t)(u))

#ifdef __cplusplus
}
#endif

#endif /* MM2_CHAIN_H */
