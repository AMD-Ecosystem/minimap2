/**
 * Tests for mm_map function
 * 
 * mm_map is the main entry point for mapping a single query sequence to a reference index.
 * It orchestrates all three mapping stages:
 * 1. Seed: finds k-mer matches (anchors)
 * 2. Chain: groups anchors into colinear chains
 * 3. Align: performs sequence alignment
 * 
 * mm_map is a wrapper around mm_map_frag with n_segs=1 for single-segment reads.
 * All tests are parameterized to run against ALL_TEST_DATA.
 */
#include "test_map_common.h"
#include <vector>

// ============================================================================
// Parameterized test fixture
// ============================================================================

class MapParamTest : public MapParamTestFixture {
protected:
    mutable std::string ref_path_;
    mutable std::string query_path_;
    
    const char* getRefPath() const override {
        if (ref_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_ref_map_%p.fa", (void*)&getTestData());
            ref_path_ = buf;
        }
        return ref_path_.c_str();
    }
    
    const char* getQueryPath() const override {
        if (query_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_query_map_%p.fa", (void*)&getTestData());
            query_path_ = buf;
        }
        return query_path_.c_str();
    }
    
    void SetUp() override {
        MapParamTestFixture::SetUp();
        opt.flag |= MM_F_CIGAR;  // Enable CIGAR string generation
    }
};

// ============================================================================
// Basic functionality tests
// ============================================================================

// Test basic mapping functionality
TEST_P(MapParamTest, BasicMapping) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    ASSERT_NE(expected, nullptr) << "Test data should have expected alignment";
    
    // Call mm_map
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    // Verify we got results
    ASSERT_GT(n_regs, 0) << "Should have at least one alignment";
    ASSERT_NE(regs, nullptr) << "Alignment array should be allocated";
    
    mm_reg1_t* r = &regs[0];  // Primary alignment
    
    // Basic sanity checks
    EXPECT_GE(r->rid, 0) << "Reference ID should be valid";
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GE(r->qs, 0) << "Query start should be non-negative";
    EXPECT_GT(r->qe, r->qs) << "Query end should be greater than start";
    EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
    EXPECT_GT(r->re, r->rs) << "Reference end should be greater than start";
    EXPECT_LE(r->mapq, 60) << "Mapping quality should be <= 60";
    
    // Verify alignment matches expected values
    EXPECT_EQ(n_regs, tc.n_expected_alignments) << "Number of alignments should match";
    EXPECT_EQ(r->score, expected->score) << "Alignment score should match";
    EXPECT_EQ(r->qs, expected->qs) << "Query start should match";
    EXPECT_EQ(r->qe, expected->qe) << "Query end should match";
    EXPECT_EQ(r->rs, expected->rs) << "Reference start should match";
    EXPECT_EQ(r->re, expected->re) << "Reference end should match";
    EXPECT_EQ(r->mapq, expected->mapq) << "Mapping quality should match";
    EXPECT_EQ(r->rev, expected->rev) << "Strand should match";
    
    // Verify CIGAR is present
    ASSERT_NE(r->p, nullptr) << "CIGAR information should be present";
    EXPECT_GT(r->p->n_cigar, 0) << "Should have CIGAR operations";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test that mm_map handles empty query gracefully
TEST_P(MapParamTest, EmptyQuery) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, 0, "", &n_regs, tbuf, &opt, "empty_query");
    
    // Should return 0 alignments for empty query
    EXPECT_EQ(n_regs, 0) << "Empty query should produce no alignments";
    EXPECT_EQ(regs, nullptr) << "Empty query should not allocate alignment array";
}

