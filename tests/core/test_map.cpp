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
// Buffer management tests
// ============================================================================

// Test mm_tbuf lifecycle (init, use, destroy) including NULL handling
TEST(TbufTest, BufferLifecycle) {
    // Test NULL buffer destruction (should be safe and not crash)
    mm_tbuf_destroy(nullptr);
    SUCCEED() << "NULL buffer destruction is safe";
    
    // Test normal lifecycle
    mm_tbuf_t* b = mm_tbuf_init();
    ASSERT_NE(b, nullptr) << "Buffer initialization should succeed";
    
    // Use the buffer and verify it's functional
    void* km = mm_tbuf_get_km(b);
    ASSERT_NE(km, nullptr) << "Buffer should provide valid memory pool";
    
    // Test that we can allocate from the pool
    void* test_alloc = kmalloc(km, 100);
    EXPECT_NE(test_alloc, nullptr) << "Should be able to allocate from buffer's pool";
    
    // Destroy the buffer (cleanup is automatic)
    mm_tbuf_destroy(b);
}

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
    
    freeAlignmentResults(regs, n_regs);
}

// Test edge case query lengths (empty and very short)
TEST_P(MapParamTest, EdgeCaseQueryLengths) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Test empty query (length 0)
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, 0, "", &n_regs, tbuf, &opt, "empty_query");
    EXPECT_EQ(n_regs, 0) << "Empty query should produce no alignments";
    EXPECT_EQ(regs, nullptr) << "Empty query should not allocate alignment array";
    
    // Test very short query (20bp, may be shorter than k-mer size)
    const char* short_seq = "ACGTACGTACGTACGTACGT";
    n_regs = 0;
    regs = mm_map(mi, 20, short_seq, &n_regs, tbuf, &opt, "short_query");
    
    // Short queries may or may not map depending on k-mer size and parameters
    EXPECT_GE(n_regs, 0) << "Short query should be handled gracefully";
    
    // Cleanup if alignments were produced
    if (regs) {
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p) free(regs[i].p);
        }
        free(regs);
    }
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

// Test mapping quality calculation and robustness (NULL names, repeated calls)
TEST_P(MapParamTest, MappingQualityAndRobustness) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Test 1: Normal mapping with quality checks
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
    
    // Test 2: Mapping with NULL query name
    n_regs = 0;
    regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, nullptr);
    ASSERT_GT(n_regs, 0) << "Should produce alignments even with NULL name";
    EXPECT_GT(regs[0].score, 0) << "Should have valid alignment with NULL name";
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
    
    // Test 3: Repeated calls for determinism and memory safety
    int first_score = 0;
    for (int iter = 0; iter < 3; iter++) {
        n_regs = 0;
        regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
        
        ASSERT_GT(n_regs, 0) << "Iteration " << iter << " should produce alignments";
        EXPECT_GT(regs[0].score, 0) << "Score should be positive in iteration " << iter;
        
        if (iter == 0) {
            first_score = regs[0].score;
        } else {
            EXPECT_EQ(regs[0].score, first_score) << "Results should be deterministic";
        }
        
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p) free(regs[i].p);
        }
        free(regs);
    }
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

// Test alignment coverage statistics and score consistency
TEST_P(MapParamTest, AlignmentMetrics) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0);
    
    mm_reg1_t* r = &regs[0];
    
    // Check alignment spans and coverage
    int query_span = r->qe - r->qs;
    int ref_span = r->re - r->rs;
    
    EXPECT_GT(query_span, 0) << "Query span should be positive";
    EXPECT_GT(ref_span, 0) << "Reference span should be positive";
    
    float query_coverage = (float)query_span / tc.query_len;
    EXPECT_GT(query_coverage, 0.8f) << "Query coverage should be > 80% for test data";
    
    // Check match/block length relationship
    EXPECT_GT(r->mlen, 0) << "Match length should be positive";
    EXPECT_GT(r->blen, 0) << "Block length should be positive";
    EXPECT_LE(r->mlen, r->blen) << "Match length should not exceed block length";
    
    // Verify score consistency
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    
    // Check DP scores when CIGAR is enabled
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
    for (uint32_t i = 0; i < r->p->n_cigar; i++) {
        uint32_t op_len = r->p->cigar[i] >> 4;
        uint32_t op_type = r->p->cigar[i] & 0xf;
        
        EXPECT_GT(op_len, 0) << "CIGAR operation length should be positive";
        EXPECT_LE(op_type, 8) << "CIGAR operation type should be valid";
    }
    
    // Validate CIGAR consumption using helper
    auto [query_consumed, ref_consumed] = calculateCigarConsumption(r);
    EXPECT_LE(query_consumed, r->qe - r->qs) << "CIGAR query consumption should not exceed alignment span";
    EXPECT_LE(ref_consumed, r->re - r->rs) << "CIGAR ref consumption should not exceed alignment span";
    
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



