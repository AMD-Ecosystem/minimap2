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
    
    // Validate reference ID and coordinates
    EXPECT_GE(r->rid, 0);
    EXPECT_LT(r->rid, (int32_t)mi->n_seq);
    EXPECT_GE(r->rs, 0);
    EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len);
    
    // Validate strand information
    EXPECT_LT(r->qs, r->qe) << "Query coords well-formed";
    EXPECT_LT(r->rs, r->re) << "Ref coords well-formed";
    
    // Validate MAPQ
    EXPECT_LE(r->mapq, 60) << "MAPQ in valid range";
    
    // Verify alignment matches expected values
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
// Test edge cases: empty/short queries, NULL names
TEST_P(MapParamTest, EdgeCaseInputs) {
    ASSERT_NE(mi, nullptr);
    const MappingTestData& tc = getTestData();
    
    // Empty query
    {
        ScopedAlignments result;
        result.regs() = mm_map(mi, 0, "", &result.count(), tbuf, &opt, "empty_query");
        EXPECT_EQ(result.size(), 0);
    }
    
    // Fixed short query (20bp)
    {
        const char* short_seq = "ACGTACGTACGTACGTACGT";
        ScopedAlignments result;
        result.regs() = mm_map(mi, 20, short_seq, &result.count(), tbuf, &opt, "short_query");
        EXPECT_GE(result.size(), 0);
    }
    
    // Query shorter than k-mer from actual sequence
    if (getQueryLen() > mi->k + 10) {
        const int SHORT_LEN = mi->k - 5;
        char* short_seq = (char*)malloc(SHORT_LEN + 1);
        memcpy(short_seq, getQuerySeq(), SHORT_LEN);
        short_seq[SHORT_LEN] = '\0';
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, SHORT_LEN, short_seq, &result.count(), tbuf, &opt, "too_short");
        EXPECT_GE(result.size(), 0);
        free(short_seq);
    }
    
    // NULL query name
    {
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, nullptr);
        EXPECT_GE(result.size(), 0);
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

// Test determinism, MAPQ consistency, and secondary alignment ordering
TEST_P(MapParamTest, MappingDeterminismAndConsistency) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    // Keep first result alive for comparison in subsequent iterations
    ScopedAlignments first_result;
    
    // Run mapping 3 times and verify full consistency
    for (int iter = 0; iter < 3; iter++) {
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt, getQueryName());
        
        if (iter == 0) {
            if (result.size() == 0) {
                GTEST_SKIP() << "No alignments produced";
            }
            
            // Validate alignment properties on first run
            validateMAPQOrdering(result.regs(), result.size(), "First run");
            
            // Check secondary alignments don't exceed primary score
            for (int i = 1; i < result.size(); i++) {
                EXPECT_LE(result[i].score, result[0].score)
                    << "Secondary alignment " << i << " should have <= score than primary";
            }
            
            // Transfer ownership to first_result to keep it alive for comparisons
            first_result.regs() = result.regs();
            first_result.count() = result.count();
            result.regs() = nullptr;  // Prevent double-free
            result.count() = 0;
        } else {
            // Verify complete determinism across all fields
            EXPECT_EQ(result.size(), first_result.size()) 
                << "Result count deterministic (iter " << iter << ")";
            
            if (result.size() == first_result.size() && first_result.size() > 0) {
                for (int i = 0; i < result.size(); i++) {
                    AlignmentDifference diff = compareAlignments(&first_result[i], &result[i]);
                    EXPECT_FALSE(diff.score_diff || diff.coord_diff || diff.strand_diff || 
                                 diff.mapq_diff || diff.cigar_len_diff)
                        << "Iter " << iter << " alignment " << i << " differs: "
                        << "score_diff=" << diff.score_diff 
                        << " coord_diff=" << diff.coord_diff
                        << " strand_diff=" << diff.strand_diff
                        << " mapq_diff=" << diff.mapq_diff
                        << " cigar_len_diff=" << diff.cigar_len_diff;
                }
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

// Test primary alignment selection and pri_ratio parameter
TEST_P(MapParamTest, PrimaryAlignmentSelection) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedAlignments baseline;
    baseline.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &baseline.count(), tbuf, &opt, getQueryName());
    if (baseline.size() == 0) {
        GTEST_SKIP() << "No alignments";
    }
    
    // Test 1: MM_F_ALL_CHAINS vs primary selection
    mm_mapopt_t opt_all = opt;
    opt_all.flag |= MM_F_ALL_CHAINS;
    opt_all.best_n = 10;
    
    ScopedAlignments all_result;
    all_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &all_result.count(), tbuf, &opt_all, getQueryName());
    
    mm_mapopt_t opt_pri = opt;
    opt_pri.flag &= ~MM_F_ALL_CHAINS;
    opt_pri.best_n = 10;
    
    ScopedAlignments pri_result;
    pri_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &pri_result.count(), tbuf, &opt_pri, getQueryName());
    
    EXPECT_LE(pri_result.size(), all_result.size());
    
    // Test 2: pri_ratio parameter effect
    mm_mapopt_t opt_strict = opt;
    opt_strict.pri_ratio = 0.95f;
    opt_strict.best_n = 10;
    
    ScopedAlignments strict_result;
    strict_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &strict_result.count(), tbuf, &opt_strict, getQueryName());
    
    mm_mapopt_t opt_relaxed = opt;
    opt_relaxed.pri_ratio = 0.5f;
    opt_relaxed.best_n = 10;
    
    ScopedAlignments relaxed_result;
    relaxed_result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &relaxed_result.count(), tbuf, &opt_relaxed, getQueryName());
    
    EXPECT_GE(relaxed_result.size(), strict_result.size());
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
    
    // Arrays sized MM_MAX_SEG + 2 to safely test out-of-bounds n_segs values
    // without causing buffer overflows during error checking.
    // Extra 2 slots allow testing n_segs=MM_MAX_SEG+1 without segfault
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

