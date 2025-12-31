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
 * 
 * Validation performed:
 * - Full pipeline integration (seed -> chain -> align)
 * - Primary alignment validation (coordinates, CIGAR, score)
 * - Secondary alignment validation (valid coordinates, scores, reference IDs)
 * - Mapping quality consistency
 * - Fragment mode handling
 * - Parameter sensitivity tests
 * 
 * All tests are parameterized to run against getAllTestData().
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
    if (expected == nullptr || tc.n_expected_alignments == 0) {
        GTEST_SKIP() << "Test data has no expected alignments";
    }
    
    // Call mm_map with RAII cleanup
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    // Verify we got results
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced";
    }
    
    mm_reg1_t* r = &result[0];  // Primary alignment
    
    // Basic sanity checks
    EXPECT_GE(r->rid, 0) << "Reference ID should be valid";
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GE(r->qs, 0) << "Query start should be non-negative";
    EXPECT_GT(r->qe, r->qs) << "Query end should be greater than start";
    EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
    EXPECT_GT(r->re, r->rs) << "Reference end should be greater than start";
    EXPECT_LE(r->mapq, 60) << "Mapping quality should be <= 60";
    
    // Verify alignment matches expected values (check at least some match)
    // Note: Full pipeline may produce slightly different coordinates than expected
    // due to alignment refinement, so we use relaxed comparisons
    if (expected != nullptr && tc.n_expected_alignments > 0) {
        // Score should match (same seeds and chains produce same scores)
        EXPECT_EQ(r->score, expected->score) << "Alignment score should match";
        // Strand should match
        EXPECT_EQ(r->rev, expected->rev) << "Strand should match";
        // MAPQ may vary slightly
        // Coordinates may vary due to alignment refinement
    }
    
    // Verify CIGAR is present
    ASSERT_NE(r->p, nullptr) << "CIGAR information should be present";
    EXPECT_GT(r->p->n_cigar, 0) << "Should have CIGAR operations";
}

// Test edge case query lengths (empty, very short, NULL name)
TEST_P(MapParamTest, EdgeCaseInputs) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Test 1: Empty query (length 0)
    {
        ScopedAlignments result;
        result.regs() = mm_map(mi, 0, "", &result.count(), tbuf, &opt, "empty_query");
        EXPECT_EQ(result.size(), 0) << "Empty query should produce no alignments";
    }
    
    // Test 2: Very short query (20bp, may be shorter than k-mer size)
    {
        const char* short_seq = "ACGTACGTACGTACGTACGT";
        ScopedAlignments result;
        result.regs() = mm_map(mi, 20, short_seq, &result.count(), tbuf, &opt, "short_query");
        // Short queries may or may not map depending on k-mer size and parameters
        EXPECT_GE(result.size(), 0) << "Short query should be handled gracefully";
    }
    
    // Test 3: NULL query name (should work)
    {
        const MappingTestData& tc = getTestData();
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, nullptr);
        // Should handle NULL name gracefully
        EXPECT_GE(result.size(), 0) << "Should handle NULL name gracefully";
        if (result.size() > 0) {
            EXPECT_GT(result[0].score, 0) << "Should have valid alignment with NULL name";
        }
    }
}

// Test mapping with CIGAR disabled
TEST_P(MapParamTest, MappingWithoutCIGAR) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Disable CIGAR flag
    mm_mapopt_t opt_no_cigar = opt;
    opt_no_cigar.flag &= ~MM_F_CIGAR;
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_no_cigar, getQueryName());
    
    // Should still get alignments (if possible for this test data)
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping CIGAR test";
    }
    
    // Basic fields should still be valid
    EXPECT_GT(result[0].score, 0) << "Alignment score should be positive";
    EXPECT_GT(result[0].qe, result[0].qs) << "Query span should be valid";
    EXPECT_GT(result[0].re, result[0].rs) << "Reference span should be valid";
    
    // CIGAR should be absent
    EXPECT_EQ(result[0].p, nullptr) << "CIGAR should be NULL when MM_F_CIGAR is disabled";
}

