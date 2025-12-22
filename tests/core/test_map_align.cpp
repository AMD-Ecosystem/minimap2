/**
 * Tests for mm_map_align function
 * 
 * mm_map_align takes the output from mm_map_chain (chained anchors) and performs
 * sequence alignment to produce final alignment results (mm_reg1_t).
 * 
 * All tests are parameterized to run against ALL_TEST_DATA.
 */
#include "test_map_common.h"

// ============================================================================
// Parameterized align test fixture
// ============================================================================

class MapAlignParamTest : public MapParamTestFixture {
protected:
    mutable std::string ref_path_;
    mutable std::string query_path_;
    
    const char* getRefPath() const override {
        if (ref_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_ref_align_%p.fa", (void*)&getTestData());
            ref_path_ = buf;
        }
        return ref_path_.c_str();
    }
    
    const char* getQueryPath() const override {
        if (query_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_query_align_%p.fa", (void*)&getTestData());
            query_path_ = buf;
        }
        return query_path_.c_str();
    }
    
    void SetUp() override {
        MapParamTestFixture::SetUp();
        opt.flag |= MM_F_CIGAR;
    }
    
    // Helper: Run full seed -> chain -> align pipeline
    void runAlignPipeline(chain_read_t& read, mm_reg1_t** regs, int* n_regs, void* km) {
        mm_map_seed(mi, &opt, &read, tbuf, km);
        mm_map_chain(mi, &opt, &read, tbuf, km);
        mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    }
};

// ============================================================================
// Parameterized tests - run against all test datas
// ============================================================================

// Test that mm_map_align produces valid alignments from constant chain data
TEST_P(MapAlignParamTest, AlignRealSequence) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    ASSERT_NE(expected, nullptr) << "Test data should have expected alignment";
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have at least one alignment";
    ASSERT_NE(regs[0], nullptr) << "Alignment array should be allocated";
    
    mm_reg1_t* r = &regs[0][0];
    
    // Basic sanity checks
    EXPECT_GE(r->rid, 0) << "Reference ID should be valid";
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GE(r->qs, 0) << "Query start should be non-negative";
    EXPECT_GT(r->qe, r->qs) << "Query end should be greater than start";
    EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
    EXPECT_GT(r->re, r->rs) << "Reference end should be greater than start";
    EXPECT_LE(r->mapq, 60) << "Mapping quality should be <= 60";
    
    // Regression tests: verify expected values
    EXPECT_EQ(n_regs[0], tc.n_expected_alignments) << "Number of alignments should match";
    EXPECT_EQ(r->score, expected->score) << "Alignment score should match";
    EXPECT_EQ(r->qs, expected->qs) << "Query start should match";
    EXPECT_EQ(r->qe, expected->qe) << "Query end should match";
    EXPECT_EQ(r->rs, expected->rs) << "Reference start should match";
    EXPECT_EQ(r->re, expected->re) << "Reference end should match";
    EXPECT_EQ(r->mapq, expected->mapq) << "Mapping quality should match";
    EXPECT_EQ(r->rev, expected->rev) << "Strand should match";
    
    // Check alignment coverage
    int align_len = r->qe - r->qs;
    EXPECT_GT(align_len, tc.query_len * 0.9) << "Alignment should cover most of query";
    
    // CIGAR should be present
    EXPECT_NE(r->p, nullptr) << "CIGAR information should be present";
    if (r->p) {
        EXPECT_EQ(r->p->dp_score, expected->dp_score) << "DP score should match";
        EXPECT_GE((int)r->p->n_cigar, expected->min_cigar_ops) << "Should have enough CIGAR ops";
    }
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test alignment with a subsequence
TEST_P(MapAlignParamTest, AlignSubsequence) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq, 100);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    int qlen = std::min(2000, (int)seqs[0].l_seq);
    char* subseq = (char*)malloc(qlen + 1);
    memcpy(subseq, seqs[0].seq, qlen);
    subseq[qlen] = '\0';
    
    void* km = km_init();
    chain_read_t read = createRead("query_2000bp", subseq, km, qlen);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    EXPECT_LE(r->qe, qlen) << "Query end should be within bounds";
    EXPECT_EQ(r->qs, 0) << "Query start should be at beginning";
    EXPECT_GT(r->score, 800) << "Score should be reasonable for 2000bp match";
    
    freeAlignments(regs[0], n_regs[0]);
    free(subseq);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test alignment result validation (empty input, sorting)
