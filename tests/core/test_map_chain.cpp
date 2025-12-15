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
    chain_read_t read = createRead("query_2000bp", subseq, km);
    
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

// Test that chains are sorted by score (descending)
TEST_P(MapChainParamTest, ChainsSortedByScore) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read = createMinimalRead(tc.query_name, tc.query_len, km);
    
    populateAnchorsFromConstants(read, km, tc);
    mm_map_chain(mi, &opt, &read, tbuf, km);
    
    if (read.n_u > 1) {
        for (int i = 1; i < read.n_u; i++) {
            int32_t prev_score = getChainScore(read.u[i-1]);
            int32_t curr_score = getChainScore(read.u[i]);
            EXPECT_GE(prev_score, curr_score) 
                << "Chains should be sorted by score descending at index " << i;
        }
    }
    
    km_destroy(km);
}

// Test chain score and length relationship
TEST_P(MapChainParamTest, ChainScoreAndLength) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read = createMinimalRead(tc.query_name, tc.query_len, km);
    
    populateAnchorsFromConstants(read, km, tc);
    mm_map_chain(mi, &opt, &read, tbuf, km);
    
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

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapChainParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA, ALL_TEST_DATA + NUM_TEST_DATA),
    testDataNameGenerator
);