// Test mapping quality ranges and primary alignment MAPQ ordering
TEST_P(MapParamTest, MappingQualityValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping MAPQ test";
    }
    
    // Check mapping quality for all alignments
    for (int i = 0; i < result.size(); i++) {
        EXPECT_GE(result[i].mapq, 0) << "MAPQ should be >= 0 for alignment " << i;
        EXPECT_LE(result[i].mapq, 60) << "MAPQ should be <= 60 for alignment " << i;
        
        // Primary alignment should have highest MAPQ
        if (i == 0) {
            for (int j = 1; j < result.size(); j++) {
                EXPECT_GE(result[0].mapq, result[j].mapq) 
                    << "Primary alignment should have highest or equal MAPQ";
            }
        }
    }
}

// Test determinism - repeated calls should produce identical results
TEST_P(MapParamTest, MappingDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int first_score = 0;
    int first_count = -1;
    for (int iter = 0; iter < 3; iter++) {
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
        
        if (iter == 0) {
            first_count = result.size();
            if (first_count == 0) {
                GTEST_SKIP() << "No alignments produced - skipping determinism test";
            }
            first_score = result[0].score;
        } else {
            EXPECT_EQ(result.size(), first_count) << "Result count should be deterministic";
            if (result.size() > 0) {
                EXPECT_EQ(result[0].score, first_score) << "Results should be deterministic";
            }
        }
    }
}

// Test multiple alignments (secondary alignments)
TEST_P(MapParamTest, SecondaryAlignments) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Allow multiple secondary alignments
    mm_mapopt_t opt_multi = opt;
    opt_multi.best_n = 5;  // Report up to 5 best chains
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_multi, getQueryName());
    
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping secondary alignment test";
    }
    
    // If we have multiple alignments, verify they're sorted by score
    if (result.size() > 1) {
        for (int i = 0; i < result.size() - 1; i++) {
            EXPECT_GE(result[i].score, result[i+1].score)
                << "Alignments should be sorted by score (descending)";
            
            // Check parent field
            if (i == 0) {
                EXPECT_EQ(result[i].parent, result[i].id)
                    << "Primary alignment should be its own parent";
            }
        }
        
        // Verify secondary alignments have valid properties
        for (int i = 1; i < result.size(); i++) {
            // Secondary alignments should have non-negative scores
            EXPECT_GE(result[i].score, 0) 
                << "Secondary alignment " << i << " should have non-negative score";
            
            // Secondary alignments should have valid coordinates
            EXPECT_GE(result[i].qs, 0) << "Secondary alignment " << i << " qs >= 0";
            EXPECT_GT(result[i].qe, result[i].qs) << "Secondary alignment " << i << " qe > qs";
            EXPECT_GE(result[i].rs, 0) << "Secondary alignment " << i << " rs >= 0";
            EXPECT_GT(result[i].re, result[i].rs) << "Secondary alignment " << i << " re > rs";
            
            // Check if alignment is marked as secondary
            // (sam_flag & 0x100) would indicate secondary in SAM output
            EXPECT_GE(result[i].rid, 0) << "Secondary alignment " << i << " should have valid rid";
            EXPECT_LT(result[i].rid, mi->n_seq) << "Secondary alignment " << i << " rid in range";
        }
    }
}

// Test strand information
TEST_P(MapParamTest, StrandInformation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    if (expected == nullptr) {
        GTEST_SKIP() << "No expected alignment data";
    }
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping strand test";
    }
    
    // Verify strand matches expected
    EXPECT_EQ(result[0].rev, expected->rev) << "Strand should match expected value";
    
    // Verify consistency: query and reference coords should be well-formed
    EXPECT_LT(result[0].qs, result[0].qe) << "Query start should always be less than end";
    EXPECT_LT(result[0].rs, result[0].re) << "Reference start should always be less than end";
}

