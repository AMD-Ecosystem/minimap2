// MIT License
//
// Copyright (c) 2023-2026 Advanced Micro Devices, Inc. All rights reserved.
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
 * GPU Alignment Unit Tests
 *
 * Tests for the GPU alignment pipeline (ksw_extd2_gpu_wrapper / ksw_extz2_gpu_wrapper).
 * Mirrors the CPU alignment tests in tests/core/test_map_align.cpp,
 * comparing GPU alignment results against CPU alignment for correctness.
 *
 * The GPU alignment is invoked through the standard mm_map_align pipeline
 * when MM_F_GPU_ALIGN is set. This test suite enables the GPU align flag
 * and validates the full seed -> chain -> align pipeline with GPU alignment.
 *
 * Exact-match tests (parameterized across all datasets):
 *   VerifyAllAlignmentsVsCpuBaseline
 *
 * Behavioral tests (single representative dataset):
 *   GpuAlignBasicsAndDeterminism, GpuAlignQualityMetrics, GpuAlignFlagVariants
 *
 * GPU chain + CPU align isolation tests (parameterized):
 *   VerifyGpuChainCpuAlignVsBaseline
 *
 * Full GPU pipeline tests (parameterized, GPU chain + GPU align):
 *   VerifyFullGpuPipelineVsCpuBaseline
 *
 * Requirements:
 * - GPU hardware (AMD ROCm) must be available
 * - Built with GPU=AMD and HAVE_GPU_ALIGNMENT
 */

#include "test_gpu_common.h"

// ============================================================================
// Parameterized tests - run against all test datasets
// ============================================================================

// Test exact GPU alignment output vs CPU baseline from test JSON.
// Uses the shared verifyAlignments() helper which checks all alignment fields
// (score, qs, qe, rs, re, mapq, rev, blen, mlen, dp_score, dp_max, n_ambi,
// n_cigar_ops), reporting up to 10 mismatches per field with a summary.
// This flags any divergence between GPU alignment and the CPU baseline -
// e.g. hg00438 datasets are known to have GPU/CPU alignment differences.
TEST_P(GpuAlignParamTest, VerifyAllAlignmentsVsCpuBaseline) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";

    if (tc.n_expected_alignments == 0) {
        GTEST_SKIP() << "Test data has no expected alignments";
    }

    // Run full seed -> chain -> align pipeline with GPU alignment
    ScopedMemPool km;
    const mm_bseq1_t& seq = getPrimaryQuery();
    chain_read_t read = createReadFromSeq(km, seq);

    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    runAlignPipeline(read, regs, n_regs, km);

    verifyAlignments(regs[0], n_regs[0], tc, "GPU align vs CPU baseline");

    freeAlignmentResults(regs[0], n_regs[0]);
}

// VerifyAllAlignmentsVsCpuBaseline requires an alignment baseline to diff
// against, so only instantiate the suite for datasets that have one.
INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    GpuAlignParamTest,
    ::testing::ValuesIn(getTestDataWithAlignments()),
    testDataNameGenerator
);

// ============================================================================
// Behavioral tests - single representative dataset
// ============================================================================