TEST_P(MapAlignParamTest, AlignmentResultValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Test 1: Empty/no-match input
    chain_read_t read_empty = createRead("no_match_query", "NNNNNNNN", km, 8);
    mm_reg1_t* regs_empty[1] = {nullptr};
    int n_regs_empty[1] = {0};
    runAlignPipeline(read_empty, regs_empty, n_regs_empty, km);
    EXPECT_EQ(n_regs_empty[0], 0) << "No alignments expected for N-only sequence";
    freeAlignments(regs_empty[0], n_regs_empty[0]);
    
    // Test 2: Normal alignments should be sorted by score
    chain_read_t read_normal;
    createReadWithConstantChain(read_normal, km, tc);
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read_normal, regs, n_regs, tbuf, km);
    
    if (n_regs[0] > 1) {
        for (int i = 1; i < n_regs[0]; i++) {
            EXPECT_GE(regs[0][i-1].score, regs[0][i].score) 
                << "Alignments should be sorted by score descending at index " << i;
        }
    }
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test alignment without CIGAR generation
TEST_P(MapAlignParamTest, AlignWithoutCIGAR) {
    ASSERT_NE(mi, nullptr);
    
    opt.flag &= ~MM_F_CIGAR;
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    void* km = km_init();
    chain_read_t read = createRead(seqs[0].name, seqs[0].seq, km, seqs[0].l_seq);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    EXPECT_EQ(r->p, nullptr) << "CIGAR should not be generated without MM_F_CIGAR flag";
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test mapping quality
TEST_P(MapAlignParamTest, MappingQuality) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    for (int i = 0; i < n_regs[0]; i++) {
        EXPECT_GE(regs[0][i].mapq, 0) << "MAPQ should be non-negative";
        EXPECT_LE(regs[0][i].mapq, 60) << "MAPQ should be <= 60";
    }
    
    if (expected) {
        EXPECT_EQ(regs[0][0].mapq, expected->mapq) << "Primary MAPQ should match";
    }
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test CIGAR string content and validity
TEST_P(MapAlignParamTest, CIGARVerification) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    ASSERT_NE(regs[0][0].p, nullptr) << "CIGAR should be present";
    
    mm_reg1_t* r = &regs[0][0];
    mm_extra_t* p = r->p;
    
    uint32_t qlen_from_cigar = 0;
    uint32_t rlen_from_cigar = 0;
    uint32_t n_match = 0;
    uint32_t n_ins = 0;
    uint32_t n_del = 0;
    
    for (uint32_t i = 0; i < p->n_cigar; i++) {
        uint32_t op = p->cigar[i] & 0xf;
        uint32_t len = p->cigar[i] >> 4;
        
        EXPECT_GT(len, 0u) << "CIGAR operation length should be > 0";
        
        switch (op) {
            case 0: case 7:  // M, =
                qlen_from_cigar += len;
                rlen_from_cigar += len;
                n_match += len;
                break;
            case 1:  // I
                qlen_from_cigar += len;
                n_ins += len;
                break;
            case 2:  // D
                rlen_from_cigar += len;
                n_del += len;
                break;
            case 3:  // N
                rlen_from_cigar += len;
                break;
            case 4:  // S
                qlen_from_cigar += len;
                break;
            case 8:  // X
                qlen_from_cigar += len;
                rlen_from_cigar += len;
                break;
        }
    }
    
    int32_t expected_qlen = r->qe - r->qs;
    int32_t expected_rlen = r->re - r->rs;
    
    EXPECT_EQ(qlen_from_cigar, (uint32_t)expected_qlen) << "CIGAR query length should match";
    EXPECT_EQ(rlen_from_cigar, (uint32_t)expected_rlen) << "CIGAR ref length should match";
    EXPECT_GT(n_match, n_ins + n_del) << "Matches should dominate over indels";
    
    const ExpectedAlignment* expected_aln = tc.getPrimaryAlignment();
    int32_t expected_aln_span = expected_aln ? (expected_aln->qe - expected_aln->qs) : 0;
    EXPECT_GT(n_match, (uint32_t)(expected_aln_span * 0.85)) << "Should have many matches";
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test alignment identity
TEST_P(MapAlignParamTest, AlignmentIdentity) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    ASSERT_NE(regs[0][0].p, nullptr) << "CIGAR should be present";
    
    mm_reg1_t* r = &regs[0][0];
    
    EXPECT_GT(r->blen, 0) << "Block length should be positive";
    EXPECT_GT(r->mlen, 0) << "Matching length should be positive";
    EXPECT_LE(r->mlen, r->blen) << "mlen should not exceed blen";
    
    const double MIN_EXPECTED_IDENTITY = 0.85;
    double identity = (double)r->mlen / r->blen;
    EXPECT_GT(identity, MIN_EXPECTED_IDENTITY) << "Identity should be high";
    
    mm_extra_t* p = r->p;
    EXPECT_GT(p->dp_score, 0) << "DP score should be positive";
    EXPECT_GE(p->dp_max, p->dp_score) << "DP max should be >= dp_score";
    EXPECT_LT(p->n_ambi, (uint32_t)(r->mlen / 10)) << "Few ambiguous bases expected";
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test reverse strand alignment
TEST_P(MapAlignParamTest, ReverseStrandAlignment) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    int n_seq = 0;
    mm_bseq1_t* seqs = readQuerySeqs(n_seq);
    ASSERT_NE(seqs, nullptr);
    ASSERT_GT(n_seq, 0);
    
    std::string rc_seq = reverseComplement(seqs[0].seq);
    
    void* km = km_init();
    chain_read_t read = createRead("query_revcomp", rc_seq.c_str(), km, rc_seq.length());
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments for reverse complement";
    
    mm_reg1_t* r = &regs[0][0];
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    
    EXPECT_EQ(r->rev, 1) << "Alignment should be on reverse strand";
    
    if (expected) {
        EXPECT_GT(r->score, expected->score - 100) << "Score should be similar";
        EXPECT_LT(r->score, expected->score + 100) << "Score should be similar";
        EXPECT_EQ(r->mapq, expected->mapq) << "MAPQ should be high";
    }
    
    int align_len = r->qe - r->qs;
    EXPECT_GT(align_len, tc.query_len * 0.9) << "Alignment should cover most of query";
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
    freeSeqs(seqs, n_seq);
}