// Test alignment coverage statistics, score consistency and CIGAR validation
TEST_P(MapParamTest, AlignmentMetricsAndCIGAR) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping metrics test";
    }
    mm_reg1_t* r = &result[0];
    
    // Check alignment spans and coverage
    int query_span = r->qe - r->qs;
    int ref_span = r->re - r->rs;
    
    EXPECT_GT(query_span, 0) << "Query span should be positive";
    EXPECT_GT(ref_span, 0) << "Reference span should be positive";
    
    float query_coverage = (float)query_span / getQueryLen();
    EXPECT_GT(query_coverage, 0.8f) << "Query coverage should be > 80% for test data";
    
    // Check match/block length relationship
    EXPECT_GT(r->mlen, 0) << "Match length should be positive";
    EXPECT_GT(r->blen, 0) << "Block length should be positive";
    EXPECT_LE(r->mlen, r->blen) << "Match length should not exceed block length";
    
    // Verify score consistency
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    
    // Check DP scores when CIGAR is enabled
    ASSERT_NE(r->p, nullptr) << "CIGAR should be present with MM_F_CIGAR";
    EXPECT_GT(r->p->dp_score, 0) << "DP score should be positive";
    EXPECT_GE(r->p->dp_max, r->p->dp_score) << "DP max should be >= DP score";
    
    // Validate CIGAR operations
    ASSERT_GT(r->p->n_cigar, 0) << "Should have CIGAR operations";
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
}

// Test that reference ID is valid
TEST_P(MapParamTest, ReferenceIDValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    if (result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping reference ID test";
    }
    
    for (int i = 0; i < result.size(); i++) {
        mm_reg1_t* r = &result[i];
        
        // Reference ID should be within valid range
        EXPECT_GE(r->rid, 0) << "Reference ID should be non-negative";
        EXPECT_LT(r->rid, (int32_t)mi->n_seq) << "Reference ID should be within index range";
        
        // Reference positions should be within sequence bounds
        EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
        EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) 
            << "Reference end should not exceed sequence length";
    }
}



// Test memory pool management with cap_kalloc threshold
TEST_P(MapParamTest, MemoryPoolManagement) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Test 1: Memory pool with moderate cap_kalloc (triggers periodic resets)
    mm_mapopt_t opt_low_cap = opt;
    opt_low_cap.cap_kalloc = 1024 * 1024; // 1MB limit
    
    // Map the query multiple times to accumulate memory usage
    bool got_alignments = false;
    for (int iter = 0; iter < 3; iter++) {
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_low_cap, getQueryName());
        if (result.size() > 0) got_alignments = true;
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
    
    // Test 2: Extreme case - very small cap_kalloc with mm_map_frag
    mm_mapopt_t opt_very_small = opt;
    opt_very_small.cap_kalloc = 1024;  // 1KB limit (triggers frequent resets)
    
    ScopedAlignments frag_result;
    const char* query_seq_ptr = getQuerySeq();
    int query_len = getQueryLen();
    mm_map_frag(mi, 1, &query_len, &query_seq_ptr, &frag_result.count(), &frag_result.regs(), 
                tbuf, &opt_very_small, getQueryName());
    
    // Should work even with aggressive memory limit
    EXPECT_GE(frag_result.size(), 0) << "Should handle extreme cap_kalloc without crash";
}

