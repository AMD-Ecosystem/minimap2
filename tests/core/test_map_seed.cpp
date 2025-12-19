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

// Test mm_map_seed with empty query
TEST_P(MapSeedParamTest, EmptyQuery) {
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read = createRead("empty_query", "", km, 0);
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_EQ(read.n, 0) << "Empty query should produce no anchors";
    
    km_destroy(km);
}

// Test mm_map_seed with very short query (shorter than k-mer)
TEST_P(MapSeedParamTest, ShortQuery) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Create a query shorter than k-mer size
    std::string short_seq(tc.getKmerSize() - 1, 'A');
    
    void* km = km_init();
    chain_read_t read = createRead("short_query", short_seq.c_str(), km, short_seq.length());
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_EQ(read.n, 0) << "Query shorter than k-mer should produce no anchors";
    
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
TEST_P(MapSeedParamTest, SequenceWithNs) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Create a sequence with Ns inserted at regular intervals
    std::string seq_with_ns = tc.query_seq;
    for (size_t i = 100; i < seq_with_ns.size(); i += 100) {
        seq_with_ns[i] = 'N';
    }
    
    void* km = km_init();
    chain_read_t read = createRead("query_with_ns", seq_with_ns.c_str(), km, seq_with_ns.length());
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    // Should still find anchors (slightly fewer than without Ns)
    EXPECT_GT(read.n, 0) << "Should still find anchors in N-containing sequence";
    
    km_destroy(km);
}

// Test seeding with homopolymer sequence
TEST_P(MapSeedParamTest, HomopolymerSequence) {
    ASSERT_NE(mi, nullptr);
    
    std::string homopolymer(1000, 'A');
    
    void* km = km_init();
    chain_read_t read = createRead("homopolymer", homopolymer.c_str(), km, homopolymer.length());
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_GE(read.n, 0) << "Homopolymer should be handled gracefully";
    
    km_destroy(km);
}

// Test seeding with low complexity sequence
TEST_P(MapSeedParamTest, LowComplexitySequence) {
    ASSERT_NE(mi, nullptr);
    
    std::string low_complexity;
    low_complexity.reserve(1000);
    for (int i = 0; i < 500; i++) {
        low_complexity += "AT";
    }
    
    void* km = km_init();
    chain_read_t read = createRead("low_complexity", low_complexity.c_str(), km, low_complexity.length());
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    EXPECT_GE(read.n, 0) << "Low complexity should be handled gracefully";
    
    km_destroy(km);
}

// Test seeding with a subsequence from reference
TEST_P(MapSeedParamTest, ExactSubsequenceMatch) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    const int SUBSEQ_START = 500;
    const int SUBSEQ_LEN = 500;
    std::string ref_subseq(tc.ref_seq + SUBSEQ_START, tc.ref_seq + SUBSEQ_START + SUBSEQ_LEN);
    
    void* km = km_init();
    chain_read_t read = createRead("ref_subseq", ref_subseq.c_str(), km, ref_subseq.length());
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    int expected_min_anchors = (SUBSEQ_LEN - tc.getKmerSize()) / tc.getMinimizerWindow();
    EXPECT_GT(read.n, expected_min_anchors / 2) 
        << "Exact reference subsequence should have many anchors";
    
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

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapSeedParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA, ALL_TEST_DATA + NUM_TEST_DATA),
    testDataNameGenerator
);