// Combines: GpuAlignSubsequence + GpuAlignEmptyInput + GpuAlignResultSorting +
//           GpuAlignCoordinateConsistency + GpuAlignDeterminism
TEST_F(GpuAlignBehavioralTest, GpuAlignBasicsAndDeterminism) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);

    // --- Subsequence alignment (first 2000bp) ---
    {
        const mm_bseq1_t& seq = getPrimaryQuery();
        int qlen = std::min(2000, seq.l_seq);
        if (qlen >= 100) {
            std::vector<char> subseq(seq.seq, seq.seq + qlen);
            subseq.push_back('\0');

            ScopedMemPool km;
            chain_read_t read = createRead("gpu_query_2000bp", subseq.data(), km, qlen);

            mm_reg1_t* regs[1] = {nullptr};
            int n_regs[1] = {0};
            runAlignPipeline(read, regs, n_regs, km);

            if (n_regs[0] > 0) {
                EXPECT_GT(regs[0][0].score, 0) << "GPU should have positive score";
                EXPECT_LE(regs[0][0].qe, qlen) << "Query end should be within bounds";
            }
            freeAlignmentResults(regs[0], n_regs[0]);
        }
    }

    // --- Empty input ---
    {
        ScopedMemPool km;
        chain_read_t read = createRead("no_match_query", "NNNNNNNN", km, 8);

        mm_reg1_t* regs[1] = {nullptr};
        int n_regs[1] = {0};
        runAlignPipeline(read, regs, n_regs, km);

        EXPECT_EQ(n_regs[0], 0) << "No alignments expected for N-only sequence";
        freeAlignmentResults(regs[0], n_regs[0]);
    }

    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0)
        GTEST_SKIP() << "No chains/anchors for behavioral tests";

    // --- Sorting check (alignments sorted by score descending) ---
    {
        auto res = runConstantChainAlign();
        if (res->n_regs > 1) {
            for (int i = 1; i < res->n_regs; i++) {
                EXPECT_GE(res->regs[i - 1].score, res->regs[i].score)
                    << "GPU alignments should be sorted by score descending at index " << i;
            }
        }
        freeAlignmentResults(res->regs, res->n_regs);
    }

    // --- Coordinate consistency ---
    {
        auto res = runConstantChainAlign();
        for (int i = 0; i < res->n_regs; i++) {
            mm_reg1_t* r = &res->regs[i];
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
        freeAlignmentResults(res->regs, res->n_regs);
    }

    // --- Determinism ---
    {
        struct AlignResult {
            int32_t score, qs, qe, rs, re, mapq;
            bool rev;
            int32_t dp_score;
        };

        auto runAlignment = [&]() -> std::vector<AlignResult> {
            auto res = runConstantChainAlign();
            std::vector<AlignResult> results;
            for (int i = 0; i < res->n_regs; i++) {
                AlignResult ar;
                ar.score = res->regs[i].score;
                ar.qs = res->regs[i].qs;
                ar.qe = res->regs[i].qe;
                ar.rs = res->regs[i].rs;
                ar.re = res->regs[i].re;
                ar.mapq = res->regs[i].mapq;
                ar.rev = res->regs[i].rev;
                ar.dp_score = res->regs[i].p ? res->regs[i].p->dp_score : 0;
                results.push_back(ar);
            }
            freeAlignmentResults(res->regs, res->n_regs);
            return results;
        };

        auto r1 = runAlignment();
        if (!r1.empty()) {
            auto r2 = runAlignment();
            ASSERT_EQ(r1.size(), r2.size()) << "GPU alignment count should be deterministic";
            for (size_t i = 0; i < r1.size(); i++) {
                EXPECT_EQ(r1[i].score, r2[i].score) << "Score at " << i;
                EXPECT_EQ(r1[i].qs, r2[i].qs) << "qs at " << i;
                EXPECT_EQ(r1[i].qe, r2[i].qe) << "qe at " << i;
                EXPECT_EQ(r1[i].rs, r2[i].rs) << "rs at " << i;
                EXPECT_EQ(r1[i].re, r2[i].re) << "re at " << i;
                EXPECT_EQ(r1[i].mapq, r2[i].mapq) << "mapq at " << i;
                EXPECT_EQ(r1[i].rev, r2[i].rev) << "rev at " << i;
                EXPECT_EQ(r1[i].dp_score, r2[i].dp_score) << "dp_score at " << i;
            }
        }
    }
}