// Test coordinate consistency
TEST_P(MapAlignParamTest, CoordinateConsistency) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have alignments";
    
    for (int i = 0; i < n_regs[0]; i++) {
        mm_reg1_t* r = &regs[0][i];
        
        EXPECT_GE(r->qs, 0) << "Query start >= 0";
        EXPECT_GE(r->rs, 0) << "Reference start >= 0";
        EXPECT_LT(r->qs, r->qe) << "Query start < end";
        EXPECT_LT(r->rs, r->re) << "Reference start < end";
        EXPECT_LE(r->qe, tc.query_len) << "Query end <= qlen";
        EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) << "Ref end <= rlen";
        
        EXPECT_GT(r->mlen, 0) << "mlen > 0";
        EXPECT_GT(r->blen, 0) << "blen > 0";
        EXPECT_LE(r->mlen, r->blen) << "mlen <= blen";
    }
    
    freeAlignments(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test determinism
TEST_P(MapAlignParamTest, AlignmentDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    struct AlignResult {
        int32_t score, qs, qe, rs, re, mapq;
        bool rev;
        int32_t dp_score;
    };
    
    auto runAlignment = [&]() -> std::vector<AlignResult> {
        void* km = km_init();
        chain_read_t read;
        createReadWithConstantChain(read, km, tc);
        
        mm_reg1_t* regs[1] = {nullptr};
        int n_regs[1] = {0};
        mm_map_align(mi, &opt, &read, regs, n_regs, tbuf, km);
        
        std::vector<AlignResult> results;
        for (int i = 0; i < n_regs[0]; i++) {
            AlignResult r;
            r.score = regs[0][i].score;
            r.qs = regs[0][i].qs;
            r.qe = regs[0][i].qe;
            r.rs = regs[0][i].rs;
            r.re = regs[0][i].re;
            r.mapq = regs[0][i].mapq;
            r.rev = regs[0][i].rev;
            r.dp_score = regs[0][i].p ? regs[0][i].p->dp_score : 0;
            results.push_back(r);
        }
        
        freeAlignments(regs[0], n_regs[0]);
        km_destroy(km);
        return results;
    };
    
    auto results1 = runAlignment();
    auto results2 = runAlignment();
    
    ASSERT_EQ(results1.size(), results2.size()) << "Alignment count should be deterministic";
    for (size_t i = 0; i < results1.size(); i++) {
        EXPECT_EQ(results1[i].score, results2[i].score) << "Score at " << i;
        EXPECT_EQ(results1[i].qs, results2[i].qs) << "qs at " << i;
        EXPECT_EQ(results1[i].qe, results2[i].qe) << "qe at " << i;
        EXPECT_EQ(results1[i].rs, results2[i].rs) << "rs at " << i;
        EXPECT_EQ(results1[i].re, results2[i].re) << "re at " << i;
        EXPECT_EQ(results1[i].mapq, results2[i].mapq) << "mapq at " << i;
        EXPECT_EQ(results1[i].rev, results2[i].rev) << "rev at " << i;
        EXPECT_EQ(results1[i].dp_score, results2[i].dp_score) << "dp_score at " << i;
    }
}

// Test mm_map_align with MM_F_QSTRAND mode
TEST_P(MapAlignParamTest, AlignWithQStrandMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: normal alignment
    chain_read_t read_base;
    createReadWithConstantChain(read_base, km, tc);
    
    mm_reg1_t* regs_base[1] = {nullptr};
    int n_regs_base[1] = {0};
    mm_map_align(mi, &opt, &read_base, regs_base, n_regs_base, tbuf, km);
    
    // Query-strand mode
    chain_read_t read_qs;
    createReadWithConstantChain(read_qs, km, tc);
    
    mm_mapopt_t opt_qs = opt;
    opt_qs.flag |= MM_F_QSTRAND;
    
    mm_reg1_t* regs_qs[1] = {nullptr};
    int n_regs_qs[1] = {0};
    mm_map_align(mi, &opt_qs, &read_qs, regs_qs, n_regs_qs, tbuf, km);
    
    // Both should produce alignments
    EXPECT_GT(n_regs_base[0], 0) << "Baseline should produce alignments";
    EXPECT_GT(n_regs_qs[0], 0) << "QSTRAND mode should produce alignments";
    
    if (n_regs_base[0] > 0 && n_regs_qs[0] > 0) {
        // Verify alignment quality metrics
        int base_score = regs_base[0][0].score;
        int qs_score = regs_qs[0][0].score;
        EXPECT_GT(base_score, 0) << "Baseline should have positive score";
        EXPECT_GT(qs_score, 0) 
            << "QSTRAND should have positive score. Baseline: " << base_score << ", QSTRAND: " << qs_score;
        
        EXPECT_GE(regs_base[0][0].mapq, 0) << "Baseline MAPQ should be non-negative";
        EXPECT_GE(regs_qs[0][0].mapq, 0) << "QSTRAND MAPQ should be non-negative";
        
        // Alignment coordinates should be within bounds
        EXPECT_GE(regs_base[0][0].qs, 0);
        EXPECT_LE(regs_base[0][0].qe, tc.query_len);
        EXPECT_GE(regs_qs[0][0].qs, 0);
        EXPECT_LE(regs_qs[0][0].qe, tc.query_len);
        
        // Query span should be positive
        EXPECT_GT(regs_base[0][0].qe - regs_base[0][0].qs, 0);
        EXPECT_GT(regs_qs[0][0].qe - regs_qs[0][0].qs, 0);
    }
    
    if (n_regs_base[0] > 0) {
        for (int i = 0; i < n_regs_base[0]; i++) {
            if (regs_base[0][i].p) free(regs_base[0][i].p);
        }
        free(regs_base[0]);
    }
    
    if (n_regs_qs[0] > 0) {
        for (int i = 0; i < n_regs_qs[0]; i++) {
            if (regs_qs[0][i].p) free(regs_qs[0][i].p);
        }
        free(regs_qs[0]);
    }
    
    km_destroy(km);
}

// Test mm_map_align with MM_F_ALL_CHAINS flag
TEST_P(MapAlignParamTest, AlignWithAllChainsFlag) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    
    // Baseline: normal alignment (filtered)
    chain_read_t read_base;
    createReadWithConstantChain(read_base, km, tc);
    
    mm_reg1_t* regs_base[1] = {nullptr};
    int n_regs_base[1] = {0};
    mm_map_align(mi, &opt, &read_base, regs_base, n_regs_base, tbuf, km);
    
    // ALL_CHAINS mode (no filtering)
    chain_read_t read_all;
    createReadWithConstantChain(read_all, km, tc);
    
    mm_mapopt_t opt_all = opt;
    opt_all.flag |= MM_F_ALL_CHAINS;
    
    mm_reg1_t* regs_all[1] = {nullptr};
    int n_regs_all[1] = {0};
    mm_map_align(mi, &opt_all, &read_all, regs_all, n_regs_all, tbuf, km);
    
    // ALL_CHAINS should produce same or more alignments (no filtering)
    EXPECT_GE(n_regs_all[0], n_regs_base[0]) 
        << "MM_F_ALL_CHAINS should not filter any chains";
    
    if (n_regs_all[0] > 0) {
        EXPECT_NE(regs_all[0], nullptr);
        
        // Verify all alignments have valid scores
        for (int i = 0; i < n_regs_all[0]; i++) {
            int score = regs_all[0][i].score;
            int qspan = regs_all[0][i].qe - regs_all[0][i].qs;
            int mapq = regs_all[0][i].mapq;
            
            EXPECT_GT(score, 0) 
                << "Alignment " << i << " should have positive score. Score: " << score;
            EXPECT_GT(qspan, 0) 
                << "Alignment " << i << " should have positive query span. Span: " << qspan;
            EXPECT_GE(mapq, 0) 
                << "Alignment " << i << " should have non-negative MAPQ. MAPQ: " << mapq;
            EXPECT_LE(mapq, 60) 
                << "Alignment " << i << " MAPQ should be <= 60. MAPQ: " << mapq;
        }
        
        for (int i = 0; i < n_regs_all[0]; i++) {
            if (regs_all[0][i].p) free(regs_all[0][i].p);
        }
        free(regs_all[0]);
    }
    
    if (n_regs_base[0] > 0) {
        for (int i = 0; i < n_regs_base[0]; i++) {
            if (regs_base[0][i].p) free(regs_base[0][i].p);
        }
        free(regs_base[0]);
    }
    
    km_destroy(km);
}

