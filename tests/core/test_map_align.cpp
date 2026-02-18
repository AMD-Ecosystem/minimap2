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
 * Tests for mm_map_align function
 * 
 * mm_map_align takes the output from mm_map_chain (chained anchors) and performs
 * sequence alignment to produce final alignment results (mm_reg1_t).
 * 
 * Validation performed:
 * - Alignment coordinate bounds (qs, qe, rs, re within valid ranges)
 * - Reference ID validity (rid < n_seq, re <= reference length)
 * - CIGAR string validity and consistency
 * - Query/reference span ratio (within reasonable bounds)
 * - Mapping quality range (0-60)
 * - Alignment score positivity
 * 
 * All tests are parameterized to run against getAllTestData().
 */
#include "test_map_common.h"

// ============================================================================
// Parameterized align test fixture
// ============================================================================

class MapAlignParamTest : public MapParamTestFixture {
protected:
    void SetUp() override {
        MapParamTestFixture::SetUp();
        opt.flag |= MM_F_CIGAR;
    }
    
    // Helper: Run full seed -> chain -> align pipeline
    void runAlignPipeline(chain_read_t& read, mm_reg1_t** regs, int* n_regs, void* km) {
        mm_map_seed(mi, &opt, &read, &tbuf->timers[MM_TIME_SEED], km);
        mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
        mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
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
    if (expected == nullptr || tc.n_expected_alignments == 0) {
        GTEST_SKIP() << "Test data has no expected alignment values";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    const mm_bseq1_t& seq = getPrimaryQuery();
    createReadWithConstantChain(read, km, tc, seq);
    
    // Skip if no anchors available for alignment
    if (read.n == 0) {
        GTEST_SKIP() << "Test data has no anchors to create alignment from";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    ASSERT_GT(n_regs[0], 0) << "Should have at least one alignment";
    ASSERT_NE(regs[0], nullptr) << "Alignment array should be allocated";
    
    mm_reg1_t* r = &regs[0][0];
    
    // Basic sanity checks (always verify these)
    EXPECT_GE(r->rid, 0) << "Reference ID should be valid";
    EXPECT_LT(r->rid, mi->n_seq) << "Reference ID should be within index range";
    EXPECT_GT(r->score, 0) << "Alignment score should be positive";
    EXPECT_GE(r->qs, 0) << "Query start should be non-negative";
    EXPECT_GT(r->qe, r->qs) << "Query end should be greater than start";
    EXPECT_LE(r->qe, seq.l_seq) << "Query end should not exceed query length";
    EXPECT_GE(r->rs, 0) << "Reference start should be non-negative";
    EXPECT_GT(r->re, r->rs) << "Reference end should be greater than start";
    EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) << "Reference end should not exceed ref length";
    EXPECT_LE(r->mapq, 60) << "Mapping quality should be <= 60";
    
    // Validate alignment spans are consistent
    int32_t query_span = r->qe - r->qs;
    int32_t ref_span = r->re - r->rs;
    EXPECT_GT(query_span, 0) << "Query span should be positive";
    EXPECT_GT(ref_span, 0) << "Reference span should be positive";
    
    // For most alignments, spans should be within reasonable ratio (unless spliced)
    if (!(opt.flag & MM_F_SPLICE)) {
        double span_ratio = (double)query_span / ref_span;
        EXPECT_GT(span_ratio, 0.5) << "Query/ref span ratio should be reasonable (not too small)";
        EXPECT_LT(span_ratio, 2.0) << "Query/ref span ratio should be reasonable (not too large)";
    }
    
    // Check alignment count
    EXPECT_EQ(n_regs[0], tc.n_expected_alignments) << "Number of alignments should match";
    
    // Check alignment coverage
    int align_len = r->qe - r->qs;
    EXPECT_GT(align_len, getQueryLen() * 0.9) << "Alignment should cover most of query";
    
    // CIGAR should be present
    EXPECT_NE(r->p, nullptr) << "CIGAR information should be present";
    if (r->p) {
        // Only check expected values when they're populated (dp_score > 0 indicates validated data)
        if (expected->dp_score > 0) {
            EXPECT_EQ(r->p->dp_score, expected->dp_score) << "DP score should match";
            EXPECT_GE((int)r->p->n_cigar, expected->min_cigar_ops) << "Should have enough CIGAR ops";
        }
    }
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test alignment with a subsequence
TEST_P(MapAlignParamTest, AlignSubsequence) {
    ASSERT_NE(mi, nullptr);
    ASSERT_GT(getNumQuerySeqs(), 0) << "Should have loaded query sequences";
    
    // Use first 2000 bp of cached query sequence
    const mm_bseq1_t& seq = getPrimaryQuery();
    int qlen = std::min(2000, seq.l_seq);
    
    // Skip if query is too short for meaningful alignment
    if (qlen < 100) {
        GTEST_SKIP() << "Query sequence too short for subsequence test";
    }
    
    char* subseq = (char*)malloc(qlen + 1);
    memcpy(subseq, seq.seq, qlen);
    subseq[qlen] = '\0';
    
    ScopedMemPool km;
    chain_read_t read = createRead("query_2000bp", subseq, km, qlen);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Some test data may not produce alignments for subsequences
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced for subsequence";
    }
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    EXPECT_LE(r->qe, qlen) << "Query end should be within bounds";
    
    freeAlignmentResults(regs[0], n_regs[0]);
    free(subseq);
}

// Test alignment result validation (empty input, sorting)
TEST_P(MapAlignParamTest, AlignmentResultValidation) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    ScopedMemPool km;
    
    // Test 1: Empty/no-match input
    chain_read_t read_empty = createRead("no_match_query", "NNNNNNNN", km, 8);
    mm_reg1_t* regs_empty[1] = {nullptr};
    int n_regs_empty[1] = {0};
    runAlignPipeline(read_empty, regs_empty, n_regs_empty, km);
    EXPECT_EQ(n_regs_empty[0], 0) << "No alignments expected for N-only sequence";
    freeAlignmentResults(regs_empty[0], n_regs_empty[0]);
    
    // Test 2: Normal alignments should be sorted by score
    // Skip if no expected chains (can't create meaningful read)
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for alignment validation";
    }
    