// Test memory pool management with cap_kalloc threshold
TEST_P(MapParamTest, MemoryPoolManagement) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Test 1: Memory pool with moderate cap_kalloc (triggers periodic resets)
    mm_mapopt_t opt_low_cap = opt;
    opt_low_cap.cap_kalloc = 1024 * 1024; // 1MB limit
    
    // Map the query multiple times to accumulate memory usage
    for (int iter = 0; iter < 3; iter++) {
        int n_regs = 0;
        mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt_low_cap, tc.query_name);
        
        EXPECT_GT(n_regs, 0) << "Iteration " << iter << " should produce alignments";
        
        // Cleanup allocations outside the pool
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p) free(regs[i].p);
        }
        free(regs);
    }
    
    // Get km after all operations (pool may have been reset)
    void* km = mm_tbuf_get_km(tbuf);
    ASSERT_NE(km, nullptr) << "Thread buffer should have valid memory pool after resets";
    
    // Verify memory pool statistics (leak detection)
    km_stat_t kmst;
    km_stat(km, &kmst);
    
    // Verify memory pool consistency (no leaks)
    EXPECT_EQ(kmst.n_blocks, kmst.n_cores) 
        << "Memory leak detected: n_blocks != n_cores. "
        << "Blocks: " << kmst.n_blocks << ", Cores: " << kmst.n_cores;
    
    // Verify capacity accounting
    EXPECT_EQ(kmst.capacity, kmst.meta_size + kmst.available)
        << "Memory accounting error: capacity != meta_size + available";
    
    // Test 2: Extreme case - very small cap_kalloc with mm_map_frag
    mm_mapopt_t opt_very_small = opt;
    opt_very_small.cap_kalloc = 1024;  // 1KB limit (triggers frequent resets)
    
    int n_regs[1] = {0};
    mm_reg1_t* regs_frag[1] = {nullptr};
    const char* query_seq_ptr = tc.query_seq;
    
    mm_map_frag(mi, 1, &tc.query_len, &query_seq_ptr, n_regs, regs_frag, tbuf, &opt_very_small, tc.query_name);
    
    // Should work even with aggressive memory limit (multiple resets expected)
    EXPECT_GE(n_regs[0], 0) << "Should handle extreme cap_kalloc without crash";
    
    if (n_regs[0] > 0) {
        EXPECT_NE(regs_frag[0], nullptr) << "Results should be allocated if n_regs > 0";
        for (int i = 0; i < n_regs[0]; i++) {
            if (regs_frag[0][i].p) free(regs_frag[0][i].p);
        }
        free(regs_frag[0]);
    }
}