// Combines: GpuAlignMappingQuality + GpuAlignCIGARVerification
TEST_F(GpuAlignBehavioralTest, GpuAlignQualityMetrics) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);

    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0)
        GTEST_SKIP() << "No chains/anchors";

    // --- MAPQ validation ---
    {
        auto res = runConstantChainAlign();
        if (res->n_regs > 0) {
            validateMappingQuality(res->regs, res->n_regs, " (GPU alignment)");
        }
        freeAlignmentResults(res->regs, res->n_regs);
    }

    // --- CIGAR verification ---
    {
        auto res = runConstantChainAlign();
        if (res->n_regs > 0 && res->regs[0].p) {
            mm_reg1_t* r = &res->regs[0];
            CigarStats stats = validateCigar(r);
            EXPECT_TRUE(stats.valid) << "GPU CIGAR should contain only valid operations";

            int32_t expected_qlen = r->qe - r->qs;
            int32_t expected_rlen = r->re - r->rs;

            EXPECT_EQ(stats.qlen, (uint32_t)expected_qlen)
                << "GPU CIGAR query length should match alignment coordinates";
            EXPECT_EQ(stats.rlen, (uint32_t)expected_rlen)
                << "GPU CIGAR ref length should match alignment coordinates";
            EXPECT_GT(stats.n_match, stats.n_ins + stats.n_del)
                << "Matches should dominate over indels in GPU alignment";
        }
        freeAlignmentResults(res->regs, res->n_regs);
    }
}

// Combines: GpuAlignWithoutCIGAR + GpuAlignWithEQXFlag
TEST_F(GpuAlignBehavioralTest, GpuAlignFlagVariants) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr);

    if (tc.n_expected_chains == 0 || tc.n_expected_anchors == 0)
        GTEST_SKIP() << "No chains/anchors";

    // --- No CIGAR (alignment without CIGAR generation) ---
    {
        mm_mapopt_t opt_no_cigar = opt;
        opt_no_cigar.flag &= ~MM_F_CIGAR;

        const mm_bseq1_t& seq = getPrimaryQuery();
        ScopedMemPool km;
        chain_read_t read = createRead(seq.name, seq.seq, km, seq.l_seq);

        mm_reg1_t* regs[1] = {nullptr};
        int n_regs[1] = {0};
        mm_map_seed(mi, &opt_no_cigar, &read, &tbuf->timers.seed, km);
        mm_map_chain(mi, &opt_no_cigar, &read, &tbuf->timers.chain, km);
        mm_map_align(mi, &opt_no_cigar, &read, regs, n_regs, &tbuf->timers.align, km);

        if (n_regs[0] > 0) {
            EXPECT_GT(regs[0][0].score, 0) << "GPU should have positive score without CIGAR";
            EXPECT_EQ(regs[0][0].p, nullptr)
                << "CIGAR should not be generated without MM_F_CIGAR flag";
        }
        freeAlignmentResults(regs[0], n_regs[0]);
    }

    // --- EQX CIGAR mode ---
    {
        ScopedMemPool km;
        chain_read_t read;
        createReadWithConstantChain(read, km, tc, getPrimaryQuery());

        if (read.n > 0) {
            mm_mapopt_t opt_eqx = opt;
            opt_eqx.flag |= MM_F_EQX;

            mm_reg1_t* regs[1] = {nullptr};
            int n_regs[1] = {0};
            mm_map_align(mi, &opt_eqx, &read, regs, n_regs, &tbuf->timers.align, km);

            if (n_regs[0] > 0) {
                mm_reg1_t* r = &regs[0][0];
                if (r->p && r->p->n_cigar > 0) {
                    bool has_eq_or_x = false;
                    bool has_m = false;
                    for (uint32_t i = 0; i < r->p->n_cigar; i++) {
                        int op = r->p->cigar[i] & 0xf;
                        if (op == 7 || op == 8) has_eq_or_x = true;  // = or X
                        if (op == 0) has_m = true;                   // M
                    }
                    EXPECT_TRUE(has_eq_or_x) << "GPU EQX mode should produce = or X CIGAR operations";
                    EXPECT_FALSE(has_m) << "GPU EQX mode should NOT have M operations";
                }
            }
            freeAlignmentResults(regs[0], n_regs[0]);
        }
    }
}

// ============================================================================
// GPU Chain + CPU Align Pipeline Tests (parameterized)
// ============================================================================