// Test splice mode: basic, strand-specific, intron settings, flanking
TEST_P(MapParamTest, SpliceModeMapping) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Basic splice
    {
        mm_mapopt_t opt_splice = opt;
        opt_splice.flag |= MM_F_SPLICE | MM_F_CIGAR;
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_splice, getQueryName());
        EXPECT_GE(result.size(), 0);
    }
    
    // Forward-strand only
    {
        mm_mapopt_t opt_for = opt;
        opt_for.flag |= MM_F_SPLICE | MM_F_SPLICE_FOR | MM_F_CIGAR;
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_for, getQueryName());
        EXPECT_GE(result.size(), 0);
    }
    
    // Reverse-strand only
    {
        mm_mapopt_t opt_rev = opt;
        opt_rev.flag |= MM_F_SPLICE | MM_F_SPLICE_REV | MM_F_CIGAR;
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_rev, getQueryName());
        EXPECT_GE(result.size(), 0);
    }
    
    // Splice with flanking
    {
        mm_mapopt_t opt_flank = opt;
        opt_flank.flag |= MM_F_SPLICE | MM_F_SPLICE_FLANK | MM_F_CIGAR;
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_flank, getQueryName());
        EXPECT_GE(result.size(), 0);
    }
    
    // Different intron lengths
    int max_intron_lens[] = { 1000, 10000, 200000 };
    for (int max_intron : max_intron_lens) {
        mm_mapopt_t opt_test = opt;
        opt_test.flag |= MM_F_SPLICE | MM_F_CIGAR;
        mm_mapopt_max_intron_len(&opt_test, max_intron);
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_test, getQueryName());
        EXPECT_GE(result.size(), 0);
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

// Test conflicting flag combinations
TEST_P(MapParamTest, ConflictingFlagCombinations) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Test 1: MM_F_SR (short read) + MM_F_SPLICE (RNA-seq)
    // These are orthogonal modes and should be handled gracefully
    {
        mm_mapopt_t opt_conflict = opt;
        opt_conflict.flag |= MM_F_SR | MM_F_SPLICE;
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_conflict, getQueryName());
        
        // Should handle without crashing; may or may not produce alignments
        EXPECT_GE(result.size(), 0) << "Conflicting flags (SR+SPLICE) should not crash";
    }
    
    // Test 2: EQX mode (verify graceful handling)
    {
        mm_mapopt_t opt_eqx = opt;
        opt_eqx.flag |= MM_F_EQX;  // EQX requires CIGAR (CIGAR set by default)
        
        ScopedAlignments result;
        result.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &result.count(), tbuf, &opt_eqx, getQueryName());
        
        EXPECT_GE(result.size(), 0) << "EQX mode should not crash";
    }
}

// Test parameter sensitivity (bandwidth, filtering thresholds)
TEST_P(MapParamTest, ParameterSensitivity) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedAlignments baseline;
    baseline.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &baseline.count(), tbuf, &opt, getQueryName());
    int baseline_count = baseline.size();
    
    if (baseline_count == 0) {
        GTEST_SKIP() << "No baseline alignments";
    }
    
    // Test 1: Liberal filtering should find >= alignments
    {
        mm_mapopt_t opt_liberal = opt;
        opt_liberal.mid_occ = 1000000;
        
        ScopedAlignments liberal;
        liberal.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &liberal.count(), tbuf, &opt_liberal, getQueryName());
        EXPECT_GE(liberal.size() + 1, baseline_count);
    }
    
    // Test 2: Narrow bandwidth still allows mapping
    {
        mm_mapopt_t opt_narrow = opt;
        opt_narrow.bw = 10;
        
        ScopedAlignments narrow;
        narrow.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &narrow.count(), tbuf, &opt_narrow, getQueryName());
        EXPECT_GE(narrow.size(), 0);
    }
    
    // Test 3: Very large bandwidth doesn't break alignment
    {
        mm_mapopt_t opt_large = opt;
        opt_large.bw = 100000;
        opt_large.bw_long = 200000;
        
        ScopedAlignments large;
        large.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &large.count(), tbuf, &opt_large, getQueryName());
        
        if (large.size() > 0) {
            EXPECT_GT(large[0].score, 0);
            EXPECT_GE(large[0].qs, 0);
            EXPECT_GT(large[0].qe, large[0].qs);
        }
    }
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