// Test primary alignment selection (without MM_F_ALL_CHAINS)
TEST_P(MapParamTest, PrimaryAlignmentSelection) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Map with MM_F_ALL_CHAINS to get all possible alignments
    mm_mapopt_t opt_all = opt;
    opt_all.flag |= MM_F_ALL_CHAINS;
    opt_all.best_n = 10; // Allow many secondary alignments
    
    int n_all = 0;
    mm_reg1_t* regs_all = mm_map(mi, tc.query_len, tc.query_seq, &n_all, tbuf, &opt_all, tc.query_name);
    
    // Map without MM_F_ALL_CHAINS for primary selection
    mm_mapopt_t opt_pri = opt;
    opt_pri.flag &= ~MM_F_ALL_CHAINS; // Disable all chains
    opt_pri.best_n = 10;
    
    int n_pri = 0;
    mm_reg1_t* regs_pri = mm_map(mi, tc.query_len, tc.query_seq, &n_pri, tbuf, &opt_pri, tc.query_name);
    
    // Primary selection should produce fewer or equal alignments
    EXPECT_LE(n_pri, n_all) 
        << "Primary selection should not increase alignments. "
        << "Primary: " << n_pri << ", All: " << n_all;
    
    // Should have at least one primary alignment
    EXPECT_GT(n_pri, 0) << "Should have at least one primary alignment";
    
    // Primary alignment should be marked (check SAM flags)
    if (n_pri > 0) {
        // First alignment should be primary (not secondary/supplementary)
        bool has_primary = false;
        for (int i = 0; i < n_pri; i++) {
            if (!(regs_pri[i].sam_pri & 0x100)) { // Not secondary
                has_primary = true;
                EXPECT_EQ(i, 0) << "Primary alignment should be first";
                break;
            }
        }
        EXPECT_TRUE(has_primary) << "Should have at least one primary alignment";
    }
    
    // Verify parent-child relationships are set
    if (n_pri > 1) {
        int n_with_parent = 0;
        for (int i = 0; i < n_pri; i++) {
            if (regs_pri[i].parent != regs_pri[i].id) {
                n_with_parent++;
            }
        }
        // Some alignments should have parent set (not self)
        EXPECT_GT(n_with_parent, 0) << "Secondary alignments should have parent set";
    }
    
    // Cleanup
    freeAlignmentResults(regs_all, n_all);
    freeAlignmentResults(regs_pri, n_pri);
}

// Test pri_ratio parameter for primary alignment selection
TEST_P(MapParamTest, PrimaryRatioParameter) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Strict primary ratio (only keep very close alignments)
    mm_mapopt_t opt_strict = opt;
    opt_strict.flag &= ~MM_F_ALL_CHAINS;
    opt_strict.pri_ratio = 0.95f; // Keep only alignments with score >= 95% of best
    opt_strict.best_n = 10;
    
    int n_strict = 0;
    mm_reg1_t* regs_strict = mm_map(mi, tc.query_len, tc.query_seq, &n_strict, tbuf, &opt_strict, tc.query_name);
    
    // Relaxed primary ratio (keep more secondaries)
    mm_mapopt_t opt_relaxed = opt;
    opt_relaxed.flag &= ~MM_F_ALL_CHAINS;
    opt_relaxed.pri_ratio = 0.5f; // Keep alignments with score >= 50% of best
    opt_relaxed.best_n = 10;
    
    int n_relaxed = 0;
    mm_reg1_t* regs_relaxed = mm_map(mi, tc.query_len, tc.query_seq, &n_relaxed, tbuf, &opt_relaxed, tc.query_name);
    
    // Relaxed ratio should keep more alignments (or same)
    EXPECT_GE(n_relaxed, n_strict)
        << "Relaxed pri_ratio should keep more alignments. "
        << "Relaxed (0.5): " << n_relaxed << ", Strict (0.95): " << n_strict;
    
    // Both should have at least one alignment
    EXPECT_GT(n_strict, 0) << "Should have primary with strict ratio";
    EXPECT_GT(n_relaxed, 0) << "Should have primary with relaxed ratio";
    
    // Cleanup
    freeAlignmentResults(regs_strict, n_strict);
    freeAlignmentResults(regs_relaxed, n_relaxed);
}

// Test verbose output and debug flags (mm_verbose, mm_dbg_flag)
TEST_P(MapParamTest, VerboseAndDebugOutput) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Save current state
    int old_verbose = mm_verbose;
    int old_dbg_flag = mm_dbg_flag;
    
    // Test verbose output and debug flags
    mm_verbose = 3;
    mm_dbg_flag |= MM_DBG_PRINT_SEED;
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt, tc.query_name);
    
    ASSERT_GT(n_regs, 0) << "Mapping with verbose/debug output should succeed";
    
    // Restore state
    mm_verbose = old_verbose;
    mm_dbg_flag = old_dbg_flag;
    
    freeAlignmentResults(regs, n_regs);
}

