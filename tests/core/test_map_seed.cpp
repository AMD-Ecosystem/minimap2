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
    chain_read_t read = createRead(qname, qseq, km);
    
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
    chain_read_t read = createRead("query_1000bp", subseq, km);
    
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
    chain_read_t read = createRead("empty_query", "", km);
    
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
    chain_read_t read = createRead("short_query", short_seq.c_str(), km);
    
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
    chain_read_t read1 = createRead(tc.query_name, tc.query_seq, km1);
    mm_map_seed(mi, &opt, &read1, tbuf, km1);
    
    int64_t n1 = read1.n;
    std::vector<std::pair<uint64_t, uint64_t>> anchors1;
    for (int64_t i = 0; i < read1.n; i++) {
        anchors1.push_back({read1.a[i].x, read1.a[i].y});
    }
    km_destroy(km1);
    
    // Second run
    void* km2 = km_init();
    chain_read_t read2 = createRead(tc.query_name, tc.query_seq, km2);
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
    chain_read_t read = createRead("query_with_ns", seq_with_ns.c_str(), km);
    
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
    chain_read_t read = createRead("homopolymer", homopolymer.c_str(), km);
    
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
    chain_read_t read = createRead("low_complexity", low_complexity.c_str(), km);
    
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
    chain_read_t read = createRead("ref_subseq", ref_subseq.c_str(), km);
    
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    int expected_min_anchors = (SUBSEQ_LEN - tc.getKmerSize()) / tc.getMinimizerWindow();
    EXPECT_GT(read.n, expected_min_anchors / 2) 
        << "Exact reference subsequence should have many anchors";
    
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
