#include "test_map_common.h"
#include "expected_anchors_MT.h"

// Use unique temp file paths to avoid collision with other tests
class MapSeedTest : public MapTestFixture {
protected:
    const char* getRefPath() const override { return "/tmp/mt_human_seed.fa"; }
    const char* getQueryPath() const override { return "/tmp/mt_orang_seed.fa"; }
};

// Parameterized test for k and w values
struct KWParam { int k; int w; };

class MapSeedParamTest : public MapSeedTest, public ::testing::WithParamInterface<KWParam> {};

TEST_P(MapSeedParamTest, MapWithParamK_W) {
    ASSERT_NE(mi, nullptr);

    // NOTE: k and w are index-time parameters (mm_idxopt_t), not mapping-time.
    // To truly parameterize k/w, the index must be rebuilt per parameter.
    // For now, this test validates mapping invariants across parameter sets
    // using the default index (k=15, w=10).
    KWParam p = GetParam();
    (void)p; // Suppress unused warning; kept for future index parameterization

    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);

    // Prepare read
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);

    // Run mapping
    mm_map_seed(mi, &opt, &read, tbuf, km);

    // Invariants and sanity
    EXPECT_EQ(read.seq.qlen_sum, (int)seqs[0].l_seq);
    EXPECT_GE(read.n, 0);
    EXPECT_GT(read.n_mini_pos, 0);
    EXPECT_LE(read.n, (int64_t)read.n_mini_pos);

    // With default index (k=15, w=10) and similar genomes, expect meaningful anchors
    EXPECT_GT(read.n, 50) << "Anchors should be found for similar genomes";

    // Cleanup
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

INSTANTIATE_TEST_SUITE_P(
    KWMatrice,
    MapSeedParamTest,
    ::testing::Values(
        KWParam{15, 10},
        KWParam{15, 20},
        KWParam{19, 10},
        KWParam{19, 20}
    )
);

// Test that we can load the test data
TEST_F(MapSeedTest, LoadTestData) {
    ASSERT_NE(mi, nullptr) << "Failed to load MT-human.fa index";
    EXPECT_GT(mi->n_seq, 0) << "Index should have at least one sequence";
    if (mi->n_seq > 0) {
        EXPECT_GT(mi->seq[0].len, 0) << "Reference sequence should have non-zero length";
        // Sanity: For MT-human.fa, length should be exactly 16569
        EXPECT_EQ(mi->seq[0].len, 16569) << "Unexpected MT-human length; test data mismatch";
        // Optional sanity for name
        EXPECT_STRNE(mi->seq[0].name, nullptr);
    }
}

// Test that we can map a real sequence and get anchors
TEST_F(MapSeedTest, MapRealSequence) {
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    // Get the first query sequence
    const char* qname = seqs[0].name;
    const char* qseq = seqs[0].seq;
    int qlen = seqs[0].l_seq;
    
    EXPECT_GT(qlen, 0) << "Query sequence should have non-zero length";
    EXPECT_EQ(qlen, 16499) << "MT-orang sequence should be 16499 bp";
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(qname, qseq, km);
    
    // Initialize values that mm_map_seed will update
    EXPECT_EQ(read.n, 0) << "Initially should have no anchors";
    EXPECT_EQ(read.rep_len, 0) << "Initially rep_len should be 0";
    
    // Call mm_map_seed - this is the function we're testing
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    // Verify outputs based on actual run with MT-human vs MT-orang
    EXPECT_EQ(read.seq.qlen_sum, 16499) << "qlen_sum should be set to query length";
    EXPECT_EQ(read.rep_len, 0) << "rep_len should be 0 for these sequences";
    EXPECT_GT(read.n_mini_pos, 300) << "Should have minimizer positions";
    
    // Verify exact number of anchors
    ASSERT_EQ(read.n, (int64_t)num_expected_anchors_MT) 
        << "Should find exactly " << num_expected_anchors_MT << " anchors between MT-human and MT-orang";
    EXPECT_NE(read.a, nullptr) << "Anchor array should be allocated";
    // Sanity: anchors should not exceed minimizer positions
    EXPECT_LE(read.n, (int64_t)read.n_mini_pos) << "Anchors should be <= minimizer positions";
    
    // Check ALL seed positions against expected values
    // Note: y is encoded as q_span<<32 | q_pos, so extract lower 32 bits for q_pos
    for (int64_t i = 0; i < read.n; i++) {
        EXPECT_EQ(read.a[i].x, expected_anchors_MT[i].x) 
            << "Anchor " << i << " x value mismatch";
        uint32_t q_pos = (uint32_t)(read.a[i].y & 0xFFFFFFFF);
        EXPECT_EQ(q_pos, expected_anchors_MT[i].y) 
            << "Anchor " << i << " y value mismatch";
    }
    
    // Cleanup
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test mm_map_seed with substring of query
TEST_F(MapSeedTest, MapSubsequence) {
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
    const char* qname = "MT_orang_1000bp";
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(qname, subseq, km);
    
    // Call mm_map_seed
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    // Verify outputs
    EXPECT_EQ(read.seq.qlen_sum, 1000) << "qlen_sum should match substring length";
    EXPECT_GT(read.n, 10) << "Should find some anchors even with 1000bp substring";
    EXPECT_GT(read.n_mini_pos, 0) << "Should have minimizer positions";
    
    // Verify anchor positions are within bounds
    for (int64_t i = 0; i < read.n; i++) {
        // y is encoded as q_span<<32 | q_pos; extract q_pos for bounds checking
        uint32_t query_pos = (uint32_t)(read.a[i].y & 0xFFFFFFFF);
        EXPECT_LT(query_pos, 1000) << "Query position should be within substring length";
    }
    
    // Cleanup
    free(subseq);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test mm_map_seed with empty query
TEST_F(MapSeedTest, EmptyQuery) {
    ASSERT_NE(mi, nullptr);
    
    const char* qseq = "";
    const char* qname = "empty_query";
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(qname, qseq, km);
    
    // Call mm_map_seed with empty sequence
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    // Should return no anchors
    EXPECT_EQ(read.n, 0) << "Empty query should produce no anchors";
    
    // Cleanup
    km_destroy(km);
}

// Test mm_map_seed with very short query (shorter than k-mer)
TEST_F(MapSeedTest, ShortQuery) {
    ASSERT_NE(mi, nullptr);
    
    // Create a query shorter than typical k-mer size (15)
    const char* short_seq = "ACGTACGTACGT"; // 12 bp
    const char* qname = "short_query";
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(qname, short_seq, km);
    
    // Call mm_map_seed - should handle gracefully
    mm_map_seed(mi, &opt, &read, tbuf, km);
    
    // Verify outputs - short sequences typically don't produce anchors
    EXPECT_EQ(read.seq.qlen_sum, 12) << "qlen_sum should be set correctly";
    // Very short sequences unlikely to have matches, but shouldn't crash
    EXPECT_GE(read.n, 0) << "Anchor count should be non-negative";
    
    // Cleanup
    km_destroy(km);
}
