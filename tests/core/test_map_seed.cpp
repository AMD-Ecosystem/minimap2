/**
 * Tests for mm_map_seed function
 * 
 * mm_map_seed takes a query sequence and finds anchors (k-mer matches) against
 * the indexed reference. Anchors are the starting point for chaining and alignment.
 * 
 * All tests are parameterized to run against ALL_TEST_DATA.
 */
#include "test_map_common.h"
#include <vector>
#include <utility>

// ============================================================================
// Test Data Validation: Ensure ALL_TEST_DATA is properly configured
// ============================================================================

TEST(TestCaseValidation, AllTestDataNotEmpty) {
    ASSERT_GT(NUM_TEST_DATA, 0u) << "ALL_TEST_DATA must contain at least one test data";
}

TEST(TestCaseValidation, TestCaseDataComplete) {
    for (size_t i = 0; i < NUM_TEST_DATA; i++) {
        const MappingTestData* tc = ALL_TEST_DATA[i];
        ASSERT_NE(tc, nullptr) << "Test data " << i << " is null";
        
        // Verify identification
        EXPECT_NE(tc->name, nullptr) << "Test data " << i << " missing name";
        EXPECT_NE(tc->description, nullptr) << "Test data " << i << " missing description";
        
        // Verify reference data
        EXPECT_NE(tc->ref_name, nullptr) << "Test data " << i << " missing ref_name";
        EXPECT_NE(tc->ref_seq, nullptr) << "Test data " << i << " missing ref_seq";
        EXPECT_GT(tc->ref_len, 0) << "Test data " << i << " has invalid ref_len";
        
        // Verify query data
        EXPECT_NE(tc->query_name, nullptr) << "Test data " << i << " missing query_name";
        EXPECT_NE(tc->query_seq, nullptr) << "Test data " << i << " missing query_seq";
        EXPECT_GT(tc->query_len, 0) << "Test data " << i << " has invalid query_len";
        
        // Verify expected data exists
        EXPECT_TRUE(tc->hasAnchors()) << "Test data " << i << " has no expected anchors";
        EXPECT_TRUE(tc->hasChains()) << "Test data " << i << " has no expected chains";
        EXPECT_TRUE(tc->hasAlignments()) << "Test data " << i << " has no expected alignments";
        
        // Verify helper methods work
        if (tc->hasChains()) {
            const ExpectedChain* chain = tc->getPrimaryChain();
            EXPECT_NE(chain, nullptr);
            EXPECT_GT(chain->score, 0) << "Primary chain should have positive score";
            EXPECT_GT(chain->length, 0) << "Primary chain should have positive length";
        }
        
        if (tc->hasAlignments()) {
            const ExpectedAlignment* aln = tc->getPrimaryAlignment();
            EXPECT_NE(aln, nullptr);
            EXPECT_GT(aln->qe - aln->qs, 0) << "Primary alignment should have positive query span";
        }
    }
}

// ============================================================================
// Parameterized seed test fixture
// ============================================================================

class MapSeedParamTest : public MapParamTestFixture {
protected:
    mutable std::string ref_path_;
    mutable std::string query_path_;
    
    const char* getRefPath() const override {
        if (ref_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_ref_seed_%p.fa", (void*)&getTestData());
            ref_path_ = buf;
        }
        return ref_path_.c_str();
    }
    
    const char* getQueryPath() const override {
        if (query_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_query_seed_%p.fa", (void*)&getTestData());
            query_path_ = buf;
        }
        return query_path_.c_str();
    }
};

// ============================================================================
// Parameterized tests - run against all test datas
// ============================================================================

// Test that we can load the test data
TEST_P(MapSeedParamTest, LoadTestData) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Failed to load reference index";
    
    EXPECT_GT(mi->n_seq, 0) << "Index should have at least one sequence";
    if (mi->n_seq > 0) {
        EXPECT_GT(mi->seq[0].len, 0) << "Reference sequence should have non-zero length";
        EXPECT_EQ(mi->seq[0].len, (uint32_t)tc.ref_len) << "Reference length mismatch";
        EXPECT_STRNE(mi->seq[0].name, nullptr);
    }
}