    chain_read_t read_normal;
    createReadWithConstantChain(read_normal, km, tc, getPrimaryQuery());
    
    // Skip if no anchors in read
    if (read_normal.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read_normal, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] > 1) {
        for (int i = 1; i < n_regs[0]; i++) {
            EXPECT_GE(regs[0][i-1].score, regs[0][i].score) 
                << "Alignments should be sorted by score descending at index " << i;
        }
    }
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test alignment without CIGAR generation
TEST_P(MapAlignParamTest, AlignWithoutCIGAR) {
    ASSERT_NE(mi, nullptr);
    ASSERT_GT(getNumQuerySeqs(), 0) << "Should have loaded query sequences";
    
    opt.flag &= ~MM_F_CIGAR;
    
    // Use cached query sequence
    const mm_bseq1_t& seq = getPrimaryQuery();
    
    ScopedMemPool km;
    chain_read_t read = createRead(seq.name, seq.seq, km, seq.l_seq);
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced - skipping CIGAR test";
    }
    
    mm_reg1_t* r = &regs[0][0];
    EXPECT_GT(r->score, 0) << "Should have positive score";
    EXPECT_EQ(r->p, nullptr) << "CIGAR should not be generated without MM_F_CIGAR flag";
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test mapping quality
TEST_P(MapAlignParamTest, MappingQuality) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for mapping quality test";
    }
    
    const ExpectedAlignment* expected = tc.getPrimaryAlignment();
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced";
    }
    
    validateMappingQuality(regs[0], n_regs[0]);
    
    if (expected && expected->dp_score > 0) {
        EXPECT_EQ(regs[0][0].mapq, expected->mapq) << "Primary MAPQ should match";
    }
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test CIGAR string content and validity
TEST_P(MapAlignParamTest, CIGARVerification) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for CIGAR verification";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced";
    }
    
    if (regs[0][0].p == nullptr) {
        freeAlignmentResults(regs[0], n_regs[0]);
        GTEST_SKIP() << "No CIGAR in alignment result";
    }
    
    mm_reg1_t* r = &regs[0][0];
    
    // Use the validateCigar helper
    CigarStats stats = validateCigar(r);
    EXPECT_TRUE(stats.valid) << "CIGAR should contain only valid operations";
    
    int32_t expected_qlen = r->qe - r->qs;
    int32_t expected_rlen = r->re - r->rs;
    
    EXPECT_EQ(stats.qlen, (uint32_t)expected_qlen) << "CIGAR query length should match";
    EXPECT_EQ(stats.rlen, (uint32_t)expected_rlen) << "CIGAR ref length should match";
    EXPECT_GT(stats.n_match, stats.n_ins + stats.n_del) << "Matches should dominate over indels";
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test alignment identity
TEST_P(MapAlignParamTest, AlignmentIdentity) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for alignment identity test";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced";
    }
    
    if (regs[0][0].p == nullptr) {
        freeAlignmentResults(regs[0], n_regs[0]);
        GTEST_SKIP() << "No CIGAR in alignment result";
    }
    
    mm_reg1_t* r = &regs[0][0];
    
    EXPECT_GT(r->blen, 0) << "Block length should be positive";
    EXPECT_GT(r->mlen, 0) << "Matching length should be positive";
    EXPECT_LE(r->mlen, r->blen) << "mlen should not exceed blen";
    
    // Use a reasonable minimum identity threshold (some test data may have lower identity)
    const double MIN_EXPECTED_IDENTITY = 0.80;
    double identity = (double)r->mlen / r->blen;
    EXPECT_GT(identity, MIN_EXPECTED_IDENTITY) << "Identity should be reasonable";
    
    mm_extra_t* p = r->p;
    EXPECT_GT(p->dp_score, 0) << "DP score should be positive";
    EXPECT_GE(p->dp_max, p->dp_score) << "DP max should be >= dp_score";
    EXPECT_LT(p->n_ambi, (uint32_t)(r->mlen / 10)) << "Few ambiguous bases expected";
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test reverse strand alignment
TEST_P(MapAlignParamTest, ReverseStrandAlignment) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    ASSERT_GT(getNumQuerySeqs(), 0) << "Should have loaded query sequences";
    
    // Create reverse complement of cached query sequence
    const mm_bseq1_t& seq = getPrimaryQuery();
    std::string rc_seq = reverseComplement(seq.seq);
    
    ScopedMemPool km;
    chain_read_t read = createRead("query_revcomp", rc_seq.c_str(), km, rc_seq.length());
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);
    
    // Some test data may not produce reverse complement alignments
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments for reverse complement query";
    }
    
    mm_reg1_t* r = &regs[0][0];
    
    // Check alignment properties (rev strand may or may not be primary)
    EXPECT_GT(r->score, 0) << "Score should be positive";
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test coordinate consistency
TEST_P(MapAlignParamTest, CoordinateConsistency) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for coordinate consistency test";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced";
    }
    
    for (int i = 0; i < n_regs[0]; i++) {
        mm_reg1_t* r = &regs[0][i];
        
        EXPECT_GE(r->qs, 0) << "Query start >= 0";
        EXPECT_GE(r->rs, 0) << "Reference start >= 0";
        EXPECT_LT(r->qs, r->qe) << "Query start < end";
        EXPECT_LT(r->rs, r->re) << "Reference start < end";
        EXPECT_LE(r->qe, getQueryLen()) << "Query end <= qlen";
        EXPECT_LE(r->re, (int32_t)mi->seq[r->rid].len) << "Ref end <= rlen";
        
        EXPECT_GT(r->mlen, 0) << "mlen > 0";
        EXPECT_GT(r->blen, 0) << "blen > 0";
        EXPECT_LE(r->mlen, r->blen) << "mlen <= blen";
    }
    
    freeAlignmentResults(regs[0], n_regs[0]);
}

