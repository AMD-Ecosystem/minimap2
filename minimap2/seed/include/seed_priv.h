/**
 * @file seed_priv.h
 * @brief Private types and functions for the seeding stage
 *
 * This header contains internal structures and functions used by the
 * seeding stage of the mapping pipeline (sketch generation, minimizer
 * collection, and seed filtering).
 */

#ifndef SEED_PRIV_H
#define SEED_PRIV_H

#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Seed-related constants */
#define MM_SEED_LONG_JOIN  (1ULL<<40)
#define MM_SEED_IGNORE     (1ULL<<41)
#define MM_SEED_TANDEM     (1ULL<<42)
#define MM_SEED_SELF       (1ULL<<43)

#define MM_SEED_SEG_SHIFT  48
#define MM_SEED_SEG_MASK   (0xffULL<<(MM_SEED_SEG_SHIFT))

/**
 * @brief Seed structure containing minimizer hit information
 */
typedef struct {
	uint32_t n;              /**< Number of hits for this minimizer */
	uint32_t q_pos;          /**< Query position */
	uint32_t q_span:31;      /**< Query span (k-mer length) */
	uint32_t flt:1;          /**< Filter flag */
	uint32_t seg_id:31;      /**< Segment ID */
	uint32_t is_tandem:1;    /**< Tandem repeat flag */
	const uint64_t *cr;      /**< Pointer to reference hits */
} mm_seed_t;

/**
 * @brief Generate minimizer sketch from a sequence
 * @param km      Memory pool
 * @param str     Input sequence
 * @param len     Sequence length
 * @param w       Window size
 * @param k       K-mer size
 * @param rid     Reference ID
 * @param is_hpc  Use homopolymer compression
 * @param p       Output minimizer vector
 */
void mm_sketch(void *km, const char *str, int len, int w, int k, uint32_t rid, int is_hpc, mm128_v *p);

/**
 * @brief Filter high-occurrence query minimizers in-place
 * @param km          Memory pool
 * @param mv          Vector of minimizers to filter and compact
 * @param q_occ_max   Absolute cap on occurrences before filtering
 * @param q_occ_frac  Fractional cap relative to total minimizers
 */
void mm_seed_mz_flt(void *km, mm128_v *mv, int32_t q_occ_max, float q_occ_frac);

/**
 * @brief Collect all seed matches from index
 * @param km          Memory pool
 * @param mi          Minimap2 index
 * @param mv          Input minimizer vector
 * @param n_m_        Output: number of seeds
 * @return            Array of mm_seed_t entries with index lookup results
 */
mm_seed_t *mm_seed_collect_all(void *km, const mm_idx_t *mi, const mm128_v *mv, int32_t *n_m_);

/**
 * @brief Select seeds based on occurrence thresholds
 * @param n           Number of seeds
 * @param a           Array of seeds
 * @param len         Query length
 * @param max_occ     Maximum occurrence threshold
 * @param max_max_occ Hard maximum occurrence limit
 * @param dist        Distance threshold for selection
 */
void mm_seed_select(int32_t n, mm_seed_t *a, int len, int max_occ, int max_max_occ, int dist);

/**
 * @brief Collect and filter seed matches
 * @param km            Memory pool
 * @param _n_m          Output: number of seeds
 * @param qlen          Query length
 * @param max_occ       Maximum occurrence threshold
 * @param max_max_occ   Hard maximum occurrence limit
 * @param dist          Distance threshold
 * @param mi            Minimap2 index
 * @param mv            Input minimizer vector
 * @param n_a           Output: total number of anchors
 * @param rep_len       Output: repetitive length
 * @param n_mini_pos    Output: number of minimizer positions
 * @param mini_pos      Output: minimizer positions array
 * @return              Array of filtered seeds
 */
mm_seed_t *mm_collect_matches(void *km, int *_n_m, int qlen, int max_occ, int max_max_occ, int dist,
                              const mm_idx_t *mi, const mm128_v *mv, int64_t *n_a, int *rep_len,
                              int *n_mini_pos, uint64_t **mini_pos);

#ifdef __cplusplus
}
#endif

#endif /* SEED_PRIV_H */
