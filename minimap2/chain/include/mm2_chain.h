/**
 * @file mm2_chain.h
 * @brief Public API for the mm2_chain library
 *
 * This header provides the public interface for the mm2_chain library,
 * which implements the chaining stage of the minimap2 mapping pipeline.
 * Chaining links individual seed anchors into colinear chains that
 * represent potential alignments.
 *
 * Main entry point: mm_chain_query()
 *
 * Usage:
 * @code
 *   mm_chain_opt_t opt;
 *   mm_chain_opt_init(&opt);
 *   mm_chain_result_t result = mm_chain_query(&opt, n_seeds, seeds, qlen, km);
 *   // Process result.n_chains, result.u[], result.a[]
 *   mm_chain_result_free(&result, km);
 * @endcode
 *
 * Thread safety: mm_chain_query() is thread-safe when each thread uses its own
 * memory pool (km). Multiple threads can call mm_chain_query() concurrently.
 *
 * Library dependencies: mm2_seed (for mm128_t), mm2_core (for kalloc)
 */

#ifndef MM2_CHAIN_H
#define MM2_CHAIN_H

#include <stdint.h>
#include "mm2_seed.h"  /* Provides mm128_t and other seed types */

#ifdef __cplusplus
extern "C" {
#endif

/* API export macro */
#ifndef MM_CHAIN_API
#define MM_CHAIN_API
#endif

/**
 * @brief Chain algorithm selection
 *
 * - MM_CHAIN_ALG_DP: Standard dynamic programming, suitable for most cases
 * - MM_CHAIN_ALG_RMQ: Range maximum query, faster for ultra-long reads (>100kb)
 */
typedef enum {
    MM_CHAIN_ALG_DP = 0,   /**< Dynamic programming (default, recommended) */
    MM_CHAIN_ALG_RMQ = 1   /**< Range maximum query (for ultra-long reads) */
} mm_chain_alg_t;

/**
 * @brief Options for chaining
 *
 * These parameters control the chaining algorithm behavior.
 * Use mm_chain_opt_init() to initialize with sensible defaults.
 *
 * Key parameters to tune:
 * - max_gap: Increase for genomes with large indels/rearrangements
 * - min_cnt: Increase for stricter filtering (reduces false positives)
 * - min_chain_score: Increase to filter weak chains
 */
typedef struct mm_chain_opt_s {
    /* === Gap limits === */
    int max_gap;           /**< Max gap in query/ref [5000]. Range: 100-50000 */
    int max_gap_ref;       /**< Override max gap on reference (0 = use max_gap) */
    int bw;                /**< Bandwidth for DP chaining [500]. Range: 50-2000 */
    int bw_long;           /**< Long-range bandwidth for re-chaining [0] */
    
    /* === Chaining limits === */
    int max_chain_skip;    /**< Max anchors to skip per chain [25]. Range: 5-100 */
    int max_chain_iter;    /**< Max DP iterations [5000]. Increase for complex regions */
    int min_cnt;           /**< Min anchors per chain [3]. Range: 2-10 */
    int min_chain_score;   /**< Min chain score [40]. Range: 10-100 */
    
    /* === RMQ-specific parameters === */
    int rmq_inner_dist;    /**< Inner distance for RMQ [1000] */
    int rmq_size_cap;      /**< RMQ size cap [100000] */
    float rmq_rescue_size;   /**< Re-chain threshold in bp [1000.0] */
    float rmq_rescue_ratio;  /**< Re-chain threshold ratio [0.5] */
    
    /* === Scoring penalties === */
    float chain_gap_scale;  /**< Gap penalty scale [0.8]. Range: 0.0-2.0 */
    float chain_skip_scale; /**< Skip penalty scale [0.0]. Range: 0.0-1.0 */
    
    /* === Algorithm selection === */
    mm_chain_alg_t algorithm; /**< DP or RMQ [MM_CHAIN_ALG_DP] */
    
    /* === Mode flags === */
    int is_splice;         /**< Splice-aware mode for RNA [0] */
    int is_sr;             /**< Short read mode [0] */
    int n_segs;            /**< Number of segments [1]. For paired-end: 2 */
    
    /* === Index parameters === */
    int k;                 /**< K-mer size from index [15]. Affects gap penalty */
} mm_chain_opt_t;

/**
 * @brief Result structure for chaining
 *
 * Contains the chains found for a query sequence.
 * Chains are stored in u[] with score/count pairs, and their anchors
 * are stored contiguously in a[] (chain i's anchors follow chain i-1's).
 *
 * To iterate over chains:
 * @code
 *   int64_t offset = 0;
 *   for (int i = 0; i < result.n_chains; i++) {
 *       int32_t score = (int32_t)(result.u[i] >> 32);
 *       int32_t count = (int32_t)(result.u[i]);
 *       // Anchors for chain i are at result.a[offset..offset+count-1]
 *       offset += count;
 *   }
 * @endcode
 */
typedef struct mm_chain_result_s {
    int n_chains;          /**< Number of chains found (0 if no chains) */
    uint64_t *u;           /**< Chain array: u[i]>>32 = score, u[i]&0xFFFFFFFF = anchor count */
    mm128_t *a;            /**< Reordered anchors (chains stored contiguously) */
    int64_t n_anchors;     /**< Total anchor count (sum of all chain lengths) */
    int frag_gap;          /**< Fragment gap used (for downstream use) */
} mm_chain_result_t;

/**
 * @brief Initialize chaining options to defaults
 *
 * Sets all parameters to sensible defaults suitable for long-read mapping.
 * Call this before modifying individual options.
 *
 * @param opt Options structure to initialize (must not be NULL)
 */
MM_CHAIN_API void mm_chain_opt_init(mm_chain_opt_t *opt);

/**
 * @brief Update chaining options from index parameters
 *
 * Updates k-mer size which affects gap penalty calculation.
 * Call after mm_chain_opt_init() if k differs from default (15).
 *
 * @param opt Options structure to update (must not be NULL)
 * @param k   K-mer size from index (typically 15 for long reads, 21 for short)
 */
MM_CHAIN_API void mm_chain_opt_update(mm_chain_opt_t *opt, int k);

/**
 * @brief Chain seed anchors for a query sequence
 *
 * Main entry point for the chaining stage. Links seed anchors into
 * colinear chains using dynamic programming or RMQ algorithms.
 *
 * @param opt       Chaining options (must not be NULL)
 * @param n_anchors Number of input anchors (can be 0)
 * @param anchors   Input anchor array (WILL BE MODIFIED/REORDERED)
 * @param qlen      Query sequence length in bp
 * @param km        Memory pool from km_init() (NULL uses malloc)
 * @return          Chain results. On error or no input, returns zeroed struct.
 *                  Caller MUST call mm_chain_result_free() when done.
 *
 * @note The anchors array is modified in-place. If you need the original
 *       order, make a copy before calling.
 * @note Thread-safe when each thread uses its own memory pool.
 */
MM_CHAIN_API mm_chain_result_t mm_chain_query(const mm_chain_opt_t *opt,
                                               int64_t n_anchors, mm128_t *anchors,
                                               int qlen, void *km);

/**
 * @brief Free chain result resources
 *
 * Releases memory allocated for u[] and a[] arrays.
 * Safe to call on zeroed/empty result struct.
 *
 * @param result Result to free (can be NULL)
 * @param km     Memory pool used in mm_chain_query() (NULL if malloc was used)
 */
MM_CHAIN_API void mm_chain_result_free(mm_chain_result_t *result, void *km);

/* ============================================================================
 * Utility macros for chain result processing
 * ============================================================================ */

/** Extract chain score from u[i] */
#define MM_CHAIN_SCORE(u) ((int32_t)((u) >> 32))

/** Extract anchor count from u[i] */
#define MM_CHAIN_COUNT(u) ((int32_t)(u))

#ifdef __cplusplus
}
#endif

#endif /* MM2_CHAIN_H */
