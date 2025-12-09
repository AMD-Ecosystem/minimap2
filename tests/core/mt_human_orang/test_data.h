/**
 * Test data: MT-human vs MT-orang
 * 
 * Tests mapping orangutan mitochondrial genome against human mitochondrial genome.
 * These sequences share ~91-93% identity, producing a single strong alignment.
 * 
 * Reference: MT-human.fa (16569 bp)
 * Query: MT-orang.fa (16499 bp)
 */
#ifndef MT_HUMAN_ORANG_TEST_DATA_H
#define MT_HUMAN_ORANG_TEST_DATA_H

#include "../test_data_types.h"
#include "sequences.h"
#include "expected_anchors.h"

// ============================================================================
// Expected Chain Values
// ============================================================================

// Chain 0 (primary chain) expected values
static const ExpectedChain MT_EXPECTED_CHAINS[] = {
    {
        .score = 3187,
        .length = 342,
        .first_qpos = 75,
        .first_tpos = 651,
        .last_qpos = 16017,
        .last_tpos = 16561
    }
};

// ============================================================================
// Expected Alignment Values
// ============================================================================

// Primary alignment expected values
static const ExpectedAlignment MT_EXPECTED_ALIGNMENTS[] = {
    {
        .score = 3187,
        .dp_score = 18198,
        .qs = 0,
        .qe = 16025,
        .rs = 576,
        .re = 16569,
        .mapq = 60,
        .rev = 0,
        .min_cigar_ops = 200
    }
};

// ============================================================================
// Complete Test Data Definition
// ============================================================================

static const MappingTestData MT_HUMAN_VS_ORANG = {
    .name = "MT-human-vs-orang",
    .description = "Human vs Orangutan mitochondrial genomes (~91-93% identity)",
    
    .ref_name = MT_HUMAN_NAME,
    .ref_seq = MT_HUMAN_SEQ,
    .ref_len = 16569,
    
    .query_name = MT_ORANG_NAME,
    .query_seq = MT_ORANG_SEQ,
    .query_len = 16499,
    
    .expected_anchors = expected_anchors_mt_human_orang,
    .n_expected_anchors = num_expected_anchors_mt_human_orang,
    
    .n_expected_chains = 1,
    .expected_chains = MT_EXPECTED_CHAINS,
    
    .n_expected_alignments = 1,
    .expected_alignments = MT_EXPECTED_ALIGNMENTS,
    
    .k = 0,  // Use default (15)
    .w = 0   // Use default (10)
};

#endif // MT_HUMAN_ORANG_TEST_DATA_H