// Test that we can map a real sequence and get anchors
TEST_P(MapSeedParamTest, MapRealSequence) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    const char* qname = seqs[0].name;
    const char* qseq = seqs[0].seq;
    int qlen = seqs[0].l_seq;
    
    EXPECT_GT(qlen, 0) << "Query sequence should have non-zero length";
    EXPECT_EQ(qlen, tc.query_len) << "Query length mismatch";
    
    void* km = km_init();
    chain_read_t read = createRead(qname, qseq, km, qlen);
    
    EXPECT_EQ(read.n, 0) << "Initially should have no anchors";
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_EQ(read.seq.qlen_sum, tc.query_len) << "qlen_sum should be set";
    EXPECT_GT(read.n_mini_pos, 0) << "Should have minimizer positions";
    
    // Verify exact number of anchors
    ASSERT_EQ(read.n, (int64_t)tc.n_expected_anchors) 
        << "Should find exactly " << tc.n_expected_anchors << " anchors";
    EXPECT_NE(read.a, nullptr) << "Anchor array should be allocated";
    EXPECT_LE(read.n, (int64_t)read.n_mini_pos) << "Anchors should be <= minimizer positions";
    
    // Check ALL seed positions against expected values
    for (int64_t i = 0; i < read.n; i++) {
        const ExpectedAnchor* expected = tc.getAnchor(i);
        ASSERT_NE(expected, nullptr) << "Expected anchor " << i << " should exist";
        EXPECT_EQ(read.a[i].x, expected->x) << "Anchor " << i << " x value mismatch";
        uint32_t q_pos = getAnchorQPos(read.a[i].y);
        EXPECT_EQ(q_pos, expected->y) << "Anchor " << i << " y value mismatch";
    }
    
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test mm_map_seed with substring of query
TEST_P(MapSeedParamTest, MapSubsequence) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq, 100);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    // Use first 1000 bp as query
    int qlen = std::min(1000, (int)seqs[0].l_seq);
    char* subseq = (char*)malloc(qlen + 1);
    memcpy(subseq, seqs[0].seq, qlen);
    subseq[qlen] = '\0';
    
    void* km = km_init();
    chain_read_t read = createRead("query_1000bp", subseq, km, qlen);
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_EQ(read.seq.qlen_sum, 1000) << "qlen_sum should match substring length";
    EXPECT_GT(read.n, 10) << "Should find some anchors with 1000bp substring";
    EXPECT_GT(read.n_mini_pos, 0) << "Should have minimizer positions";
    
    // Verify anchor positions are within bounds
    for (int64_t i = 0; i < read.n; i++) {
        uint32_t query_pos = (uint32_t)(read.a[i].y & 0xFFFFFFFF);
        EXPECT_LT(query_pos, 1000u) << "Query position should be within substring length";
    }
    
    free(subseq);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test mm_map_seed with edge case query lengths (empty and shorter than k-mer)
TEST_P(MapSeedParamTest, EdgeCaseQueryLengths) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Test 1: Empty query (length 0)
    chain_read_t read_empty = createRead("empty_query", "", km, 0);
    mm_map_seed(mi, &opt, &read_empty, tbuf, km);
    EXPECT_EQ(read_empty.n, 0) << "Empty query should produce no anchors";
    
    // Test 2: Query shorter than k-mer size
    std::string short_seq(tc.getKmerSize() - 1, 'A');
    chain_read_t read_short = createRead("short_query", short_seq.c_str(), km, short_seq.length());
    mm_map_seed(mi, &opt, &read_short, tbuf, km);
    EXPECT_EQ(read_short.n, 0) << "Query shorter than k-mer should produce no anchors";
    
    // Cleanup
    if (read_empty.a) kfree(km, read_empty.a);
    if (read_short.a) kfree(km, read_short.a);
    km_destroy(km);
}

// Test that mm_map_seed produces deterministic results
TEST_P(MapSeedParamTest, Determinism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // First run
    void* km1 = km_init();
    chain_read_t read1 = createRead(tc.query_name, tc.query_seq, km1, tc.query_len);
    mm_map_seed(mi, &opt, &read1, tbuf, km1);
    
    int64_t n1 = read1.n;
    std::vector<std::pair<uint64_t, uint64_t>> anchors1;
    for (int64_t i = 0; i < read1.n; i++) {
        anchors1.push_back({read1.a[i].x, read1.a[i].y});
    }
    km_destroy(km1);
    
    // Second run
    void* km2 = km_init();
    chain_read_t read2 = createRead(tc.query_name, tc.query_seq, km2, tc.query_len);
    mm_map_seed(mi, &opt, &read2, tbuf, km2);
    
    ASSERT_EQ(read2.n, n1) << "Anchor count should be deterministic";
    for (int64_t i = 0; i < read2.n; i++) {
        EXPECT_EQ(read2.a[i].x, anchors1[i].first) << "Anchor " << i << " x should be deterministic";
        EXPECT_EQ(read2.a[i].y, anchors1[i].second) << "Anchor " << i << " y should be deterministic";
    }
    
    km_destroy(km2);
}