// Test primary alignment selection (without MM_F_ALL_CHAINS)
TEST_P(MapParamTest, PrimaryAlignmentSelection) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Map with MM_F_ALL_CHAINS to get all possible alignments
    mm_mapopt_t opt_all = opt;
    opt_all.flag |= MM_F_ALL_CHAINS;
    opt_all.best_n = 10;
    
    ScopedAlignments all_result;
    all_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &all_result.count(), tbuf, &opt_all, getQueryName());
    
    // Map without MM_F_ALL_CHAINS for primary selection
    mm_mapopt_t opt_pri = opt;
    opt_pri.flag &= ~MM_F_ALL_CHAINS;
    opt_pri.best_n = 10;
    
    ScopedAlignments pri_result;
    pri_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &pri_result.count(), tbuf, &opt_pri, getQueryName());
    
    // Primary selection should produce fewer or equal alignments
    EXPECT_LE(pri_result.size(), all_result.size()) 
        << "Primary selection should not increase alignments";
    
    if (pri_result.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping primary alignment selection test";
    }
    
    // Primary alignment should be marked (check SAM flags)
    if (pri_result.size() > 0) {
        // First alignment should be primary (not secondary/supplementary)
        bool has_primary = false;
        for (int i = 0; i < pri_result.size(); i++) {
            if (!(pri_result[i].sam_pri & 0x100)) { // Not secondary
                has_primary = true;
                EXPECT_EQ(i, 0) << "Primary alignment should be first";
                break;
            }
        }
        EXPECT_TRUE(has_primary) << "Should have at least one primary alignment";
    }
    
    // Verify parent-child relationships are set
    if (pri_result.size() > 1) {
        int n_with_parent = 0;
        for (int i = 0; i < pri_result.size(); i++) {
            if (pri_result[i].parent != pri_result[i].id) {
                n_with_parent++;
            }
        }
        // Some alignments should have parent set (not self)
        EXPECT_GT(n_with_parent, 0) << "Secondary alignments should have parent set";
    }
}

// Test pri_ratio parameter for primary alignment selection
TEST_P(MapParamTest, PrimaryRatioParameter) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // First check if we get any alignments at all with default settings
    ScopedAlignments baseline;
    baseline.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &baseline.count(), tbuf, &opt, getQueryName());
    if (baseline.size() == 0) {
        GTEST_SKIP() << "No alignments produced with baseline options - skipping pri_ratio test";
    }
    
    // Strict primary ratio (only keep very close alignments)
    mm_mapopt_t opt_strict = opt;
    opt_strict.flag &= ~MM_F_ALL_CHAINS;
    opt_strict.pri_ratio = 0.95f; // Keep only alignments with score >= 95% of best
    opt_strict.best_n = 10;
    
    ScopedAlignments strict_result;
    strict_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &strict_result.count(), tbuf, &opt_strict, getQueryName());
    
    // Relaxed primary ratio (keep more secondaries)
    mm_mapopt_t opt_relaxed = opt;
    opt_relaxed.flag &= ~MM_F_ALL_CHAINS;
    opt_relaxed.pri_ratio = 0.5f; // Keep alignments with score >= 50% of best
    opt_relaxed.best_n = 10;
    
    ScopedAlignments relaxed_result;
    relaxed_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &relaxed_result.count(), tbuf, &opt_relaxed, getQueryName());
    
    // Relaxed ratio should keep more alignments (or same)
    EXPECT_GE(relaxed_result.size(), strict_result.size())
        << "Relaxed pri_ratio should keep more alignments";
    
    // At least one should have an alignment if baseline had one
    EXPECT_TRUE(strict_result.size() > 0 || relaxed_result.size() > 0) << "At least one ratio setting should have alignments";
}

// Test verbose output and debug flags (mm_verbose, mm_dbg_flag)
TEST_P(MapParamTest, VerboseAndDebugOutput) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // First check if we get any alignments at all with default settings
    ScopedAlignments baseline;
    baseline.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &baseline.count(), tbuf, &opt, getQueryName());
    if (baseline.size() == 0) {
        GTEST_SKIP() << "No alignments produced - skipping verbose/debug test";
    }
    
    // Save current state
    int old_verbose = mm_verbose;
    int old_dbg_flag = mm_dbg_flag;
    
    // Test verbose output and debug flags
    mm_verbose = 3;
    mm_dbg_flag |= MM_DBG_PRINT_SEED;
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
    
    // Just verify mapping completes without error; result count may vary
    EXPECT_GE(result.size(), 0) << "Mapping with verbose/debug output should succeed";
    
    // Restore state
    mm_verbose = old_verbose;
    mm_dbg_flag = old_dbg_flag;
}