// Test determinism
TEST_P(MapAlignParamTest, AlignmentDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for determinism test";
    }
    
    struct AlignResult {
        int32_t score, qs, qe, rs, re, mapq;
        bool rev;
        int32_t dp_score;
    };
    
    auto runAlignment = [&]() -> std::vector<AlignResult> {
        ScopedMemPool km;
        chain_read_t read;
        createReadWithConstantChain(read, km, tc, getPrimaryQuery());
        
        std::vector<AlignResult> results;
        if (read.n == 0) return results;  // No anchors
        
        mm_reg1_t* regs[1] = {nullptr};
        int n_regs[1] = {0};
        mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
        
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
        
        freeAlignmentResults(regs[0], n_regs[0]);
        return results;
    };
    
    auto results1 = runAlignment();
    
    // Skip if first run produced no results
    if (results1.empty()) {
        GTEST_SKIP() << "No alignments produced for determinism test";
    }
    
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
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for QSTRAND test";
    }
    
    ScopedMemPool km;
    
    // Baseline: normal alignment
    chain_read_t read_base;
    createReadWithConstantChain(read_base, km, tc, getPrimaryQuery());
    
    if (read_base.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs_base[1] = {nullptr};
    int n_regs_base[1] = {0};
    mm_map_align(mi, &opt, &read_base, regs_base, n_regs_base, &tbuf->timers[MM_TIME_ALIGN], km);
    
    // Query-strand mode
    chain_read_t read_qs;
    createReadWithConstantChain(read_qs, km, tc, getPrimaryQuery());
    
    mm_mapopt_t opt_qs = opt;
    opt_qs.flag |= MM_F_QSTRAND;
    
    mm_reg1_t* regs_qs[1] = {nullptr};
    int n_regs_qs[1] = {0};
    mm_map_align(mi, &opt_qs, &read_qs, regs_qs, n_regs_qs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    // Both should produce alignments (or skip if baseline doesn't)
    if (n_regs_base[0] == 0) {
        freeAlignmentResults(regs_base[0], n_regs_base[0]);
        freeAlignmentResults(regs_qs[0], n_regs_qs[0]);
        GTEST_SKIP() << "Baseline produced no alignments";
    }
    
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
        EXPECT_LE(regs_base[0][0].qe, getQueryLen());
        EXPECT_GE(regs_qs[0][0].qs, 0);
        EXPECT_LE(regs_qs[0][0].qe, getQueryLen());
        
        // Query span should be positive
        EXPECT_GT(regs_base[0][0].qe - regs_base[0][0].qs, 0);
        EXPECT_GT(regs_qs[0][0].qe - regs_qs[0][0].qs, 0);
    }
    
    freeAlignmentResults(regs_base[0], n_regs_base[0]);
    freeAlignmentResults(regs_qs[0], n_regs_qs[0]);
}