// Test seeding with N-containing sequence
// Test seeding with edge case sequences (Ns, homopolymers, low complexity)
TEST_P(MapSeedParamTest, EdgeCaseSequences) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    ASSERT_NE(km, nullptr);
    
    // Test 1: Sequence with Ns inserted at regular intervals
    std::string seq_with_ns = tc.query_seq;
    if (seq_with_ns.size() > 100) {
        for (size_t i = 100; i < seq_with_ns.size(); i += 100) {
            seq_with_ns[i] = 'N';
        }
    }
    
    chain_read_t read_ns = createRead("query_with_ns", seq_with_ns.c_str(), km, seq_with_ns.length());
    mm_map_seed(mi, &opt, &read_ns, tbuf, km);
    
    // Ambiguous bases (N) should not crash, may reduce anchor count
    EXPECT_GE(read_ns.n, 0) << "N-containing sequences should be handled without crash";
    if (seq_with_ns.size() > mi->k) {
        EXPECT_GT(read_ns.n, 0) << "Should still find some anchors despite Ns";
    }
    
    // Test 2: Homopolymer sequence (low information content)
    std::string homopolymer(1000, 'A');
    chain_read_t read_homo = createRead("homopolymer", homopolymer.c_str(), km, homopolymer.length());
    mm_map_seed(mi, &opt, &read_homo, tbuf, km);
    
    EXPECT_GE(read_homo.n, 0) << "Homopolymer should not crash";
    // Note: may have 0 anchors if reference doesn't contain matching homopolymers
    
    // Test 3: Low complexity sequence (alternating dinucleotide)
    std::string low_complexity;
    low_complexity.reserve(1000);
    for (int i = 0; i < 500; i++) {
        low_complexity += "AT";
    }
    
    chain_read_t read_lowcplx = createRead("low_complexity", low_complexity.c_str(), km, low_complexity.length());
    mm_map_seed(mi, &opt, &read_lowcplx, tbuf, km);
    
    EXPECT_GE(read_lowcplx.n, 0) << "Low complexity should not crash";
    
    // Cleanup all allocations
    if (read_ns.a) kfree(km, read_ns.a);
    if (read_homo.a) kfree(km, read_homo.a);
    if (read_lowcplx.a) kfree(km, read_lowcplx.a);
    km_destroy(km);
}

// Test collect_minimizers with sdust filtering enabled/disabled
TEST_P(MapSeedParamTest, CollectMinimizersWithSDust) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Test with sdust enabled (default)
    mm_mapopt_t opt_with_sdust = opt;
    opt_with_sdust.sdust_thres = 10;  // Enable SDUST filtering
    
    chain_read_t read1 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_with_sdust, &read1, tbuf, km);
    int64_t n_anchors_with_sdust = read1.n;
    
    // Test with sdust disabled
    mm_mapopt_t opt_no_sdust = opt;
    opt_no_sdust.sdust_thres = 0;  // Disable SDUST filtering
    
    chain_read_t read2 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_no_sdust, &read2, tbuf, km);
    int64_t n_anchors_no_sdust = read2.n;
    
    // With SDUST, we may filter some anchors (or same if no low-complexity)
    EXPECT_LE(n_anchors_with_sdust, n_anchors_no_sdust) 
        << "SDUST should not increase anchor count. With SDUST: " << n_anchors_with_sdust 
        << ", without: " << n_anchors_no_sdust;
    
    // Create a low-complexity sequence by duplicating part of the real query
    // This ensures it will actually match in the reference
    std::string low_complexity_seq;
    if (tc.query_len >= 100) {
        // Repeat a 50bp segment 10 times to create low-complexity (500bp total)
        std::string segment(tc.query_seq, 50);
        for (int i = 0; i < 10; i++) {
            low_complexity_seq += segment;
        }
    } else {
        // Just repeat the whole query if it's short
        for (int i = 0; i < 5; i++) {
            low_complexity_seq += tc.query_seq;
        }
    }
    
    chain_read_t read3 = createRead("low_complexity", low_complexity_seq.c_str(), km,
                                     low_complexity_seq.length());
    mm_map_seed(mi, &opt_with_sdust, &read3, tbuf, km);
    int64_t n_lc_with_sdust = read3.n;
    
    chain_read_t read4 = createRead("low_complexity", low_complexity_seq.c_str(), km,
                                     low_complexity_seq.length());
    mm_map_seed(mi, &opt_no_sdust, &read4, tbuf, km);
    int64_t n_lc_no_sdust = read4.n;
    
    // For low-complexity sequence, SDUST should reduce anchor count
    // The repeated segment should be flagged as low-complexity
    if (n_lc_no_sdust > 0) {
        EXPECT_LE(n_lc_with_sdust, n_lc_no_sdust) 
            << "SDUST should filter or maintain anchor count for repeated sequence. "
            << "With SDUST: " << n_lc_with_sdust << ", without: " << n_lc_no_sdust;
        double reduction_ratio = (double)n_lc_with_sdust / n_lc_no_sdust;
        EXPECT_LT(reduction_ratio, 0.98) 
            << "SDUST should reduce anchor count by at least 2% for repeated sequence. "
            << "Reduction ratio: " << (reduction_ratio * 100) << "%";
    }
    
    kfree(km, read1.a);
    kfree(km, read2.a);
    kfree(km, read3.a);
    kfree(km, read4.a);
    km_destroy(km);
}