// Test GPU chain + CPU align vs CPU baseline.
// Isolates GPU chaining's effect on downstream alignment. When
// VerifyFullGpuPipelineVsCpuBaseline fails, comparing with this test
// reveals whether the divergence comes from GPU chaining or GPU alignment.
// Pipeline: seed(CPU) -> chain(GPU) -> align(CPU).
TEST_P(GpuChainCpuAlignParamTest, VerifyGpuChainCpuAlignVsBaseline) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";

    if (tc.n_expected_alignments == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no expected alignments or anchors";
    }

    // Step 1: Seed (CPU)
    ScopedMemPool km;
    const mm_bseq1_t& seq = getPrimaryQuery();
    chain_read_t read = createReadFromSeq(km, seq);
    mm_map_seed(mi, &opt, &read, &tbuf->timers.seed, km);

    if (read.n < GpuEnvironment::s_min_n) {
        GTEST_SKIP() << "Too few anchors (" << read.n << ") for GPU chaining (min: " << GpuEnvironment::s_min_n << ")";
    }

    // Step 2: Chain (GPU)
    runGpuChaining(mi, &opt, &read, 1, km);

    // Step 3: Align (CPU) - MM_F_GPU_ALIGN is NOT set
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers.align, km);

    verifyAlignments(regs[0], n_regs[0], tc, "GPU chain + CPU align vs baseline");

    freeAlignmentResults(regs[0], n_regs[0]);
}

// GPU chain + CPU align needs both expected anchors (to seed through the GPU
// chaining path) and expected alignments (as the final baseline).
INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    GpuChainCpuAlignParamTest,
    ::testing::ValuesIn(getTestDataWithAlignmentsAndAnchors()),
    testDataNameGenerator
);

// ============================================================================
// Combined GPU Chain + GPU Align Pipeline Tests (parameterized)
// ============================================================================

// Test full GPU pipeline (GPU chain + GPU align) vs CPU baseline.
// This reproduces exactly what --gpu-chain --gpu-align does and compares
// the alignment output against the CPU baseline from the test JSON.
// Uses verifyAlignments() to flag any divergence - e.g. hg00438 datasets
// are known to produce GPU/CPU differences that will be reported here.
TEST_P(GpuFullPipelineParamTest, VerifyFullGpuPipelineVsCpuBaseline) {
    const MappingTestData& tc = getTestData();
    ASSERT_NE(mi, nullptr) << "Index should be loaded";

    if (tc.n_expected_alignments == 0 || tc.n_expected_anchors == 0) {
        GTEST_SKIP() << "Test data has no expected alignments or anchors";
    }

    // Step 1: Seed (CPU)
    ScopedMemPool km;
    const mm_bseq1_t& seq = getPrimaryQuery();
    chain_read_t read = createReadFromSeq(km, seq);
    mm_map_seed(mi, &opt, &read, &tbuf->timers.seed, km);

    if (read.n < GpuEnvironment::s_min_n) {
        GTEST_SKIP() << "Too few anchors (" << read.n << ") for GPU chaining (min: " << GpuEnvironment::s_min_n << ")";
    }

    // Step 2: Chain (GPU)
    runGpuChaining(mi, &opt, &read, 1, km);

    // Step 3: Align (GPU) - MM_F_GPU_ALIGN is already set in SetUp
    mm_reg1_t* regs[1] = {nullptr};
    int n_regs[1] = {0};
    mm_map_align(mi, &opt, &read, regs, n_regs, &tbuf->timers.align, km);

    verifyAlignments(regs[0], n_regs[0], tc, "Full GPU pipeline vs CPU baseline");

    freeAlignmentResults(regs[0], n_regs[0]);
}

// Full GPU pipeline requires the same anchors + alignments baseline as the
// GPU chain + CPU align pipeline above.
INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    GpuFullPipelineParamTest,
    ::testing::ValuesIn(getTestDataWithAlignmentsAndAnchors()),
    testDataNameGenerator
);