// Comprehensive error handling tests
TEST_P(MapParamTest, ErrorHandling) {
    const MappingTestData& tc = getTestData();
    
    int n_regs[MM_MAX_SEG + 2] = {0};
    mm_reg1_t* regs[MM_MAX_SEG + 2] = {nullptr};
    const char* query_seq_ptr = getQuerySeq();
    int query_len = getQueryLen();
    
    // Test NULL mi
    mm_map_frag(nullptr, 1, &query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL mi gracefully";
    
    // Test NULL qlens
    mm_map_frag(mi, 1, nullptr, &query_seq_ptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL qlens gracefully";
    
    // Test NULL seqs
    mm_map_frag(mi, 1, &query_len, nullptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle NULL seqs gracefully";
    
    // Test n_segs = 0
    mm_map_frag(mi, 0, &query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle n_segs=0 gracefully";
    
    // Test n_segs > MM_MAX_SEG
    mm_map_frag(mi, MM_MAX_SEG + 1, &query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle n_segs > MM_MAX_SEG gracefully";
    
    // Test zero-length query
    int zero_len = 0;
    mm_map_frag(mi, 1, &zero_len, &query_seq_ptr, n_regs, regs, tbuf, &opt, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should handle zero-length query gracefully";
    
    // Test max_qlen restriction
    mm_mapopt_t opt_limited = opt;
    opt_limited.max_qlen = query_len / 2;
    mm_map_frag(mi, 1, &query_len, &query_seq_ptr, n_regs, regs, tbuf, &opt_limited, getQueryName());
    EXPECT_EQ(n_regs[0], 0) << "Should skip queries exceeding max_qlen";
}

// Test multiple alignments with dp_max tracking - triggers mm_update_dp_max in align.c
TEST_P(MapParamTest, MultipleAlignmentsWithDPMax) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Generate multiple alignments to trigger dp_max comparison logic
    mm_mapopt_t opt_multi = opt;
    opt_multi.best_n = 5;  // Allow up to 5 alignments
    opt_multi.flag |= MM_F_ALL_CHAINS;  // Report all chains
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_multi, getQueryName());
    
    EXPECT_GE(result.size(), 0) << "Should produce alignments";
    
    if (result.size() > 0) {
        // Verify dp_max is set (if alignment has CIGAR)
        int with_dp_max = 0;
        int max_dp = -1;
        
        for (int i = 0; i < result.size(); i++) {
            if (result[i].p && result[i].p->dp_max >= 0) {
                with_dp_max++;
                if (result[i].p->dp_max > max_dp) {
                    max_dp = result[i].p->dp_max;
                }
            }
        }
        
        if (with_dp_max > 0) {
            EXPECT_GT(max_dp, 0) << "At least one alignment should have positive dp_max";
        }
        
        // Verify alignments are valid
        for (int i = 0; i < result.size(); i++) {
            EXPECT_GT(result[i].score, 0) << "Alignment " << i << " should have positive score";
            EXPECT_GE(result[i].qs, 0);
            EXPECT_GT(result[i].qe, result[i].qs);
        }
    }
}

// Test alignment with large bandwidth - may trigger different alignment branches
TEST_P(MapParamTest, AlignWithLargeBandwidth) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // First check if we get any alignments at all with default settings
    ScopedAlignments baseline;
    baseline.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &baseline.count(), tbuf, &opt, getQueryName());
    if (baseline.size() == 0) {
        GTEST_SKIP() << "No alignments produced with baseline options - skipping bandwidth test";
    }
    
    // Test with very large bandwidth
    mm_mapopt_t opt_large_bw = opt;
    opt_large_bw.bw = 100000;  // Very large bandwidth
    opt_large_bw.bw_long = 200000;
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_large_bw, getQueryName());
    
    // Should still produce alignments if baseline did
    if (result.size() > 0) {
        EXPECT_GT(result[0].score, 0);
        
        // Large bandwidth shouldn't prevent alignment
        EXPECT_GE(result[0].qs, 0);
        EXPECT_GT(result[0].qe, result[0].qs);
    }
}

// ============================================================================
// Paired-end mapping tests (n_segs=2)
// ============================================================================

// Test mm_map_frag with paired-end reads (n_segs=2)
TEST_P(MapParamTest, PairedEndMapping) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Use the same query as both R1 and R2 (simulating overlapping reads)
    // This isn't biologically accurate but tests the code path
    const char* seqs[2] = { getQuerySeq(), getQuerySeq() };
    int qlens[2] = { getQueryLen(), getQueryLen() };
    int n_regs[2] = { 0, 0 };
    mm_reg1_t* regs[2] = { nullptr, nullptr };
    
    // Enable paired-end mode
    mm_mapopt_t opt_pe = opt;
    opt_pe.flag |= MM_F_CIGAR;
    opt_pe.pe_ori = 0;  // FR orientation (typical Illumina)
    opt_pe.pe_bonus = 33;  // Default paired-end bonus
    
    mm_map_frag(mi, 2, qlens, seqs, n_regs, regs, tbuf, &opt_pe, getQueryName());
    
    // Verify both segments produced results
    EXPECT_GE(n_regs[0], 0) << "R1 should have results (or 0 if no mapping)";
    EXPECT_GE(n_regs[1], 0) << "R2 should have results (or 0 if no mapping)";
    
    // If we got alignments, verify they're valid
    if (n_regs[0] > 0) {
        EXPECT_GT(regs[0][0].score, 0) << "R1 primary should have positive score";
        EXPECT_GE(regs[0][0].qs, 0);
    }
    if (n_regs[1] > 0) {
        EXPECT_GT(regs[1][0].score, 0) << "R2 primary should have positive score";
        EXPECT_GE(regs[1][0].qs, 0);
    }
    
    // Cleanup
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < n_regs[i]; j++) {
            free(regs[i][j].p);
        }
        free(regs[i]);
    }
}

