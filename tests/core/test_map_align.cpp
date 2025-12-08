/**
 * Tests for mm_map_align function
 * 
 * mm_map_align takes the output from mm_map_chain (chained anchors) and performs
 * sequence alignment to produce final alignment results (mm_reg1_t).
 */
#include "test_map_common.h"

// Expected alignment values for MT-human vs MT-orang (for regression testing)
// These values were captured from verified debug output
static const int32_t EXPECTED_N_REGS = 1;           // Number of alignments expected
static const int32_t EXPECTED_REG0_SCORE = 3187;    // Chain/alignment score
static const int32_t EXPECTED_REG0_DP_SCORE = 18198;// DP alignment score
static const int32_t EXPECTED_REG0_QS = 0;          // Query start
static const int32_t EXPECTED_REG0_QE = 16025;      // Query end
static const int32_t EXPECTED_REG0_RS = 576;        // Reference start
static const int32_t EXPECTED_REG0_RE = 16569;      // Reference end
static const int32_t EXPECTED_REG0_MAPQ = 60;       // Mapping quality
static const int32_t EXPECTED_REG0_REV = 0;         // Forward strand
static const int32_t EXPECTED_REG0_N_CIGAR_MIN = 200; // Minimum CIGAR operations

// Use unique temp file paths to avoid collision with other tests
class MapAlignTest : public MapTestFixture {
protected:
    const char* getRefPath() const override { return "/tmp/mt_human_align.fa"; }
    const char* getQueryPath() const override { return "/tmp/mt_orang_align.fa"; }
    
    void SetUp() override {
        MapTestFixture::SetUp();
        // Enable CIGAR generation for alignment tests
        opt.flag |= MM_F_CIGAR;
    }
    
    // Helper: Run full seed -> chain -> align pipeline
    void runAlignPipeline(chain_read_t& read, mm_reg1_t** regs, int* n_regs, void* km) {
        mm_map_seed(mi, &opt, &read, tbuf, km);
        mm_map_chain(mi, &opt, &read, tbuf, km);
        mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    }
    
    // Helper: Cleanup alignment results
    void freeAlignments(mm_reg1_t* regs, int n_regs) {
        if (!regs) return;
        for (int i = 0; i < n_regs; i++) {
            free(regs[i].p);
        }
        free(regs);
    }
    
    // Helper: Reverse complement a sequence
    std::string reverseComplement(const char* seq) {
        std::string result;
        size_t len = strlen(seq);
        result.reserve(len);
        for (size_t i = len; i > 0; --i) {
            char c = seq[i - 1];
            switch (c) {
                case 'A': case 'a': result += 'T'; break;
                case 'T': case 't': result += 'A'; break;
                case 'G': case 'g': result += 'C'; break;
                case 'C': case 'c': result += 'G'; break;
                default: result += 'N'; break;
            }
        }
        return result;
    }
};