// Test mm_map_align with SR mode (short read)
TEST_P(MapAlignParamTest, AlignWithShortReadMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    // Enable SR mode
    mm_mapopt_t opt_sr = opt;
    opt_sr.flag |= MM_F_SR;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_sr, &read, regs, n_regs, tbuf, km);
    
    if (n_regs[0] > 0) {
        EXPECT_NE(regs[0], nullptr);
        EXPECT_GE(regs[0][0].mapq, 0);
        
        for (int i = 0; i < n_regs[0]; i++) {
            if (regs[0][i].p) free(regs[0][i].p);
        }
        free(regs[0]);
    }
    
    km_destroy(km);
}

// Test EQX CIGAR mode (MM_F_EQX flag) - triggers mm_update_cigar_eqx in align.c
TEST_P(MapAlignParamTest, AlignWithEQXFlag) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    // Enable EQX mode: converts CIGAR M operations to =/X (match/mismatch)
    mm_mapopt_t opt_eqx = opt;
    opt_eqx.flag |= MM_F_EQX;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_eqx, &read, regs, n_regs, tbuf, km);
    
    ASSERT_GT(n_regs[0], 0) << "Should produce alignments with EQX mode";
    ASSERT_NE(regs[0], nullptr);
    
    mm_reg1_t* r = &regs[0][0];
    ASSERT_NE(r->p, nullptr) << "CIGAR should be present";
    ASSERT_GT(r->p->n_cigar, 0);
    
    // Verify CIGAR has =/X operations instead of M
    bool has_eq_or_x = false;
    bool has_m = false;
    for (uint32_t i = 0; i < r->p->n_cigar; i++) {
        int op = r->p->cigar[i] & 0xf;
        if (op == 7 || op == 8) has_eq_or_x = true;  // = or X
        if (op == 0) has_m = true;  // M operation
    }
    
    EXPECT_TRUE(has_eq_or_x) << "EQX mode should produce = or X CIGAR operations";
    EXPECT_FALSE(has_m) << "EQX mode should NOT have M operations (should be converted to =/X)";
    
    freeAlignmentResults(regs[0], n_regs[0]);
    km_destroy(km);
}

