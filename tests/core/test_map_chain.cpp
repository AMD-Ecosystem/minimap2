#include "test_map_common.h"

// Expected chain values for MT-human vs MT-orang (for regression testing)
static const int32_t EXPECTED_CHAIN0_SCORE = 3187;
static const int32_t EXPECTED_CHAIN0_LEN = 342;
static const uint32_t EXPECTED_FIRST_QPOS = 75;
static const uint32_t EXPECTED_FIRST_TPOS = 651;
static const uint32_t EXPECTED_LAST_QPOS = 16017;
static const uint32_t EXPECTED_LAST_TPOS = 16561;

// Use unique temp file paths to avoid collision with other tests
class MapChainTest : public MapTestFixture {
protected:
    const char* getRefPath() const override { return "/tmp/mt_human_chain.fa"; }
    const char* getQueryPath() const override { return "/tmp/mt_orang_chain.fa"; }
    
    // Helper: Run seed -> chain pipeline
    void runChainPipeline(chain_read_t& read, void* km) {
        mm_map_seed(mi, &opt, &read, tbuf, km);
        mm_map_chain(mi, &opt, &read, tbuf, km);
    }
    
    // Helper: Get chain score from u array
    static int32_t getChainScore(uint64_t u) {
        return (int32_t)(u >> 32);
    }
    
    // Helper: Get chain length from u array
    static int32_t getChainLen(uint64_t u) {
        return (int32_t)(u & 0xFFFFFFFF);
    }
};

// Test that mm_map_chain produces valid chains from mm_map_seed output
TEST_F(MapChainTest, ChainRealSequence) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr) << "Failed to read query sequences";
    ASSERT_GT(n_seq, 0);
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    // Step 1: Run mm_map_seed to get anchors
    mm_map_seed(mi, &opt, &read, tbuf, km);
    ASSERT_GT(read.n, 0) << "Should have anchors after mm_map_seed";
    int64_t n_anchors_before = read.n;
    EXPECT_GT(read.n_mini_pos, 0) << "Should have minimizer positions";
    
    // Step 2: Run mm_map_chain to chain the anchors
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
    
    EXPECT_EQ(chain0_score, EXPECTED_CHAIN0_SCORE) << "Chain 0 score mismatch";
    EXPECT_EQ(chain0_len, EXPECTED_CHAIN0_LEN) << "Chain 0 anchor count mismatch";
    
    // Verify anchor positions
    uint32_t first_qpos = (uint32_t)(read.a[0].y & 0xFFFFFFFF);
    uint32_t first_tpos = (uint32_t)(read.a[0].x);
    EXPECT_EQ(first_qpos, EXPECTED_FIRST_QPOS) << "First anchor query position mismatch";
    EXPECT_EQ(first_tpos, EXPECTED_FIRST_TPOS) << "First anchor target position mismatch";
    
    uint32_t last_qpos = (uint32_t)(read.a[chain0_len - 1].y & 0xFFFFFFFF);
    uint32_t last_tpos = (uint32_t)(read.a[chain0_len - 1].x);
    EXPECT_EQ(last_qpos, EXPECTED_LAST_QPOS) << "Last anchor query position mismatch";
    EXPECT_EQ(last_tpos, EXPECTED_LAST_TPOS) << "Last anchor target position mismatch";
    
    // Verify span
    EXPECT_EQ(last_qpos - first_qpos, EXPECTED_LAST_QPOS - EXPECTED_FIRST_QPOS) << "Query span mismatch";
    EXPECT_EQ(last_tpos - first_tpos, EXPECTED_LAST_TPOS - EXPECTED_FIRST_TPOS) << "Target span mismatch";
    
    // Verify strand (forward strand: high bit of x should be 0)
    EXPECT_EQ(read.a[0].x >> 63, 0u) << "First anchor should be on forward strand";
    
    // Cleanup
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test chaining with a subsequence
TEST_F(MapChainTest, ChainSubsequence) {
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
    chain_read_t read = createRead("MT_orang_2000bp", subseq, km);
    
    // Run pipeline
    runChainPipeline(read, km);
    
    // Validate chain outputs
    ASSERT_GT(read.n_u, 0) << "Should have at least one chain";
    
    // Verify chain anchors are within query bounds
    int64_t anchor_offset = 0;
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        for (int32_t j = 0; j < chain_len; j++) {
            uint32_t q_pos = (uint32_t)(read.a[anchor_offset + j].y & 0xFFFFFFFF);
            EXPECT_LT(q_pos, (uint32_t)qlen) 
                << "Query position should be within bounds";
        }
        anchor_offset += chain_len;
    }
    
    // Cleanup
    free(subseq);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test chaining with empty input (no anchors)
TEST_F(MapChainTest, ChainEmptyInput) {
    ASSERT_NE(mi, nullptr);
    
    const char* short_seq = "NNNNNNNN"; // Very short, unlikely to match
    void* km = km_init();
    chain_read_t read = createRead("no_match_query", short_seq, km);
    
    // Run pipeline (may produce no anchors/chains)
    runChainPipeline(read, km);
    
    // Should handle gracefully - either 0 chains or empty results
    EXPECT_GE(read.n_u, 0) << "Chain count should be non-negative";
    
    km_destroy(km);
}

// Test that chains are sorted by score (descending)
TEST_F(MapChainTest, ChainsSortedByScore) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    runChainPipeline(read, km);
    
    // Verify chains are sorted by score (descending)
    if (read.n_u > 1) {
        for (int i = 1; i < read.n_u; i++) {
            int32_t prev_score = getChainScore(read.u[i-1]);
            int32_t curr_score = getChainScore(read.u[i]);
            EXPECT_GE(prev_score, curr_score) 
                << "Chains should be sorted by score descending at index " << i;
        }
    }
    
    // Cleanup
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test chain score and length relationship
TEST_F(MapChainTest, ChainScoreAndLength) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    runChainPipeline(read, km);
    
    // For each chain, score should generally correlate with length
    // (though not strictly linear due to gap penalties)
    for (int i = 0; i < read.n_u; i++) {
        int32_t chain_len = getChainLen(read.u[i]);
        int32_t chain_score = getChainScore(read.u[i]);
        
        // Score should be at least min_chain_score (from opt)
        EXPECT_GE(chain_score, opt.min_chain_score) 
            << "Chain " << i << " score should meet minimum threshold";
        
        // Length should be at least min_cnt (from opt)
        EXPECT_GE(chain_len, opt.min_cnt) 
            << "Chain " << i << " length should meet minimum count";
    }
    
    // Cleanup
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}
