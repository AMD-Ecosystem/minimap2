/**
 * @file mm2_seed.h
 * @brief Public API for the minimap2 seeding library
 *
 * This header provides the public API for the mm2_seed library, which handles
 * minimizer sketch generation, seed collection, and occurrence filtering
 * for the seeding stage of the mapping pipeline.
 */

#ifndef MM2_SEED_H
#define MM2_SEED_H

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

/**
 * @brief Filter minimizers overlapping low-complexity regions (DUST)
 * @param km          Memory pool
 * @param n           Number of minimizers
 * @param a           Array of minimizers to filter
 * @param l_seq       Sequence length
 * @param seq         Sequence string
 * @param sdust_thres SDUST threshold (<=0 disables)
 * @return            Number of minimizers after filtering
 */
int mm_dust_minier(void *km, int n, mm128_t *a, int l_seq, const char *seq, int sdust_thres);

/**
 * @brief Collect all k-mer minimizers from query sequence(s)
 * @param km          Memory pool
 * @param mi          Minimap2 index (provides k, w, hpc flag)
 * @param n_segs      Number of query segments
 * @param qlens       Array of query lengths
 * @param seqs        Array of query sequences
 * @param sdust_thres SDUST threshold (0 to disable)
 * @param mv          Output vector of minimizers
 */
void mm_collect_minimizers(void *km, const mm_idx_t *mi, int n_segs, const int *qlens,
                           const char **seqs, int sdust_thres, mm128_v *mv);

/**
 * @brief Collect seed hits using heap-based sorting
 * @param km          Memory pool
 * @param flag        Mapping flags for filtering
 * @param max_occ     Maximum seed occurrence threshold
 * @param max_max_occ Hard maximum occurrence limit
 * @param occ_dist    Distance for occurrence filtering
 * @param mi          Minimap2 index
 * @param qname       Query name
 * @param mv          Minimizers vector
 * @param qlen        Query length
 * @param n_a         Output: number of anchors
 * @param rep_len     Output: repetitive length
 * @param n_mini_pos  Output: number of minimizer positions
 * @param mini_pos    Output: minimizer positions array
 * @return            Array of seed anchors
 */
mm128_t *mm_collect_seed_hits_heap(void *km, int flag, int max_occ, int max_max_occ, int occ_dist,
                                   const mm_idx_t *mi, const char *qname, const mm128_v *mv,
                                   int qlen, int64_t *n_a, int *rep_len,
                                   int *n_mini_pos, uint64_t **mini_pos);

/**
 * @brief Collect seed hits using radix sort
 * @param km          Memory pool
 * @param flag        Mapping flags for filtering
 * @param max_occ     Maximum seed occurrence threshold
 * @param max_max_occ Hard maximum occurrence limit
 * @param occ_dist    Distance for occurrence filtering
 * @param mi          Minimap2 index
 * @param qname       Query name
 * @param mv          Minimizers vector
 * @param qlen        Query length
 * @param n_a         Output: number of anchors
 * @param rep_len     Output: repetitive length
 * @param n_mini_pos  Output: number of minimizer positions
 * @param mini_pos    Output: minimizer positions array
 * @return            Array of sorted seed anchors
 */
mm128_t *mm_collect_seed_hits(void *km, int flag, int max_occ, int max_max_occ, int occ_dist,
                              const mm_idx_t *mi, const char *qname, const mm128_v *mv,
                              int qlen, int64_t *n_a, int *rep_len,
                              int *n_mini_pos, uint64_t **mini_pos);

/**
 * @brief Main seeding function - standalone API for seed library
 * 
 * Complete seeding pipeline: minimizer extraction -> filtering -> hit collection
 * 
 * @param km          Memory pool
 * @param mi          Minimap2 index
 * @param n_segs      Number of query segments
 * @param qlens       Array of query lengths
 * @param seqs        Array of query sequences
 * @param qname       Query name (for NO_DIAG/NO_DUAL filtering)
 * @param flag        Mapping flags (MM_F_HEAP_SORT, MM_F_NO_DIAG, etc.)
 * @param sdust_thres SDUST threshold (0 to disable)
 * @param max_occ     Maximum seed occurrence
 * @param max_max_occ Hard maximum occurrence
 * @param occ_dist    Distance for occurrence filtering
 * @param q_occ_frac  Query occurrence fraction filter
 * @param n_a         Output: number of anchors
 * @param rep_len     Output: repetitive length
 * @param n_mini_pos  Output: number of minimizer positions
 * @param mini_pos    Output: minimizer positions array (caller frees with km)
 * @return            Array of seed anchors (caller frees with km)
 */
mm128_t *mm_seed_query(void *km, const mm_idx_t *mi, int n_segs, const int *qlens, const char **seqs,
                       const char *qname, int flag, int sdust_thres, int max_occ, int max_max_occ,
                       int occ_dist, float q_occ_frac, int64_t *n_a, int *rep_len,
                       int *n_mini_pos, uint64_t **mini_pos);

#ifdef __cplusplus
}
#endif

#endif /* MM2_SEED_H */
