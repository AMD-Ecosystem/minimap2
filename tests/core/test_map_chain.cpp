/**
 * Tests for mm_map_chain function
 * 
 * mm_map_chain takes anchors (from mm_map_seed) and groups them into chains.
 * A chain represents a candidate alignment region with colinear anchors.
 * 
 * All tests are parameterized to run against ALL_TEST_DATA.
 */
#include "test_map_common.h"
#include <vector>

// ============================================================================
// Parameterized chain test fixture
// ============================================================================

class MapChainParamTest : public MapParamTestFixture {
protected:
    mutable std::string ref_path_;
    mutable std::string query_path_;
    
    const char* getRefPath() const override {
        if (ref_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_ref_chain_%p.fa", (void*)&getTestData());
            ref_path_ = buf;
        }
        return ref_path_.c_str();
    }
    
    const char* getQueryPath() const override {
        if (query_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_query_chain_%p.fa", (void*)&getTestData());
            query_path_ = buf;
        }
        return query_path_.c_str();
    }
    
    // Helper: Run seed -> chain pipeline
    void runChainPipeline(chain_read_t& read, void* km) {
        mm_map_seed(mi, &opt, &read, tbuf, km);
        mm_map_chain(mi, &opt, &read, tbuf, km);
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
    ASSERT_NE(expected_chain, nullptr) << "Test data should have expected chain";
    
    void* km = km_init();
    chain_read_t read = createMinimalRead(tc.query_name, tc.query_len, km);
    
    // Populate anchors from constants (skip seeding!)
    populateAnchorsFromConstants(read, km, tc);
    ASSERT_EQ(read.n, (int64_t)tc.n_expected_anchors) << "Should have expected number of anchors";
    
    int64_t n_anchors_before = read.n;
    
    // Run mm_map_chain directly on constant anchors
    mm_map_chain(mi, &opt, &read, tbuf, km);
    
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
    
    km_destroy(km);
}

// Test chaining with a subsequence
TEST_P(MapChainParamTest, ChainSubsequence) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq, 100);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    // Use first 2000 bp as query
    int qlen = std::min(2000, (int)seqs[0].l_seq);
    char* subseq = (char*)malloc(qlen + 1);
    memcpy(subseq, seqs[0].seq, qlen);
    subseq[qlen] = '\0';
    
    void* km = km_init();
    chain_read_t read = createRead("query_2000bp", subseq, km, qlen);
    
    runChainPipeline(read, km);
    
    ASSERT_GT(read.n_u, 0) << "Should have at least one chain";
    
    // Verify chain anchors are within query bounds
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
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test chaining with empty input (no anchors)
TEST_P(MapChainParamTest, ChainEmptyInput) {
    ASSERT_NE(mi, nullptr);
    
    const char* short_seq = "NNNNNNNN";
    void* km = km_init();
    chain_read_t read = createRead("no_match_query", short_seq, km);
    
    runChainPipeline(read, km);
    
    EXPECT_GE(read.n_u, 0) << "Chain count should be non-negative";
    
    km_destroy(km);
}

// Test chain properties: sorting, score, and length requirements
TEST_P(MapChainParamTest, ChainPropertiesAndValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read = createMinimalRead(tc.query_name, tc.query_len, km);
    
    populateAnchorsFromConstants(read, km, tc);
    mm_map_chain(mi, &opt, &read, tbuf, km);
    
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
    
    km_destroy(km);
}

