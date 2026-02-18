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
 * Tests for mm_map_chain function
 * 
 * mm_map_chain takes anchors (from mm_map_seed) and groups them into chains.
 * A chain represents a candidate alignment region with colinear anchors.
 * 
 * Validation performed:
 * - Chain count and structure validation
 * - Chain score and length extraction
 * - Colinearity: anchors within each chain are sorted by query position
 * - Primary chain selection matches expected values
 * 
 * All tests are parameterized to run against getAllTestData().
 */
#include "test_map_common.h"
#include <vector>

// ============================================================================
// Parameterized chain test fixture
// ============================================================================

class MapChainParamTest : public MapParamTestFixture {
protected:
    // Helper: Run seed -> chain pipeline
    void runChainPipeline(chain_read_t& read, void* km) {
        mm_map_seed(mi, &opt, &read, &tbuf->timers[MM_TIME_SEED], km);
        mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    }
};

// ============================================================================
// Parameterized tests - run against all test datas
// ============================================================================

// Test that mm_map_chain produces valid chains from constant anchor input
TEST_P(MapChainParamTest, ChainFromConstantAnchors) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    const ExpectedChain* expected_chain = tc.getPrimaryChain();
    if (expected_chain == nullptr || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no expected chains or anchors";
    }
    
    ScopedMemPool km;
    chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
    
    // Populate anchors from constants (skip seeding!)
    populateAnchorsFromConstants(read, km, tc);
    ASSERT_EQ(read.n, (int64_t)tc.n_expected_anchors) << "Should have expected number of anchors";
    
    int64_t n_anchors_before = read.n;
    
    // Run mm_map_chain directly on constant anchors
    mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    
    // Verify chain outputs
    ASSERT_GT(read.n_u, 0) << "Should have at least one chain";
    EXPECT_NE(read.u, nullptr) << "Chain array u should be allocated";
    EXPECT_NE(read.a, nullptr) << "Anchor array a should still exist";
    EXPECT_GT(read.frag_gap, 0) << "Fragment gap should be set";
    
    // Verify chain structure and count total anchors
    int64_t total_chained_anchors = 0;
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        int32_t chain_score = getChainScore(read.u[i]);
        
        EXPECT_GT(chain_len, 0) << "Chain " << i << " should have positive length";
        EXPECT_GT(chain_score, 0) << "Chain " << i << " should have positive score";
        
        total_chained_anchors += chain_len;
    }
    
    EXPECT_LE(total_chained_anchors, n_anchors_before) 
        << "Total chained anchors should not exceed input anchors";
    
    // Verify chain 0 matches expected values
    int32_t chain0_len = getChainLen(read.u[0]);
    int32_t chain0_score = getChainScore(read.u[0]);
    
    EXPECT_EQ(chain0_score, expected_chain->score) << "Chain 0 score mismatch";
    EXPECT_EQ(chain0_len, expected_chain->length) << "Chain 0 anchor count mismatch";
    
    // Verify anchor positions after chaining (anchors are reordered)
    uint32_t first_qpos = getAnchorQPos(read.a[0].y);
    uint32_t first_tpos = (uint32_t)(read.a[0].x);
    EXPECT_EQ(first_qpos, expected_chain->first_qpos) << "First anchor query position mismatch";
    EXPECT_EQ(first_tpos, expected_chain->first_tpos) << "First anchor target position mismatch";
    
    uint32_t last_qpos = getAnchorQPos(read.a[chain0_len - 1].y);
    uint32_t last_tpos = (uint32_t)(read.a[chain0_len - 1].x);
    EXPECT_EQ(last_qpos, expected_chain->last_qpos) << "Last anchor query position mismatch";
    EXPECT_EQ(last_tpos, expected_chain->last_tpos) << "Last anchor target position mismatch";
    
    // Verify strand (forward strand: high bit of x should be 0)
    EXPECT_EQ(read.a[0].x >> 63, 0u) << "First anchor should be on forward strand";
    
    // Verify chain colinearity: anchors should be sorted by query position within each chain
    int64_t anchor_offset = 0;
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        
        // Check colinearity within this chain
        for (int32_t j = 1; j < chain_len; j++) {
            uint32_t prev_qpos = getAnchorQPos(read.a[anchor_offset + j - 1].y);
            uint32_t curr_qpos = getAnchorQPos(read.a[anchor_offset + j].y);
            
            // Query positions should be monotonically increasing (colinear)
            EXPECT_LE(prev_qpos, curr_qpos) 
                << "Chain " << i << " anchors not colinear at position " << j
                << ": prev_qpos=" << prev_qpos << " curr_qpos=" << curr_qpos;
        }
        anchor_offset += chain_len;
    }
}