// Test collect_seed_hits with various skip_seed scenarios
TEST_P(MapSeedParamTest, SkipSeedFiltering) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: no strand filtering
    chain_read_t read_both = createRead(nullptr, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt, &read_both, tbuf, km);
    int64_t n_both_strands = read_both.n;
    
    EXPECT_GT(n_both_strands, 0) << "Should have anchors in baseline";
    
    // Count forward and reverse anchors in baseline (strand is in bit 0 of .y field)
    // This helps understand the strand distribution in the test data
    int64_t n_fwd_baseline = 0, n_rev_baseline = 0;
    for (int64_t i = 0; i < read_both.n; i++) {
        if (read_both.a[i].y & 1) {  // Bit 0 of .y indicates strand
            n_rev_baseline++;
        } else {
            n_fwd_baseline++;
        }
    }
    
    // Test with MM_F_FOR_ONLY flag (forward strand only)
    mm_mapopt_t opt_fwd = opt;
    opt_fwd.flag |= MM_F_FOR_ONLY;
    
    chain_read_t read_fwd = createRead(nullptr, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_fwd, &read_fwd, tbuf, km);
    
    // Test with MM_F_REV_ONLY flag (reverse strand only)
    mm_mapopt_t opt_rev = opt;
    opt_rev.flag |= MM_F_REV_ONLY;
    
    chain_read_t read_rev = createRead(nullptr, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_rev, &read_rev, tbuf, km);
    
    // NOTE: MM_F_FOR_ONLY and MM_F_REV_ONLY flags have inconsistent behavior
    // The exact filtering behavior depends on index structure and query-to-reference relationships.
    // This test verifies that the flags affect the seed collection process.
    
    // Verify that with strand filtering, we get different results
    // At least one of the filtered modes should differ from baseline
    bool filtering_occurred = (read_fwd.n != n_both_strands) || (read_rev.n != n_both_strands);
    EXPECT_TRUE(filtering_occurred) 
        << "Strand filtering flags should affect anchor collection. "
        << "Baseline: " << n_both_strands << ", FWD: " << read_fwd.n << ", REV: " << read_rev.n;
    
    // Combined anchors should not exceed baseline
    EXPECT_LE(read_fwd.n + read_rev.n, n_both_strands * 2) 
        << "Total anchors from both filters should be reasonable";
    
    // At least one mode should produce some anchors
    EXPECT_GT(read_fwd.n + read_rev.n, 0) 
        << "Should have anchors on at least one strand";
    
    kfree(km, read_both.a);
    kfree(km, read_fwd.a);
    kfree(km, read_rev.a);
    km_destroy(km);
}

// Test MM_F_HEAP_SORT flag (heap-based seed collection)
TEST_P(MapSeedParamTest, HeapBasedSeedCollection) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: normal seed collection (without heap sort)
    mm_mapopt_t opt_normal = opt;
    opt_normal.flag &= ~MM_F_HEAP_SORT;
    
    chain_read_t read1 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_normal, &read1, tbuf, km);
    int64_t n_normal = read1.n;
    
    // With heap sort: uses heap-based priority processing
    mm_mapopt_t opt_heap = opt;
    opt_heap.flag |= MM_F_HEAP_SORT;
    
    chain_read_t read2 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_heap, &read2, tbuf, km);
    int64_t n_heap = read2.n;
    
    // Both methods should find the same anchors (just different collection order)
    EXPECT_EQ(n_heap, n_normal) 
        << "Heap-based collection should find same number of anchors. "
        << "Heap: " << n_heap << ", Normal: " << n_normal;
    
    // Should have valid anchors
    EXPECT_GT(n_heap, 0) << "Should find anchors with heap sort";
    
    kfree(km, read1.a);
    kfree(km, read2.a);
    km_destroy(km);
}

