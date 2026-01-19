/**
 * @file align_priv.h
 * @brief Private types and functions for the alignment stage
 *
 * This header contains internal functions used by the alignment stage
 * of the mapping pipeline. These functions perform sequence alignment
 * using dynamic programming (KSW2), compute alignment statistics, and
 * estimate error rates.
 *
 * Implementation: align/src/align.c, align/src/esterr.c
 *
 * Note: Hit processing functions (mm_gen_regs, mm_set_parent, mm_select_sub,
 * mm_set_mapq, etc.) are in hit_priv.h as they operate on the transition
 * between chaining and alignment.
 */

#ifndef ALIGN_PRIV_H
#define ALIGN_PRIV_H

#include "minimap.h"
#include "chain_read.h"
#include "hit_priv.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MM_DBG_PRINT_ALN_SEQ 0x8

/**
 * @brief Perform skeleton alignment on chained anchors
 *
 * Main alignment function that takes regions from chaining and performs
 * base-level alignment using KSW2. Handles both forward and reverse
 * complement alignments, splice-aware alignment for RNA-seq, and
 * generates CIGAR strings.
 *
 * @param km       Memory pool
 * @param opt      Mapping options (scoring, flags, thresholds)
 * @param mi       Minimap2 index (for reference sequence access)
 * @param qlen     Query length
 * @param qstr     Query sequence string
 * @param n_regs_  Input/output: number of regions
 * @param regs     Input regions from chaining (modified with alignment info)
 * @param a        Anchor array
 * @return         Updated regions with alignment information (p field populated)
 */
mm_reg1_t *mm_align_skeleton(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi,
                             int qlen, const char *qstr, int *n_regs_, mm_reg1_t *regs,
                             mm128_t *a);

/**
 * @brief Update DP max scores based on divergence
 *
 * Recalculates the dp_max field for each region based on estimated
 * sequence divergence. Used to adjust expected scores for divergent
 * sequences.
 *
 * @param qlen    Query length
 * @param n_regs  Number of regions
 * @param regs    Region array
 * @param frac    Divergence fraction
 * @param a       Match score
 * @param b       Mismatch penalty
 */
void mm_update_dp_max(int qlen, int n_regs, mm_reg1_t *regs, float frac, int a, int b);

/**
 * @brief Calculate event identity from a mapping region
 *
 * Computes the alignment identity based on CIGAR operations.
 * Event identity counts each indel as a single event regardless of length.
 *
 * @param r  Mapping region with populated p field
 * @return   Event identity (0.0-1.0), or NaN if no alignment
 */
double mm_event_identity(const mm_reg1_t *r);

/**
 * @brief Estimate error rate from minimizer positions
 *
 * Estimates sequence divergence between query and reference based on
 * the density of matching minimizers. Sets the div field in each region.
 *
 * @param mi        Minimap2 index
 * @param qlen      Query length
 * @param n_regs    Number of regions
 * @param regs      Region array (div field will be updated)
 * @param a         Anchor array
 * @param n         Number of minimizer positions
 * @param mini_pos  Minimizer positions array
 */
void mm_est_err(const mm_idx_t *mi, int qlen, int n_regs, mm_reg1_t *regs,
                const mm128_t *a, int32_t n, const uint64_t *mini_pos);

/**
 * @brief STAGE 3 - Align chains and generate final mappings
 *
 * Third and final stage of the mapping pipeline:
 * 1. Converts chains into mapping regions with reference coordinates
 * 2. Filters regions and estimates error rates
 * 3. Performs sequence alignment if CIGAR strings requested
 * 4. Computes mapping quality (MAPQ) scores
 * 5. Handles paired-end pairing if PE mode
 *
 * @param mi      Minimap2 index
 * @param opt     Mapping options
 * @param read_   Query read structure (containing chains from Stage 2)
 * @param regs    Output array of mapping regions (one per segment)
 * @param n_regs  Output number of mappings per segment
 * @param t_align Optional pointer to alignment timer (can be NULL to skip timing)
 * @param km      Memory pool for allocation
 */
void mm_map_align(const mm_idx_t *mi, const mm_mapopt_t *opt,
                  chain_read_t *read_, mm_reg1_t **regs, int *n_regs,
                  double *t_align, void *km);

#ifdef __cplusplus
}
#endif

#endif /* ALIGN_PRIV_H */