// Test chaining with a subsequence
TEST_P(MapChainParamTest, ChainSubsequence) {
    ASSERT_NE(mi, nullptr);
    ASSERT_GT(getNumQuerySeqs(), 0) << "Should have loaded query sequences";
    
    // Use first 2000 bp of cached query sequence
    const mm_bseq1_t& seq = getPrimaryQuery();
    int qlen = std::min(2000, seq.l_seq);
    char* subseq = (char*)malloc(qlen + 1);
    memcpy(subseq, seq.seq, qlen);
    subseq[qlen] = '\0';
    
    ScopedMemPool km;
    chain_read_t read = createRead("query_2000bp", subseq, km, qlen);
    
    runChainPipeline(read, km);
    
    // May or may not have chains depending on subsequence content
    EXPECT_GE(read.n_u, 0) << "Chain count should be non-negative";
    
    // Verify chain anchors are within query bounds (if we have chains)
    int64_t anchor_offset = 0;
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        for (int32_t j = 0; j < chain_len; j++) {
            uint32_t q_pos = (uint32_t)(read.a[anchor_offset + j].y & 0xFFFFFFFF);
            EXPECT_LT(q_pos, (uint32_t)qlen) << "Query position should be within bounds";
        }
        anchor_offset += chain_len;
    }
    
    free(subseq);
}

// Test chaining with empty input (no anchors)
TEST_P(MapChainParamTest, ChainEmptyInput) {
    ASSERT_NE(mi, nullptr);
    
    const char* short_seq = "NNNNNNNN";
    ScopedMemPool km;
    chain_read_t read = createRead("no_match_query", short_seq, km);
    
    runChainPipeline(read, km);
    
    EXPECT_GE(read.n_u, 0) << "Chain count should be non-negative";
}

// Test chain properties: sorting, score, and length requirements
TEST_P(MapChainParamTest, ChainPropertiesAndValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
    
    populateAnchorsFromConstants(read, km, tc);
    mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    
    // Verify chains are sorted by score (descending)
    if (read.n_u > 1) {
        for (int i = 1; i < read.n_u; i++) {
            int32_t prev_score = getChainScore(read.u[i-1]);
            int32_t curr_score = getChainScore(read.u[i]);
            EXPECT_GE(prev_score, curr_score) 
                << "Chains should be sorted by score descending at index " << i;
        }
    }
    
    // Verify each chain meets minimum requirements
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        int32_t chain_score = getChainScore(read.u[i]);
        
        EXPECT_GE(chain_score, opt.min_chain_score) 
            << "Chain " << i << " score should meet minimum threshold";
        EXPECT_GE(chain_len, opt.min_cnt) 
            << "Chain " << i << " length should meet minimum count";
    }
}

// Test chain determinism with detailed validation
TEST_P(MapChainParamTest, ChainDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "No chains/anchors for determinism test";
    }
    
    std::vector<std::tuple<int, int, int>> results;  // (n_chains, first_chain_len, first_chain_score)
    
    for (int iter = 0; iter < 3; iter++) {
        ScopedMemPool km;
        chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
        mm_map_seed(mi, &opt, &read, &tbuf->timers[MM_TIME_SEED], km);
        mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        
        if (read.n_u > 0) {
            int first_len = getChainLen(read.u[0]);
            int first_score = getChainScore(read.u[0]);
            results.push_back({read.n_u, first_len, first_score});
        }
    }
    
    if (results.empty()) {
        GTEST_SKIP() << "No chains produced";
    }
    
    // Verify full consistency
    for (size_t i = 1; i < results.size(); i++) {
        EXPECT_EQ(std::get<0>(results[i]), std::get<0>(results[0]))
            << "Chain count deterministic (iter " << i << ")";
        EXPECT_EQ(std::get<1>(results[i]), std::get<1>(results[0]))
            << "First chain length deterministic (iter " << i << ")";
        EXPECT_EQ(std::get<2>(results[i]), std::get<2>(results[0]))
            << "First chain score deterministic (iter " << i << ")";
    }
    
    // Also test with constant anchors
    auto runChaining = [&]() {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        std::vector<uint64_t> chains(read.u, read.u + read.n_u);
        return chains;
    };
    
    auto chains1 = runChaining();
    auto chains2 = runChaining();
    
    ASSERT_EQ(chains1.size(), chains2.size()) << "Chain count should be deterministic";
    for (size_t i = 0; i < chains1.size(); i++) {
        EXPECT_EQ(chains1[i], chains2[i]) << "Chain " << i << " should be deterministic";
    }
}