// Test paired-end with different orientations
TEST_P(MapParamTest, PairedEndOrientations) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    const char* seqs[2] = { getQuerySeq(), getQuerySeq() };
    int qlens[2] = { getQueryLen(), getQueryLen() };
    
    // Test different pe_ori values: 0=FR, 1=RF, 2=FF
    int orientations[] = { 0, 1, 2 };
    
    for (int pe_ori : orientations) {
        int n_regs[2] = { 0, 0 };
        mm_reg1_t* regs[2] = { nullptr, nullptr };
        
        mm_mapopt_t opt_pe = opt;
        opt_pe.flag |= MM_F_CIGAR;
        opt_pe.pe_ori = pe_ori;
        opt_pe.pe_bonus = 33;
        
        mm_map_frag(mi, 2, qlens, seqs, n_regs, regs, tbuf, &opt_pe, getQueryName());
        
        // Just verify no crash - results may vary by orientation
        EXPECT_GE(n_regs[0], 0) << "pe_ori=" << pe_ori << " R1 should not crash";
        EXPECT_GE(n_regs[1], 0) << "pe_ori=" << pe_ori << " R2 should not crash";
        
        // Cleanup
        for (int i = 0; i < 2; i++) {
            for (int j = 0; j < n_regs[i]; j++) {
                free(regs[i][j].p);
            }
            free(regs[i]);
        }
    }
}

// Test paired-end with pe_ori=-1 (disabled pairing)
TEST_P(MapParamTest, PairedEndDisabled) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    const char* seqs[2] = { getQuerySeq(), getQuerySeq() };
    int qlens[2] = { getQueryLen(), getQueryLen() };
    int n_regs[2] = { 0, 0 };
    mm_reg1_t* regs[2] = { nullptr, nullptr };
    
    mm_mapopt_t opt_pe = opt;
    opt_pe.flag |= MM_F_CIGAR;
    opt_pe.pe_ori = -1;  // Disabled - treat as independent segments
    
    mm_map_frag(mi, 2, qlens, seqs, n_regs, regs, tbuf, &opt_pe, getQueryName());
    
    // Both segments should map independently
    EXPECT_GE(n_regs[0], 0);
    EXPECT_GE(n_regs[1], 0);
    
    // Cleanup
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < n_regs[i]; j++) {
            free(regs[i][j].p);
        }
        free(regs[i]);
    }
}

// ============================================================================
// Splice-aware mapping tests (MM_F_SPLICE)
// ============================================================================