// Test mapping with CIGAR disabled
TEST_P(MapParamTest, MappingWithoutCIGAR) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Disable CIGAR flag
    mm_mapopt_t opt_no_cigar = opt;
    opt_no_cigar.flag &= ~MM_F_CIGAR;
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt_no_cigar, tc.query_name);
    
    // Should still get alignments
    ASSERT_GT(n_regs, 0) << "Should have alignments even without CIGAR";
    ASSERT_NE(regs, nullptr);
    
    mm_reg1_t* r = &regs[0];
    
    // Basic fields should still be valid
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GT(r->qe, r->qs) << "Query span should be valid";
    EXPECT_GT(r->re, r->rs) << "Reference span should be valid";
    
    // CIGAR should be absent
    EXPECT_EQ(r->p, nullptr) << "CIGAR should be NULL when MM_F_CIGAR is disabled";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test mapping quality calculation
TEST_P(MapParamTest, MappingQuality) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0) << "Should have alignments";
    
    // Check mapping quality for all alignments
    for (int i = 0; i < n_regs; i++) {
        mm_reg1_t* r = &regs[i];
        
        EXPECT_GE(r->mapq, 0) << "MAPQ should be >= 0 for alignment " << i;
        EXPECT_LE(r->mapq, 60) << "MAPQ should be <= 60 for alignment " << i;
        
        // Primary alignment should have highest MAPQ
        if (i == 0) {
            for (int j = 1; j < n_regs; j++) {
                EXPECT_GE(r->mapq, regs[j].mapq) 
                    << "Primary alignment should have highest or equal MAPQ";
            }
        }
        
        if (r->p) free(r->p);
    }
    
    free(regs);
}

// Test multiple alignments (secondary alignments)
TEST_P(MapParamTest, SecondaryAlignments) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Allow multiple secondary alignments
    mm_mapopt_t opt_multi = opt;
    opt_multi.best_n = 5;  // Report up to 5 best chains
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt_multi, tc.query_name);
    
    ASSERT_GT(n_regs, 0) << "Should have at least one alignment";
    
    // If we have multiple alignments, verify they're sorted by score
    if (n_regs > 1) {
        for (int i = 0; i < n_regs - 1; i++) {
            EXPECT_GE(regs[i].score, regs[i+1].score)
                << "Alignments should be sorted by score (descending)";
            
            // Check parent field
            if (i == 0) {
                EXPECT_EQ(regs[i].parent, regs[i].id)
                    << "Primary alignment should be its own parent";
            }
        }
    }
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test strand information
TEST_P(MapParamTest, StrandInformation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    ASSERT_NE(expected, nullptr);
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    mm_reg1_t* r = &regs[0];
    
    // Verify strand matches expected
    EXPECT_EQ(r->rev, expected->rev) << "Strand should match expected value";
    
    // Verify consistency: query and reference coords should be well-formed
    EXPECT_LT(r->qs, r->qe) << "Query start should always be less than end";
    EXPECT_LT(r->rs, r->re) << "Reference start should always be less than end";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test memory management - verify no leaks on repeated calls
TEST_P(MapParamTest, RepeatedCalls) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Call multiple times to check for memory issues
    for (int iter = 0; iter < 10; iter++) {
        int n_regs = 0;
        mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
        
        ASSERT_GT(n_regs, 0) << "Iteration " << iter << " should produce alignments";
        ASSERT_NE(regs, nullptr);
        
        // Verify first alignment is consistent
        EXPECT_GT(regs[0].score, 0) << "Score should be positive in iteration " << iter;
        
        // Cleanup
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p) free(regs[i].p);
        }
        free(regs);
    }
}

// Test with NULL query name
TEST_P(MapParamTest, NullQueryName) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, nullptr);
    
    ASSERT_GT(n_regs, 0) << "Should produce alignments even with NULL name";
    ASSERT_NE(regs, nullptr);
    
    // Basic validation
    EXPECT_GT(regs[0].score, 0) << "Should have valid alignment";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test coverage statistics