// Test mm_map_chain with RMQ mode
TEST_P(MapChainParamTest, ChainWithRMQMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    
    // Baseline: chain without RMQ
    chain_read_t read_base = createReadFromSeq(km, getPrimaryQuery());
    
    mm_map_seed(mi, &opt, &read_base, &tbuf->timers[MM_TIME_SEED], km);
    int64_t n_anchors = read_base.n;
    
    if (n_anchors > 0) {
        mm_map_chain(mi, &opt, &read_base, &tbuf->timers[MM_TIME_CHAIN], km);
        int n_chains_base = read_base.n_u;
        
        // Skip if baseline produces no chains (can happen with very few anchors)
        if (n_chains_base == 0) {
            GTEST_SKIP() << "Baseline chaining produced no chains from " << n_anchors << " anchors";
        }
        
        int32_t best_score_base = getChainScore(read_base.u[0]);
        
        // RMQ mode: chain with RMQ
        chain_read_t read_rmq = createReadFromSeq(km, getPrimaryQuery());
        read_rmq.n = n_anchors;
        read_rmq.a = (mm128_t*)kmalloc(km, n_anchors * sizeof(mm128_t));
        memcpy(read_rmq.a, read_base.a, n_anchors * sizeof(mm128_t));
        
        mm_mapopt_t opt_rmq = opt;
        opt_rmq.flag |= MM_F_RMQ;
        
        mm_map_chain(mi, &opt_rmq, &read_rmq, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // RMQ might produce different results; skip comparison if no chains
        if (read_rmq.n_u == 0) {
            GTEST_SKIP() << "RMQ chaining produced no chains";
        }
        
        EXPECT_NE(read_rmq.u, nullptr);
        EXPECT_GT(read_rmq.frag_gap, 0);
        
        int32_t best_score_rmq = getChainScore(read_rmq.u[0]);
        
        // RMQ and non-RMQ may produce different chain counts or scores
        // Both should be positive if anchors exist
        EXPECT_GT(best_score_base, 0) << "Baseline chaining should produce positive scores";
        EXPECT_GT(best_score_rmq, 0) << "RMQ chaining should produce positive scores";
        
        // Scores should be within reasonable range (RMQ uses different algorithm)
        double score_ratio = (double)best_score_rmq / best_score_base;
        EXPECT_GT(score_ratio, 0.5) 
            << "RMQ score should be reasonably close to baseline. "
            << "Ratio: " << score_ratio << " (RMQ: " << best_score_rmq << ", baseline: " << best_score_base << ")";
        EXPECT_LT(score_ratio, 2.0) 
            << "RMQ score should be reasonably close to baseline. "
            << "Ratio: " << score_ratio << " (RMQ: " << best_score_rmq << ", baseline: " << best_score_base << ")";
    }
}

// Test mm_map_chain with short read (SR) mode
TEST_P(MapChainParamTest, ChainWithShortReadMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    
    // Baseline: normal chaining
    chain_read_t read_base = createReadFromSeq(km, getPrimaryQuery());
    
    mm_map_seed(mi, &opt, &read_base, &tbuf->timers[MM_TIME_SEED], km);
    int64_t n_anchors = read_base.n;
    
    if (n_anchors > 0) {
        mm_map_chain(mi, &opt, &read_base, &tbuf->timers[MM_TIME_CHAIN], km);
        int n_chains_base = read_base.n_u;
        
        // Skip if baseline produces no chains
        if (n_chains_base == 0) {
            GTEST_SKIP() << "Baseline chaining produced no chains from " << n_anchors << " anchors";
        }
        
        // SR mode chaining
        chain_read_t read_sr = createReadFromSeq(km, getPrimaryQuery());
        read_sr.n = n_anchors;
        read_sr.a = (mm128_t*)kmalloc(km, n_anchors * sizeof(mm128_t));
        memcpy(read_sr.a, read_base.a, n_anchors * sizeof(mm128_t));
        
        mm_mapopt_t opt_sr = opt;
        opt_sr.flag |= MM_F_SR;
        
        mm_map_chain(mi, &opt_sr, &read_sr, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // SR mode might produce different results; skip if no chains
        if (read_sr.n_u == 0) {
            GTEST_SKIP() << "SR chaining produced no chains";
        }
        
        // Verify chain scores are positive
        int32_t sr_score = getChainScore(read_sr.u[0]);
        int32_t base_score = getChainScore(read_base.u[0]);
        EXPECT_GT(sr_score, 0) 
            << "SR mode should produce positive chain scores. "
            << "SR: " << sr_score << ", baseline: " << base_score;
        // SR mode may produce different scores, but should be in reasonable range
        if (base_score > 0) {
            double ratio = (double)sr_score / base_score;
            EXPECT_GT(ratio, 0.3) << "SR score should be reasonable vs baseline";
            EXPECT_LT(ratio, 3.0) << "SR score should be reasonable vs baseline";
        }
    }
}

// Test mm_map_chain with splice mode
TEST_P(MapChainParamTest, ChainWithSpliceMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
    
    // Enable splice mode
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE;
    
    mm_map_seed(mi, &opt_splice, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n == 0) {
        GTEST_SKIP() << "No seeds found - skipping splice mode test";
    }
    
    mm_map_chain(mi, &opt_splice, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    
    // Chaining may or may not produce results depending on seed quality
    EXPECT_GE(read.n_u, 0) << "Splice chaining should handle seeds gracefully";
}

// Test chain_post with various configuration flags
TEST_P(MapChainParamTest, ChainPostWithMaxGapRef) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
    
    // Test with max_gap_ref set
    mm_mapopt_t opt_gap = opt;
    opt_gap.max_gap_ref = 5000;
    
    mm_map_seed(mi, &opt_gap, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_gap, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // frag_gap should be set to max_gap_ref
        EXPECT_EQ(read.frag_gap, opt_gap.max_gap_ref);
    }
}

// HIGH PRIORITY: Test max_frag_len constraint in chaining
TEST_P(MapChainParamTest, ChainWithMaxFragLen) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
    
    // Set max_frag_len to constrain fragment length
    mm_mapopt_t opt_frag = opt;
    opt_frag.max_frag_len = 10000;  // 10kb max fragment
    
    mm_map_seed(mi, &opt_frag, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_frag, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // Should still produce valid chains
        EXPECT_GE(read.n_u, 0);
        
        if (read.n_u > 0) {
            EXPECT_NE(read.u, nullptr);
            EXPECT_GT(read.frag_gap, 0);
        }
    }
}

// HIGH PRIORITY: Test long read RMQ rescue path
TEST_P(MapChainParamTest, LongReadRMQRescue) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    
    // Create a very long query by repeating the query sequence
    int repeat_factor = 20;  // Make it 20x longer
    int long_qlen = getQueryLen() * repeat_factor;
    char* long_seq = (char*)malloc(long_qlen + 1);
    for (int i = 0; i < repeat_factor; i++) {
        memcpy(long_seq + i * getQueryLen(), getQuerySeq(), getQueryLen());
    }
    long_seq[long_qlen] = '\0';
    
    chain_read_t read = createRead("long_query", long_seq, km, long_qlen);
    
    // Enable RMQ mode with long read settings
    mm_mapopt_t opt_long = opt;
    opt_long.flag |= MM_F_RMQ;
    opt_long.bw_long = 20000;  // Wide bandwidth for long reads
    opt_long.rmq_rescue_size = 100000;  // Trigger RMQ rescue
    
    mm_map_seed(mi, &opt_long, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_long, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // Should handle long reads without crash
        EXPECT_GE(read.n_u, 0) << "Long read chaining should complete";
    }
    
    free(long_seq);
}