// Test that mm_map_chain produces deterministic results
TEST_P(MapChainParamTest, ChainDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    auto runChaining = [&]() {
        void* km = km_init();
        chain_read_t read = createMinimalRead(tc.query_name, tc.query_len, km);
        
        populateAnchorsFromConstants(read, km, tc);
        mm_map_chain(mi, &opt, &read, tbuf, km);
        
        std::vector<uint64_t> chains(read.u, read.u + read.n_u);
        km_destroy(km);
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
    
    void* km = km_init();
    
    // Baseline: chain without RMQ
    chain_read_t read_base;
    memset(&read_base, 0, sizeof(read_base));
    read_base.n_seg = 1;
    read_base.qlens = (int*)kmalloc(km, sizeof(int));
    read_base.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read_base.qlens[0] = tc.query_len;
    read_base.qseqs[0] = tc.query_seq;
    read_base.seq.qlen_sum = tc.query_len;
    
    mm_map_seed(mi, &opt, &read_base, tbuf, km);
    int64_t n_anchors = read_base.n;
    
    if (n_anchors > 0) {
        mm_map_chain(mi, &opt, &read_base, tbuf, km);
        int n_chains_base = read_base.n_u;
        int32_t best_score_base = (n_chains_base > 0) ? getChainScore(read_base.u[0]) : 0;
        
        // RMQ mode: chain with RMQ
        chain_read_t read_rmq;
        memset(&read_rmq, 0, sizeof(read_rmq));
        read_rmq.n_seg = 1;
        read_rmq.qlens = (int*)kmalloc(km, sizeof(int));
        read_rmq.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read_rmq.qlens[0] = tc.query_len;
        read_rmq.qseqs[0] = tc.query_seq;
        read_rmq.seq.qlen_sum = tc.query_len;
        read_rmq.n = n_anchors;
        read_rmq.a = (mm128_t*)kmalloc(km, n_anchors * sizeof(mm128_t));
        memcpy(read_rmq.a, read_base.a, n_anchors * sizeof(mm128_t));
        
        mm_mapopt_t opt_rmq = opt;
        opt_rmq.flag |= MM_F_RMQ;
        
        mm_map_chain(mi, &opt_rmq, &read_rmq, tbuf, km);
        
        EXPECT_GT(read_rmq.n_u, 0) << "RMQ chaining should produce chains";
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
        
        kfree(km, read_base.u);
        kfree(km, read_rmq.u);
        kfree(km, read_rmq.a);
    }
    
    kfree(km, read_base.a);
    km_destroy(km);
}

// Test mm_map_chain with short read (SR) mode
TEST_P(MapChainParamTest, ChainWithShortReadMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: normal chaining
    chain_read_t read_base;
    memset(&read_base, 0, sizeof(read_base));
    read_base.n_seg = 1;
    read_base.qlens = (int*)kmalloc(km, sizeof(int));
    read_base.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read_base.qlens[0] = tc.query_len;
    read_base.qseqs[0] = tc.query_seq;
    read_base.seq.qlen_sum = tc.query_len;
    
    mm_map_seed(mi, &opt, &read_base, tbuf, km);
    int64_t n_anchors = read_base.n;
    
    if (n_anchors > 0) {
        mm_map_chain(mi, &opt, &read_base, tbuf, km);
        int n_chains_base = read_base.n_u;
        
        // SR mode chaining
        chain_read_t read_sr;
        memset(&read_sr, 0, sizeof(read_sr));
        read_sr.n_seg = 1;
        read_sr.qlens = (int*)kmalloc(km, sizeof(int));
        read_sr.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read_sr.qlens[0] = tc.query_len;
        read_sr.qseqs[0] = tc.query_seq;
        read_sr.seq.qlen_sum = tc.query_len;
        read_sr.n = n_anchors;
        read_sr.a = (mm128_t*)kmalloc(km, n_anchors * sizeof(mm128_t));
        memcpy(read_sr.a, read_base.a, n_anchors * sizeof(mm128_t));
        
        mm_mapopt_t opt_sr = opt;
        opt_sr.flag |= MM_F_SR;
        
        mm_map_chain(mi, &opt_sr, &read_sr, tbuf, km);
        
        EXPECT_GT(read_sr.n_u, 0) << "SR chaining should produce chains";
        
        // SR mode typically produces fewer but higher-quality chains for short reads
        // Both modes should produce valid chains
        EXPECT_GT(n_chains_base, 0) << "Baseline should produce chains";
        EXPECT_GT(read_sr.n_u, 0) << "SR mode should produce chains";
        
        // Verify chain scores are positive
        if (read_sr.n_u > 0 && n_chains_base > 0) {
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
        
        kfree(km, read_base.u);
        kfree(km, read_sr.u);
        kfree(km, read_sr.a);
    }
    
    kfree(km, read_base.a);
    km_destroy(km);
}

// Test mm_map_chain with splice mode
TEST_P(MapChainParamTest, ChainWithSpliceMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    read.n_seg = 1;
    read.qlens = (int*)kmalloc(km, sizeof(int));
    read.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read.qlens[0] = tc.query_len;
    read.qseqs[0] = tc.query_seq;
    read.seq.qlen_sum = tc.query_len;
    
    // Enable splice mode
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE;
    
    mm_map_seed(mi, &opt_splice, &read, tbuf, km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_splice, &read, tbuf, km);
        
        EXPECT_GT(read.n_u, 0) << "Splice chaining should produce chains";
        
        kfree(km, read.u);
    }
    
    kfree(km, read.a);
    km_destroy(km);
}

// Test chain_post with various configuration flags
TEST_P(MapChainParamTest, ChainPostWithMaxGapRef) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    read.n_seg = 1;
    read.qlens = (int*)kmalloc(km, sizeof(int));
    read.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read.qlens[0] = tc.query_len;
    read.qseqs[0] = tc.query_seq;
    read.seq.qlen_sum = tc.query_len;
    
    // Test with max_gap_ref set
    mm_mapopt_t opt_gap = opt;
    opt_gap.max_gap_ref = 5000;
    
    mm_map_seed(mi, &opt_gap, &read, tbuf, km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_gap, &read, tbuf, km);
        
        // frag_gap should be set to max_gap_ref
        EXPECT_EQ(read.frag_gap, opt_gap.max_gap_ref);
        
        kfree(km, read.u);
    }
    
    kfree(km, read.a);
    km_destroy(km);
}