// Comprehensive error handling tests
TEST_P(MapParamTest, ErrorHandling) {
    const MappingTestData& tc = getTestData();
    
    int n_regs[MM_MAX_SEG + 2] = {0};
    mm_reg1_t* regs[MM_MAX_SEG + 2] = {nullptr};
    const char* query_seq_ptr = tc.query_seq;
    
    // Test NULL mi
    mm_map_frag(nullptr, 1, &tc.query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL mi gracefully";
    
    // Test NULL qlens
    mm_map_frag(mi, 1, nullptr, &query_seq_ptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL qlens gracefully";
    
    // Test NULL seqs
    mm_map_frag(mi, 1, &tc.query_len, nullptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL seqs gracefully";
    
    // Test n_segs = 0
    mm_map_frag(mi, 0, &tc.query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle n_segs=0 gracefully";
    
    // Test n_segs > MM_MAX_SEG
    mm_map_frag(mi, MM_MAX_SEG + 1, &tc.query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle n_segs > MM_MAX_SEG gracefully";
    
    // Test zero-length query
    int zero_len = 0;
    mm_map_frag(mi, 1, &zero_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should handle zero-length query gracefully";
    
    // Test max_qlen restriction
    mm_mapopt_t opt_limited = opt;
    opt_limited.max_qlen = tc.query_len / 2;
    mm_map_frag(mi, 1, &tc.query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt_limited, tc.query_name);
    EXPECT_EQ(n_regs[0], 0) << "Should skip queries exceeding max_qlen";
    
    // Test NULL query name (should work)
    n_regs[0] = 0;
    regs[0] = nullptr;
    mm_map_frag(mi, 1, &tc.query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, nullptr);
    EXPECT_GE(n_regs[0], 0) << "Should handle NULL query name";
    freeAlignmentResults(regs[0], n_regs[0]);
    
    // Verify no allocations during error cases
    for (int i = 1; i < MM_MAX_SEG + 2; i++) {
        EXPECT_EQ(regs[i], nullptr) << "Error cases should not allocate results";
    }
}

// Test multiple alignments with dp_max tracking - triggers mm_update_dp_max in align.c
TEST_P(MapParamTest, MultipleAlignmentsWithDPMax) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Generate multiple alignments to trigger dp_max comparison logic
    mm_mapopt_t opt_multi = opt;
    opt_multi.best_n = 5;  // Allow up to 5 alignments
    opt_multi.flag |= MM_F_ALL_CHAINS;  // Report all chains
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt_multi, tc.query_name);
    
    EXPECT_GE(n_regs, 0) << "Should produce alignments";
    
    if (n_regs > 0) {
        ASSERT_NE(regs, nullptr);
        
        // Verify dp_max is set (if alignment has CIGAR)
        int with_dp_max = 0;
        int max_dp = -1;
        
        for (int i = 0; i < n_regs; i++) {
            if (regs[i].p && regs[i].p->dp_max >= 0) {
                with_dp_max++;
                if (regs[i].p->dp_max > max_dp) {
                    max_dp = regs[i].p->dp_max;
                }
            }
        }
        
        if (with_dp_max > 0) {
            EXPECT_GT(max_dp, 0) << "At least one alignment should have positive dp_max";
        }
        
        // Verify alignments are valid
        for (int i = 0; i < n_regs; i++) {
            EXPECT_GT(regs[i].score, 0) << "Alignment " << i << " should have positive score";
            EXPECT_GE(regs[i].qs, 0);
            EXPECT_GT(regs[i].qe, regs[i].qs);
        }
    }
    
    freeAlignmentResults(regs, n_regs);
}

// Test alignment with large bandwidth - may trigger different alignment branches
TEST_P(MapParamTest, AlignWithLargeBandwidth) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Test with very large bandwidth
    mm_mapopt_t opt_large_bw = opt;
    opt_large_bw.bw = 100000;  // Very large bandwidth
    opt_large_bw.bw_long = 200000;
    
    int n_regs = 0;
    mm_reg1_t* regs = mm_map(mi, tc.query_len, tc.query_seq, &n_regs, tbuf, &opt_large_bw, tc.query_name);
    
    ASSERT_GT(n_regs, 0) << "Large bandwidth should still produce alignments";
    EXPECT_GT(regs[0].score, 0);
    
    // Large bandwidth shouldn't prevent alignment
    EXPECT_GE(regs[0].qs, 0);
    EXPECT_GT(regs[0].qe, regs[0].qs);
    
    freeAlignmentResults(regs, n_regs);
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