TEST_P(MapParamTest, AlignmentCoverage) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    mm_reg1_t* r = &regs[0];
    
    // Check alignment spans
    int query_span = r->qe - r->qs;
    int ref_span = r->re - r->rs;
    
    EXPECT_GT(query_span, 0) << "Query span should be positive";
    EXPECT_GT(ref_span, 0) << "Reference span should be positive";
    
    // Coverage should be substantial for good alignment
    float query_coverage = (float)query_span / tc.query_len;
    EXPECT_GT(query_coverage, 0.8f) << "Query coverage should be > 80% for test data";
    
    // Check match/block length
    EXPECT_GT(r->mlen, 0) << "Match length should be positive";
    EXPECT_GT(r->blen, 0) << "Block length should be positive";
    EXPECT_LE(r->mlen, r->blen) << "Match length should not exceed block length";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test CIGAR string validation
TEST_P(MapParamTest, CIGARValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    mm_reg1_t* r = &regs[0];
    ASSERT_NE(r->p, nullptr) << "CIGAR should be present with MM_F_CIGAR";
    ASSERT_GT(r->p->n_cigar, 0) << "Should have CIGAR operations";
    
    // Validate CIGAR operations
    int query_consumed = 0;
    int ref_consumed = 0;
    
    for (uint32_t i = 0; i < r->p->n_cigar; i++) {
        uint32_t op_len = r->p->cigar[i] >> 4;
        uint32_t op_type = r->p->cigar[i] & 0xf;
        
        EXPECT_GT(op_len, 0) << "CIGAR operation length should be positive";
        EXPECT_LE(op_type, 8) << "CIGAR operation type should be valid";
        
        // Count consumed bases
        switch (op_type) {
            case 0: // M
            case 7: // =
            case 8: // X
                query_consumed += op_len;
                ref_consumed += op_len;
                break;
            case 1: // I
                query_consumed += op_len;
                break;
            case 2: // D
            case 3: // N
                ref_consumed += op_len;
                break;
        }
    }
    
    // CIGAR should account for alignment span (within reasonable tolerance for clipping)
    EXPECT_LE(query_consumed, r->qe - r->qs) << "CIGAR query consumption should not exceed alignment span";
    EXPECT_LE(ref_consumed, r->re - r->rs) << "CIGAR ref consumption should not exceed alignment span";
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test alignment score consistency
TEST_P(MapParamTest, AlignmentScoreConsistency) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    mm_reg1_t* r = &regs[0];
    
    // Score should be positive and reasonable
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GT(r->mlen, 0) << "Match length should be positive";
    
    // DP scores should be populated when CIGAR is enabled
    if (r->p) {
        EXPECT_GT(r->p->dp_score, 0) << "DP score should be positive";
        EXPECT_GE(r->p->dp_max, r->p->dp_score) << "DP max should be >= DP score";
    }
    
    // Cleanup
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Test that reference ID is valid
TEST_P(MapParamTest, ReferenceIDValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    for (int i = 0; i < n_regs; i++) {
        mm_reg1_t* r = &regs[i];
        
        // Reference ID should be within valid range
        EXPECT_GE(r->rid, 0) << "Reference ID should be non-negative";
        EXPECT_LT(r->rid, (int32_t)mi->n_seq) << "Reference ID should be within index range";
        
        // Reference positions should be within sequence bounds
        EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
        EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) 
            << "Reference end should not exceed sequence length";
        
        if (r->p) free(r->p);
    }
    
    free(regs);
}

// Test with very short query
TEST_P(MapParamTest, ShortQuery) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Create a very short query (10bp)
    const char* short_seq = "ACGTACGTAC";
    int short_len = 10;
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, short_len, short_seq, &n_regs, tbuf, &opt, "short_query");
    
    // May or may not find alignments depending on k-mer size, but should not crash
    // If alignments found, they should be valid
    if (n_regs > 0 && regs != nullptr) {
        EXPECT_GE(regs[0].score, 0) << "If aligned, score should be non-negative";
        
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p) free(regs[i].p);
        }
        free(regs);
    }
}

// ============================================================================
// Register parameterized tests with all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA),
    testDataNameGenerator
);