// Test mm_map_align with MM_F_ALL_CHAINS flag
TEST_P(MapAlignParamTest, AlignWithAllChainsFlag) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for ALL_CHAINS test";
    }
    
    ScopedMemPool km;
    
    // Baseline: normal alignment (filtered)
    chain_read_t read_base;
    createReadWithConstantChain(read_base, km, tc, getPrimaryQuery());
    
    if (read_base.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    mm_reg1_t* regs_base[1] = {nullptr};
    int n_regs_base[1] = {0};
    mm_map_align(mi, &opt, &read_base, regs_base, n_regs_base, &tbuf->timers[MM_TIME_ALIGN], km);
    
    // ALL_CHAINS mode (no filtering)
    chain_read_t read_all;
    createReadWithConstantChain(read_all, km, tc, getPrimaryQuery());
    
    mm_mapopt_t opt_all = opt;
    opt_all.flag |= MM_F_ALL_CHAINS;
    
    mm_reg1_t* regs_all[1] = {nullptr};
    int n_regs_all[1] = {0};
    mm_map_align(mi, &opt_all, &read_all, regs_all, n_regs_all, &tbuf->timers[MM_TIME_ALIGN], km);
    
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
    }
    
    freeAlignmentResults(regs_all[0], n_regs_all[0]);
    freeAlignmentResults(regs_base[0], n_regs_base[0]);
}

// Test mm_map_align with SR mode (short read)
TEST_P(MapAlignParamTest, AlignWithShortReadMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for SR mode test";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    // Enable SR mode
    mm_mapopt_t opt_sr = opt;
    opt_sr.flag |= MM_F_SR;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_sr, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] > 0) {
        EXPECT_NE(regs[0], nullptr);
        EXPECT_GE(regs[0][0].mapq, 0);
        
        freeAlignmentResults(regs[0], n_regs[0]);
    }
}

// Test EQX CIGAR mode (MM_F_EQX flag) - triggers mm_update_cigar_eqx in align.c
TEST_P(MapAlignParamTest, AlignWithEQXFlag) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for EQX test";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    // Enable EQX mode: converts CIGAR M operations to =/X (match/mismatch)
    mm_mapopt_t opt_eqx = opt;
    opt_eqx.flag |= MM_F_EQX;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_eqx, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    if (n_regs[0] == 0) {
        GTEST_SKIP() << "No alignments produced for EQX test";
    }
    
    ASSERT_NE(regs[0], nullptr);
    
    mm_reg1_t* r = &regs[0][0];
    if (r->p == nullptr || r->p->n_cigar == 0) {
        freeAlignmentResults(regs[0], n_regs[0]);
        GTEST_SKIP() << "No CIGAR in alignment result";
    }
    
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
}

// Test splice alignment modes - triggers splice-specific paths in mm_align1
TEST_P(MapAlignParamTest, AlignWithSpliceMode) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);
    
    // Skip if no expected chains/anchors
    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no chains/anchors for splice mode test";
    }
    
    ScopedMemPool km;
    chain_read_t read;
    createReadWithConstantChain(read, km, tc, getPrimaryQuery());
    
    if (read.n == 0) {
        GTEST_SKIP() << "Created read has no anchors";
    }
    
    // Enable splice alignment (for RNA-seq)
    mm_mapopt_t opt_splice = opt;
    opt_splice.flag |= MM_F_SPLICE | MM_F_SPLICE_FOR | MM_F_SPLICE_REV;
    
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt_splice, &read, regs, n_regs, &tbuf->timers[MM_TIME_ALIGN], km);
    
    // Splice mode should complete without crash
    EXPECT_GE(n_regs[0], 0) << "Splice mode alignment should complete";
    
    if (n_regs[0] > 0) {
        ASSERT_NE(regs[0], nullptr);
        mm_reg1_t* r = &regs[0][0];
        
        // Verify alignment is valid
        EXPECT_GE(r->score, 0);
        EXPECT_GE(r->qs, 0);
        EXPECT_GT(r->qe, r->qs);
        
        freeAlignmentResults(regs[0], n_regs[0]);
    }
}

// ============================================================================
// Instantiate parameterized tests for all test datas
// ============================================================================

INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapAlignParamTest,
    ::testing::ValuesIn(getAllTestData()),
    testDataNameGenerator
);
