/**
 * @file align_priv.h
 * @brief Private types and functions for the alignment stage
 *
 * This header contains internal structures and functions used by the
 * alignment stage of the mapping pipeline (sequence alignment, hit
 * processing, filtering, and quality scoring).
 */

#ifndef ALIGN_PRIV_H
#define ALIGN_PRIV_H

#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Perform skeleton alignment on chained anchors
 * @param km       Memory pool
 * @param opt      Mapping options
 * @param mi       Minimap2 index
 * @param qlen     Query length
 * @param qstr     Query sequence string
 * @param n_regs_  Input/output: number of regions
 * @param regs     Input regions from chaining
 * @param a        Anchor array
 * @return         Updated regions with alignment information
 */
mm_reg1_t *mm_align_skeleton(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi,
                             int qlen, const char *qstr, int *n_regs_, mm_reg1_t *regs,
                             mm128_t *a);

/**
 * @brief Generate regions from chain scores
 * @param km         Memory pool
 * @param hash       Hash for read identification
 * @param qlen       Query length
 * @param n_u        Number of chains
 * @param u          Chain scores and counts
 * @param a          Anchor array
 * @param is_qstrand Query strand flag
 * @return           Array of mapping regions
 */
mm_reg1_t *mm_gen_regs(void *km, uint32_t hash, int qlen, int n_u, uint64_t *u,
                       mm128_t *a, int is_qstrand);

/**
 * @brief Mark alternate mappings in the index
 * @param mi  Minimap2 index
 * @param n   Number of regions
 * @param r   Region array
 */
void mm_mark_alt(const mm_idx_t *mi, int n, mm_reg1_t *r);

/**
 * @brief Split a region into two at a breakpoint
 * @param r          Primary region (modified in place)
 * @param r2         Secondary region (output)
 * @param n          Split position
 * @param qlen       Query length
 * @param a          Anchor array
 * @param is_qstrand Query strand flag
 */
void mm_split_reg(mm_reg1_t *r, mm_reg1_t *r2, int n, int qlen, mm128_t *a, int is_qstrand);

/**
 * @brief Synchronize region anchors
 * @param km      Memory pool
 * @param n_regs  Number of regions
 * @param regs    Region array
 */
void mm_sync_regs(void *km, int n_regs, mm_reg1_t *regs);

/**
 * @brief Squeeze anchor array to remove gaps
 * @param km      Memory pool
 * @param n_regs  Number of regions
 * @param regs    Region array
 * @param a       Anchor array
 * @return        New total anchor count
 */
int mm_squeeze_a(void *km, int n_regs, mm_reg1_t *regs, mm128_t *a);

/**
 * @brief Set SAM primary alignment flag
 * @param n  Number of regions
 * @param r  Region array
 * @return   Index of primary alignment
 */
int mm_set_sam_pri(int n, mm_reg1_t *r);

/**
 * @brief Set parent relationships for overlapping regions
 * @param km               Memory pool
 * @param mask_level       Overlap masking threshold
 * @param mask_len         Minimum mask length
 * @param n                Number of regions
 * @param r                Region array
 * @param sub_diff         Suboptimal score difference
 * @param hard_mask_level  Hard masking threshold
 * @param alt_diff_frac    Alternative difference fraction
 */
void mm_set_parent(void *km, float mask_level, int mask_len, int n, mm_reg1_t *r,
                   int sub_diff, int hard_mask_level, float alt_diff_frac);

/**
 * @brief Select suboptimal alignments
 * @param km            Memory pool
 * @param pri_ratio     Primary ratio threshold
 * @param min_diff      Minimum score difference
 * @param best_n        Maximum number of best alignments
 * @param check_strand  Check strand consistency
 * @param min_strand_sc Minimum strand score
 * @param n_            Input/output: number of regions
 * @param r             Region array
 */
void mm_select_sub(void *km, float pri_ratio, int min_diff, int best_n,
                   int check_strand, int min_strand_sc, int *n_, mm_reg1_t *r);

/**
 * @brief Select suboptimal alignments for multiple segments
 * @param km           Memory pool
 * @param pri_ratio    Primary ratio threshold
 * @param pri1         Primary threshold 1
 * @param pri2         Primary threshold 2
 * @param max_gap_ref  Maximum gap in reference
 * @param min_diff     Minimum score difference
 * @param best_n       Maximum number of best alignments
 * @param n_segs       Number of segments
 * @param qlens        Query lengths array
 * @param n_           Input/output: number of regions
 * @param r            Region array
 */
void mm_select_sub_multi(void *km, float pri_ratio, float pri1, float pri2,
                         int max_gap_ref, int min_diff, int best_n, int n_segs,
                         const int *qlens, int *n_, mm_reg1_t *r);

/**
 * @brief Filter strand-retained mappings
 * @param n_regs  Number of regions
 * @param r       Region array
 * @return        Number of retained regions
 */
int mm_filter_strand_retained(int n_regs, mm_reg1_t *r);

/**
 * @brief Filter regions based on mapping options
 * @param opt     Mapping options
 * @param qlen    Query length
 * @param n_regs  Input/output: number of regions
 * @param regs    Region array
 */
void mm_filter_regs(const mm_mapopt_t *opt, int qlen, int *n_regs, mm_reg1_t *regs);

/**
 * @brief Sort hits by score and position
 * @param km             Memory pool
 * @param n_regs         Input/output: number of regions
 * @param r              Region array
 * @param alt_diff_frac  Alternative difference fraction
 */
void mm_hit_sort(void *km, int *n_regs, mm_reg1_t *r, float alt_diff_frac);

/**
 * @brief Set mapping quality scores
 * @param km           Memory pool
 * @param n_regs       Number of regions
 * @param regs         Region array
 * @param min_chain_sc Minimum chain score
 * @param match_sc     Match score
 * @param rep_len      Repetitive length
 * @param is_sr        Short read mode
 */
void mm_set_mapq(void *km, int n_regs, mm_reg1_t *regs, int min_chain_sc,
                 int match_sc, int rep_len, int is_sr);

/**
 * @brief Update DP max scores
 * @param qlen    Query length
 * @param n_regs  Number of regions
 * @param regs    Region array
 * @param frac    Fraction threshold
 * @param a       Match score
 * @param b       Mismatch penalty
 */
void mm_update_dp_max(int qlen, int n_regs, mm_reg1_t *regs, float frac, int a, int b);

/**
 * @brief Estimate alignment errors
 * @param mi        Minimap2 index
 * @param qlen      Query length
 * @param n_regs    Number of regions
 * @param regs      Region array
 * @param a         Anchor array
 * @param n         Number of minimizer positions
 * @param mini_pos  Minimizer positions
 */
void mm_est_err(const mm_idx_t *mi, int qlen, int n_regs, mm_reg1_t *regs,
                const mm128_t *a, int32_t n, const uint64_t *mini_pos);

/**
 * @brief Calculate event identity from a mapping region
 * @param r  Mapping region
 * @return   Event identity (0.0-1.0)
 */
double mm_event_identity(const mm_reg1_t *r);

#ifdef __cplusplus
}
#endif

#endif /* ALIGN_PRIV_H */