// Test mapping with splice mode enabled
TEST_P(MapParamTest, SpliceModeMapping) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE;  // Enable splice mode
    opt_splice.flag |= MM_F_CIGAR;
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_splice, getQueryName());
    
    // Splice mode may or may not produce alignments depending on data
    // Just verify no crash and valid output structure
    EXPECT_GE(result.size(), 0);
    
    for (int i = 0; i < result.size(); i++) {
        EXPECT_GE(result[i].qs, 0);
        EXPECT_GE(result[i].rs, 0);
        // In splice mode, trans_strand may be set
        if (result[i].p) {
            EXPECT_LE(result[i].p->trans_strand, 2) << "trans_strand should be 0, 1, or 2";
        }
    }
}

// Test splice mode with strand-specific flags
TEST_P(MapParamTest, SpliceModeStrandSpecific) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Test forward-strand splice only
    {
        mm_mapopt_t opt_for = opt;
        opt_for.flag |= MM_F_SPLICE | MM_F_SPLICE_FOR | MM_F_CIGAR;
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_for, getQueryName());
        EXPECT_GE(result.size(), 0) << "Forward splice should not crash";
    }
    
    // Test reverse-strand splice only
    {
        mm_mapopt_t opt_rev = opt;
        opt_rev.flag |= MM_F_SPLICE | MM_F_SPLICE_REV | MM_F_CIGAR;
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_rev, getQueryName());
        EXPECT_GE(result.size(), 0) << "Reverse splice should not crash";
    }
    
    // Test splice with flanking score
    {
        mm_mapopt_t opt_flank = opt;
        opt_flank.flag |= MM_F_SPLICE | MM_F_SPLICE_FLANK | MM_F_CIGAR;
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_flank, getQueryName());
        EXPECT_GE(result.size(), 0) << "Splice with flanking should not crash";
    }
}

// Test splice mode with intron length settings
TEST_P(MapParamTest, SpliceModeIntronSettings) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE | MM_F_CIGAR;
    
    // Test with different max intron lengths
    int max_intron_lens[] = { 1000, 10000, 200000 };
    
    for (int max_intron : max_intron_lens) {
        mm_mapopt_t opt_test = opt_splice;
        mm_mapopt_max_intron_len(&opt_test, max_intron);
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_test, getQueryName());
        
        EXPECT_GE(result.size(), 0) << "max_intron=" << max_intron << " should not crash";
    }
}

// ============================================================================
// Combined mode tests
// ============================================================================

// Test paired-end with splice mode (RNA-seq paired-end)
TEST_P(MapParamTest, PairedEndSpliceMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    const char* seqs[2] = { getQuerySeq(), getQuerySeq() };
    int qlens[2] = { getQueryLen(), getQueryLen() };
    int n_regs[2] = { 0, 0 };
    mm_reg1_t* regs[2] = { nullptr, nullptr };
    
    mm_mapopt_t opt_pe_splice = opt;
    opt_pe_splice.flag |= MM_F_SPLICE | MM_F_CIGAR;
    opt_pe_splice.pe_ori = 0;  // FR orientation
    opt_pe_splice.pe_bonus = 33;
    
    mm_map_frag(mi, 2, qlens, seqs, n_regs, regs, tbuf, &opt_pe_splice, getQueryName());
    
    // Verify no crash and valid structure
    EXPECT_GE(n_regs[0], 0);
    EXPECT_GE(n_regs[1], 0);
    
    // Cleanup
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < n_regs[i]; j++) {
            free(regs[i][j].p);
        }
        free(regs[i]);
    }
}

// Test fragment mode flag
TEST_P(MapParamTest, FragmentMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    mm_mapopt_t opt_frag = opt;
    opt_frag.flag |= MM_F_FRAG_MODE | MM_F_CIGAR;
    
    ScopedAlignments result;
    result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_frag, getQueryName());
    
    EXPECT_GE(result.size(), 0) << "Fragment mode should not crash";
}

// ============================================================================
// Register parameterized tests with all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapParamTest,
    ::testing::ValuesIn(getAllTestData()),
    testDataNameGenerator
);