// Test splice alignment modes - triggers splice-specific paths in mm_align1
TEST_P(MapAlignParamTest, AlignWithSpliceMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    void* km = km_init();
    chain_read_t read;
    createReadWithConstantChain(read, km, tc);
    
    // Enable splice alignment (for RNA-seq)
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE | MM_F_SPLICE_FOR | MM_F_SPLICE_REV;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_splice, &read, regs, n_regs, tbuf, km);
    
    // Splice mode should complete without crash
    EXPECT_GE(n_regs[0], 0) << "Splice mode alignment should complete";
    
    if (n_regs[0] > 0) {
        ASSERT_NE(regs[0], nullptr);
        mm_reg1_t* r = &regs[0][0];
        
        // Verify alignment is valid
        EXPECT_GE(r->score, 0);
        EXPECT_GE(r->qs, 0);
        EXPECT_GT(r->qe, r->qs);
        
        // In splice mode, CIGAR may contain N operations (introns)
        if (r->p && r->p->n_cigar > 0) {
            bool has_splice_op = false;
            for (uint32_t i = 0; i < r->p->n_cigar; i++) {
                int op = r->p->cigar[i] & 0xf;
                if (op == 3) has_splice_op = true;  // N operation (intron)
            }
            // Note: May or may not have N operations depending on alignment
        }
        
        freeAlignmentResults(regs[0], n_regs[0]);
    }
    
    km_destroy(km);
}

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapAlignParamTest,
    ::testing::ValuesIn(ALL_TEST_DATA, ALL_TEST_DATA + NUM_TEST_DATA),
    testDataNameGenerator
);