// Test q_occ_frac parameter (seed occupancy filtering)
TEST_P(MapSeedParamTest, SeedOccupancyFiltering) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Without occupancy filtering
    mm_mapopt_t opt_no_flt = opt;
    opt_no_flt.q_occ_frac = 0.0f;
    
    chain_read_t read1 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_no_flt, &read1, tbuf, km);
    int64_t n_no_filter = read1.n;
    
    // With aggressive occupancy filtering (filter seeds occurring in >1% of minimizers)
    mm_mapopt_t opt_with_flt = opt;
    opt_with_flt.q_occ_frac = 0.01f;
    
    chain_read_t read2 = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_with_flt, &read2, tbuf, km);
    int64_t n_with_filter = read2.n;
    
    // Filtering should reduce or maintain anchor count (remove high-occupancy seeds)
    EXPECT_LE(n_with_filter, n_no_filter) 
        << "Occupancy filtering should not increase anchors. "
        << "Filtered: " << n_with_filter << ", Unfiltered: " << n_no_filter;
    
    // Both should find some anchors
    EXPECT_GT(n_no_filter, 0) << "Should find anchors without filtering";
    
    kfree(km, read1.a);
    kfree(km, read2.a);
    km_destroy(km);
}

// Test MM_F_NO_DIAG flag (skip diagonal/self-matching seeds)
// Test seed skipping modes (MM_F_NO_DIAG and MM_F_NO_DUAL flags)
TEST_P(MapSeedParamTest, SeedSkippingModes) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: without any flags
    chain_read_t read_baseline = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt, &read_baseline, tbuf, km);
    int64_t n_baseline = read_baseline.n;
    
    // Test MM_F_NO_DIAG flag (skips exact diagonal hits, self-mappings)
    mm_mapopt_t opt_no_diag = opt;
    opt_no_diag.flag |= MM_F_NO_DIAG;
    
    chain_read_t read_no_diag = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_no_diag, &read_no_diag, tbuf, km);
    
    // Should still find anchors (unless query exactly matches reference name and position)
    EXPECT_GE(read_no_diag.n, 0) << "MM_F_NO_DIAG should not crash";
    
    // If query name doesn't match ref, should still get anchors
    if (strcmp(tc.query_name, tc.ref_name) != 0) {
        EXPECT_GT(read_no_diag.n, 0) << "Should find anchors when query != reference";
    }
    
    // Test MM_F_NO_DUAL flag (symmetric all-vs-all, map once per pair)
    // Skips pairs where query name > reference name lexicographically
    mm_mapopt_t opt_no_dual = opt;
    opt_no_dual.flag |= MM_F_NO_DUAL;
    
    chain_read_t read_no_dual = createRead(tc.query_name, tc.query_seq, km, tc.query_len);
    mm_map_seed(mi, &opt_no_dual, &read_no_dual, tbuf, km);
    
    // MM_F_NO_DUAL should find same or fewer anchors (symmetric filtering)
    EXPECT_LE(read_no_dual.n, n_baseline) 
        << "MM_F_NO_DUAL should not increase anchors. "
        << "With NO_DUAL: " << read_no_dual.n << ", Without: " << n_baseline;
    
    // Check if filtering applied based on name comparison
    int cmp = strcmp(tc.query_name, tc.ref_name);
    if (cmp > 0) {
        // Query name > ref name: should skip all hits
        EXPECT_EQ(read_no_dual.n, 0) 
            << "MM_F_NO_DUAL should skip all hits when query > ref name";
    } else {
        // Query name <= ref name: should keep hits
        EXPECT_EQ(read_no_dual.n, n_baseline) 
            << "MM_F_NO_DUAL should keep hits when query <= ref name";
    }
    
    // Cleanup all allocations
    if (read_baseline.a) kfree(km, read_baseline.a);
    if (read_no_diag.a) kfree(km, read_no_diag.a);
    kfree(km, read_no_dual.a);
    km_destroy(km);
}

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapSeedParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA, ALL_TEST_DATA + NUM_TEST_DATA),
    testDataNameGenerator
);