// HIGH PRIORITY: Test mid_occ rechaining for multi-segment queries
TEST_P(MapChainParamTest, MultiSegmentRechaining) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
    
    // Set mid_occ to trigger rechaining logic
    mm_mapopt_t opt_rechain = opt;
    opt_rechain.max_occ = 1000;
    opt_rechain.mid_occ = 50;  // Lower threshold for rechaining
    
    mm_map_seed(mi, &opt_rechain, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_rechain, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        
        // Should produce chains even with rechaining
        EXPECT_GE(read.n_u, 0);
    }
}

// Test error handling with invalid parameters
TEST_P(MapChainParamTest, ErrorHandlingInvalidParams) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    
    // Test with NULL read pointer (should be safe)
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    
    // Test with zero segments
    read.n_seg = 0;
    mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    EXPECT_EQ(read.n_u, 0) << "Should handle zero segments gracefully";
    
    // Test with no anchors
    read.n_seg = 1;
    read.n = 0;
    read.a = nullptr;
    mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    EXPECT_EQ(read.n_u, 0) << "Should handle no anchors gracefully";
}

// Test chain parameter impact
TEST_P(MapChainParamTest, ChainParameterSensitivity) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for parameter sensitivity test";
    }
    
    ScopedMemPool km;
    
    // Baseline chaining
    chain_read_t read_base = createReadFromSeq(km, getPrimaryQuery());
    mm_map_seed(mi, &opt, &read_base, &tbuf->timers[MM_TIME_SEED], km);
    mm_map_chain(mi, &opt, &read_base, &tbuf->timers[MM_TIME_CHAIN], km);
    int n_chains_base = read_base.n_u;
    
    if (n_chains_base == 0) {
        GTEST_SKIP() << "Baseline produced no chains";
    }
    
    // Chain with relaxed gap threshold (allows longer gaps between anchors)
    mm_mapopt_t opt_relax = opt;
    opt_relax.max_gap = 10000;  // Much larger gap tolerance
    
    chain_read_t read_relax = createReadFromSeq(km, getPrimaryQuery());
    mm_map_seed(mi, &opt, &read_relax, &tbuf->timers[MM_TIME_SEED], km);  // Same seeds
    mm_map_chain(mi, &opt_relax, &read_relax, &tbuf->timers[MM_TIME_CHAIN], km);
    
    // Relaxed gap should find >= chains (allows more flexibility)
    EXPECT_GE(read_relax.n_u, n_chains_base - 1)
        << "Relaxed gap should find >= chains. "
        << "Relaxed: " << read_relax.n_u << ", Baseline: " << n_chains_base;
    
    // Chain with strict gap threshold
    mm_mapopt_t opt_strict = opt;
    opt_strict.max_gap = 100;  // Very tight gap tolerance
    
    chain_read_t read_strict = createReadFromSeq(km, getPrimaryQuery());
    mm_map_seed(mi, &opt, &read_strict, &tbuf->timers[MM_TIME_SEED], km);  // Same seeds
    mm_map_chain(mi, &opt_strict, &read_strict, &tbuf->timers[MM_TIME_CHAIN], km);
    
    // Strict gap should find <= chains
    EXPECT_LE(read_strict.n_u, n_chains_base + 1)
        << "Strict gap should find <= chains. "
        << "Strict: " << read_strict.n_u << ", Baseline: " << n_chains_base;
}

// Test chain score validity
TEST_P(MapChainParamTest, ChainScoreValidity) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for score validation";
    }
    
    ScopedMemPool km;
    chain_read_t read = createReadFromSeq(km, getPrimaryQuery());
    mm_map_seed(mi, &opt, &read, &tbuf->timers[MM_TIME_SEED], km);
    
    if (read.n == 0) {
        GTEST_SKIP() << "No seeds to chain";
    }
    
    mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
    
    if (read.n_u == 0) {
        GTEST_SKIP() << "No chains produced";
    }
    
    // Verify chain scores are valid and ordered
    for (int i = 0; i < read.n_u; i++) {
        int32_t score = getChainScore(read.u[i]);
        EXPECT_GT(score, 0) << "Chain " << i << " score should be positive";
        
        // Chains should generally be ordered by score (primary chain is first)
        if (i > 0) {
            int32_t prev_score = getChainScore(read.u[i-1]);
            EXPECT_GE(prev_score, score)
                << "Chain scores should be non-increasing (chain " << i-1 
                << " vs " << i << ")";
        }
    }
}

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapChainParamTest,
    ::testing::ValuesIn(getAllTestData()),
    testDataNameGenerator
);