// Test that mm_map_align produces valid alignments from chained anchors
TEST_F(MapAlignTest, AlignRealSequence) {
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr) << "Failed to read query sequences";
    ASSERT_GT(n_seq, 0);
    
    // Create chain_read_t structure
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    // Run full pipeline
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Verify alignment outputs
    ASSERT_GT(n_regs[0], 0) << "Should have at least one alignment";
    ASSERT_NE(regs[0], nullptr) << "Alignment array should be allocated";
    
    // Check first alignment
    mm_reg1_t* r = &regs[0][0];
    
    // Basic sanity checks
    EXPECT_GE(r->rid, 0) << "Reference ID should be valid";
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GE(r->qs, 0) << "Query start should be non-negative";
    EXPECT_GT(r->qe, r->qs) << "Query end should be greater than start";
    EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
    EXPECT_GT(r->re, r->rs) << "Reference end should be greater than start";
    EXPECT_LE(r->mapq, 60) << "Mapping quality should be <= 60";
    
    // Regression tests: verify exact expected values
    EXPECT_EQ(n_regs[0], EXPECTED_N_REGS) << "Number of alignments should match expected";
    EXPECT_EQ(r->score, EXPECTED_REG0_SCORE) << "Alignment score should match expected";
    EXPECT_EQ(r->qs, EXPECTED_REG0_QS) << "Query start should match expected";
    EXPECT_EQ(r->qe, EXPECTED_REG0_QE) << "Query end should match expected";
    EXPECT_EQ(r->rs, EXPECTED_REG0_RS) << "Reference start should match expected";
    EXPECT_EQ(r->re, EXPECTED_REG0_RE) << "Reference end should match expected";
    EXPECT_EQ(r->mapq, EXPECTED_REG0_MAPQ) << "Mapping quality should match expected";
    EXPECT_EQ(r->rev, EXPECTED_REG0_REV) << "Strand should be forward";
    
    // Check that alignment covers most of the query
    int align_len = r->qe - r->qs;
    EXPECT_GT(align_len, 15000) << "Alignment should cover most of query (~16499bp)";
    
    // CIGAR should be present (we enabled MM_F_CIGAR)
    EXPECT_NE(r->p, nullptr) << "CIGAR information should be present";
    if (r->p) {
        EXPECT_EQ(r->p->dp_score, EXPECTED_REG0_DP_SCORE) << "DP score should match expected";
        EXPECT_GE(r->p->n_cigar, EXPECTED_REG0_N_CIGAR_MIN) << "Should have enough CIGAR operations";
    }
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment with a subsequence
TEST_F(MapAlignTest, AlignSubsequence) {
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
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Verify alignment
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    EXPECT_LE(r->qe, qlen) << "Query end should be within query bounds";
    EXPECT_EQ(r->qs, 0) << "Query start should be at beginning";
    EXPECT_GT(r->score, 800) << "Score should be reasonable for 2000bp match";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    free(subseq);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment with no chains (edge case)
TEST_F(MapAlignTest, AlignEmptyInput) {
    ASSERT_NE(mi, nullptr);
    
    const char* short_seq = "NNNNNNNN"; // Very short, unlikely to match
    void* km = km_init();
    chain_read_t read = createRead("no_match_query", short_seq, km);
    
    // Run full pipeline
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Should handle gracefully - 0 alignments expected
    EXPECT_EQ(n_regs[0], 0) << "No alignments expected for N-only sequence";
    
    // Cleanup (array may be allocated even if empty)
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test that alignments are sorted by score (descending)
TEST_F(MapAlignTest, AlignmentsSortedByScore) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Verify alignments are sorted by score (descending)
    if (n_regs[0] > 1) {
        for (int i = 1; i < n_regs[0]; i++) {
            EXPECT_GE(regs[0][i-1].score, regs[0][i].score) 
                << "Alignments should be sorted by score descending at index " << i;
        }
    }
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment without CIGAR generation
TEST_F(MapAlignTest, AlignWithoutCIGAR) {
    ASSERT_NE(mi, nullptr);
    
    // Disable CIGAR generation
    opt.flag &= ~MM_F_CIGAR;
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    
    // Without MM_F_CIGAR, p should be null (no detailed alignment info)
    EXPECT_EQ(r->p, nullptr) << "CIGAR should not be generated without MM_F_CIGAR flag";
    
    // Coordinates should still be approximate based on chaining
    EXPECT_GE(r->qs, 0) << "Query start should be valid";
    EXPECT_GT(r->qe, r->qs) << "Query end should be > start";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test that mapping quality is set correctly
TEST_F(MapAlignTest, MappingQuality) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    // Check mapping quality is reasonable
    for (int i = 0; i < n_regs[0]; i++) {
        EXPECT_GE(regs[0][i].mapq, 0) << "MAPQ should be non-negative";
        EXPECT_LE(regs[0][i].mapq, 60) << "MAPQ should be <= 60";
    }
    
    // For unique mapping (MT-human vs MT-orang), expect high MAPQ
    EXPECT_EQ(regs[0][0].mapq, EXPECTED_REG0_MAPQ) << "Primary alignment should have max MAPQ";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test CIGAR string content and validity
TEST_F(MapAlignTest, CIGARVerification) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    ASSERT_NE(regs[0][0].p, nullptr) << "CIGAR should be present";
    
    mm_reg1_t* r = &regs[0][0];
    mm_extra_t* p = r->p;
    
    // Verify CIGAR operations sum to correct lengths
    uint32_t qlen_from_cigar = 0;  // Query bases consumed
    uint32_t rlen_from_cigar = 0;  // Reference bases consumed
    uint32_t n_match = 0;          // Match/mismatch operations
    uint32_t n_ins = 0;            // Insertion operations  
    uint32_t n_del = 0;            // Deletion operations
    
    for (uint32_t i = 0; i < p->n_cigar; i++) {
        uint32_t op = p->cigar[i] & 0xf;      // Operation type
        uint32_t len = p->cigar[i] >> 4;      // Operation length
        
        EXPECT_GT(len, 0) << "CIGAR operation length should be > 0 at index " << i;
        
        switch (op) {
            case 0:  // M (match/mismatch)
                qlen_from_cigar += len;
                rlen_from_cigar += len;
                n_match += len;
                break;
            case 1:  // I (insertion to reference)
                qlen_from_cigar += len;
                n_ins += len;
                break;
            case 2:  // D (deletion from reference)
                rlen_from_cigar += len;
                n_del += len;
                break;
            case 3:  // N (skipped region)
                rlen_from_cigar += len;
                break;
            case 4:  // S (soft clip)
                qlen_from_cigar += len;
                break;
            case 7:  // = (sequence match)
                qlen_from_cigar += len;
                rlen_from_cigar += len;
                n_match += len;
                break;
            case 8:  // X (sequence mismatch)
                qlen_from_cigar += len;
                rlen_from_cigar += len;
                break;
            default:
                // Other operations (H, P) don't consume query/ref
                break;
        }
    }
    
    // Verify CIGAR lengths match alignment coordinates
    int32_t expected_qlen = r->qe - r->qs;
    int32_t expected_rlen = r->re - r->rs;
    
    EXPECT_EQ(qlen_from_cigar, (uint32_t)expected_qlen) 
        << "CIGAR query length should match alignment span";
    EXPECT_EQ(rlen_from_cigar, (uint32_t)expected_rlen)
        << "CIGAR reference length should match alignment span";
    
    // For MT genomes, we expect mostly matches with some indels
    EXPECT_GT(n_match, n_ins + n_del) << "Matches should dominate over indels";
    EXPECT_GT(n_match, 14000) << "Should have many matches for similar sequences";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment identity calculation
TEST_F(MapAlignTest, AlignmentIdentity) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    ASSERT_NE(regs[0][0].p, nullptr) << "CIGAR should be present";
    
    mm_reg1_t* r = &regs[0][0];
    mm_extra_t* p = r->p;
    
    // Calculate identity from block length and matching length
    int32_t blen = r->blen;  // Block length
    int32_t mlen = r->mlen;  // Matching length
    
    EXPECT_GT(blen, 0) << "Block length should be positive";
    EXPECT_GT(mlen, 0) << "Matching length should be positive";
    EXPECT_LE(mlen, blen) << "Matching length should not exceed block length";
    
    // For MT human vs orangutan (~91-93% identity), expect mlen/blen > 0.9
    double identity = (double)mlen / blen;
    EXPECT_GT(identity, 0.85) << "Identity should be high for related MT genomes";
    
    // Verify DP scores are consistent
    EXPECT_GT(p->dp_score, 0) << "DP score should be positive";
    EXPECT_GE(p->dp_max, p->dp_score) << "DP max should be >= dp_score";
    
    // n_ambi indicates ambiguous bases (Ns)
    EXPECT_LT(p->n_ambi, (uint32_t)(mlen / 10)) << "Few ambiguous bases expected";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment on reverse strand
TEST_F(MapAlignTest, ReverseStrandAlignment) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    // Create reverse complement of query
    std::string rc_seq = reverseComplement(seqs[0].seq);
    
    void* km = km_init();
    chain_read_t read = createRead("MT_orang_revcomp", rc_seq.c_str(), km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments for reverse complement";
    
    mm_reg1_t* r = &regs[0][0];
    
    // Should align on reverse strand
    EXPECT_EQ(r->rev, 1) << "Alignment should be on reverse strand";
    
    // Score should be similar to forward alignment
    EXPECT_GT(r->score, EXPECTED_REG0_SCORE - 100) << "Score should be similar to forward";
    EXPECT_LT(r->score, EXPECTED_REG0_SCORE + 100) << "Score should be similar to forward";
    
    // MAPQ should still be high for unique alignment
    EXPECT_EQ(r->mapq, EXPECTED_REG0_MAPQ) << "MAPQ should be high";
    
    // Alignment length should be similar
    int align_len = r->qe - r->qs;
    EXPECT_GT(align_len, 15000) << "Alignment should cover most of query";
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment coordinates consistency
TEST_F(MapAlignTest, CoordinateConsistency) {
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    for (int i = 0; i < n_regs[0]; i++) {
        mm_reg1_t* r = &regs[0][i];
        
        // Coordinate sanity checks
        EXPECT_GE(r->qs, 0) << "Query start >= 0 at " << i;
        EXPECT_GE(r->rs, 0) << "Reference start >= 0 at " << i;
        EXPECT_LT(r->qs, r->qe) << "Query start < end at " << i;
        EXPECT_LT(r->rs, r->re) << "Reference start < end at " << i;
        EXPECT_LE(r->qe, (int32_t)seqs[0].l_seq) << "Query end <= qlen at " << i;
        EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) << "Ref end <= rlen at " << i;
        
        // mlen and blen consistency
        EXPECT_GT(r->mlen, 0) << "mlen > 0 at " << i;
        EXPECT_GT(r->blen, 0) << "blen > 0 at " << i;
        EXPECT_LE(r->mlen, r->blen) << "mlen <= blen at " << i;
        
        // parent/id relationship
        if (r->parent == r->id) {
            // Primary alignment
            EXPECT_GE(r->mapq, 0) << "Primary should have valid mapq at " << i;
        }
    }
    
    // Cleanup
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}