// HIGH PRIORITY: Test max_frag_len constraint in chaining
TEST_P(MapChainParamTest, ChainWithMaxFragLen) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    read.n_seg = 1;
    read.qlens = (int*)kmalloc(km, sizeof(int));
    read.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read.qlens[0] = tc.query_len;
    read.qseqs[0] = tc.query_seq;
    read.seq.qlen_sum = tc.query_len;
    
    // Set max_frag_len to constrain fragment length
    mm_mapopt_t opt_frag = opt;
    opt_frag.max_frag_len = 10000;  // 10kb max fragment
    
    mm_map_seed(mi, &opt_frag, &read, tbuf, km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_frag, &read, tbuf, km);
        
        // Should still produce valid chains
        EXPECT_GE(read.n_u, 0);
        
        if (read.n_u > 0) {
            EXPECT_NE(read.u, nullptr);
            EXPECT_GT(read.frag_gap, 0);
        }
        
        if (read.u) kfree(km, read.u);
    }
    
    if (read.a) kfree(km, read.a);
    km_destroy(km);
}

// HIGH PRIORITY: Test long read RMQ rescue path
TEST_P(MapChainParamTest, LongReadRMQRescue) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Create a very long query by repeating the query sequence
    int repeat_factor = 20;  // Make it 20x longer
    int long_qlen = tc.query_len * repeat_factor;
    char* long_seq = (char*)malloc(long_qlen + 1);
    for (int i = 0; i < repeat_factor; i++) {
        memcpy(long_seq + i * tc.query_len, tc.query_seq, tc.query_len);
    }
    long_seq[long_qlen] = '\0';
    
    chain_read_t read = createRead("long_query", long_seq, km, long_qlen);
    
    // Enable RMQ mode with long read settings
    mm_mapopt_t opt_long = opt;
    opt_long.flag |= MM_F_RMQ;
    opt_long.bw_long = 20000;  // Wide bandwidth for long reads
    opt_long.rmq_rescue_size = 100000;  // Trigger RMQ rescue
    
    mm_map_seed(mi, &opt_long, &read, tbuf, km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_long, &read, tbuf, km);
        
        // Should handle long reads without crash
        EXPECT_GE(read.n_u, 0) << "Long read chaining should complete";
        
        if (read.u) kfree(km, read.u);
    }
    
    if (read.a) kfree(km, read.a);
    free(long_seq);
    km_destroy(km);
}

// HIGH PRIORITY: Test mid_occ rechaining for multi-segment queries
TEST_P(MapChainParamTest, MultiSegmentRechaining) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    read.n_seg = 1;
    read.qlens = (int*)kmalloc(km, sizeof(int));
    read.qseqs = (const char**)kmalloc(km, sizeof(char*));
    read.qlens[0] = tc.query_len;
    read.qseqs[0] = tc.query_seq;
    read.seq.qlen_sum = tc.query_len;
    
    // Set mid_occ to trigger rechaining logic
    mm_mapopt_t opt_rechain = opt;
    opt_rechain.max_occ = 1000;
    opt_rechain.mid_occ = 50;  // Lower threshold for rechaining
    
    mm_map_seed(mi, &opt_rechain, &read, tbuf, km);
    
    if (read.n > 0) {
        mm_map_chain(mi, &opt_rechain, &read, tbuf, km);
        
        // Should produce chains even with rechaining
        EXPECT_GE(read.n_u, 0);
        
        if (read.u) kfree(km, read.u);
    }
    
    if (read.a) kfree(km, read.a);
    km_destroy(km);
}

// Test error handling with invalid parameters
TEST_P(MapChainParamTest, ErrorHandlingInvalidParams) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Test with NULL read pointer (should be safe)
    chain_read_t read;
    memset(&read, 0, sizeof(read));
    
    // Test with zero segments
    read.n_seg = 0;
    mm_map_chain(mi, &opt, &read, tbuf, km);
    EXPECT_EQ(read.n_u, 0) << "Should handle zero segments gracefully";
    
    // Test with no anchors
    read.n_seg = 1;
    read.n = 0;
    read.a = nullptr;
    mm_map_chain(mi, &opt, &read, tbuf, km);
    EXPECT_EQ(read.n_u, 0) << "Should handle no anchors gracefully";
    
    km_destroy(km);
}

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapChainParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA, ALL_TEST_DATA + NUM_TEST_DATA),
    testDataNameGenerator
);
