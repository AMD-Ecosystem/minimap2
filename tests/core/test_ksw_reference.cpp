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

/*
 * The SSE KSW2 kernels against a textbook DP (test_ksw_reference.h): exact
 * scores and optimal CIGARs when unbanded, and consistent results when banded.
 */

#include "align_internal.h"
#include "test_ksw_reference.h"
#include <gtest/gtest.h>
#include <cstdlib>

namespace
{

struct KernelCase {
	const char* name;
	bool dual; // extd2 (two gap models) vs extz2 (one)
	bool generic_sc; // transition-aware matrix
};

const KernelCase kKernels[] = {
    {"extd2", true, false},
    {"extd2_generic_sc", true, true},
    {"extz2", false, false},
    {"extz2_generic_sc", false, true},
};

struct KernelSetup {
	ksw_ref::Scoring sc;
	int flag;
};

KernelSetup makeRun(const KernelCase& k)
{
	KernelSetup r;
	if (k.generic_sc)
		ksw_gen_ts_mat(5, r.sc.mat, 2, 4, 2, 1);
	else
		ksw_gen_simple_mat(5, r.sc.mat, 2, 4, 1);
	r.sc.q = 4, r.sc.e = 2;
	r.sc.q2 = k.dual ? 24 : 4, r.sc.e2 = k.dual ? 1 : 2;
	r.flag = k.generic_sc ? KSW_EZ_GENERIC_SC : 0;
	return r;
}

ksw_extz_t runSse(const KernelCase& k, const KernelSetup& run, const std::vector<uint8_t>& q, const std::vector<uint8_t>& t,
    int w, int zdrop, int end_bonus, int flag)
{
	ksw_extz_t ez;
	memset(&ez, 0, sizeof(ez));
	const ksw_ref::Scoring& sc = run.sc;
	if (k.dual)
		ksw_extd2_sse(0, (int)q.size(), q.data(), (int)t.size(), t.data(), 5, sc.mat, sc.q, sc.e, sc.q2, sc.e2, w, zdrop,
		    end_bonus, flag | run.flag, &ez);
	else
		ksw_extz2_sse(0, (int)q.size(), q.data(), (int)t.size(), t.data(), 5, sc.mat, sc.q, sc.e, w, zdrop, end_bonus,
		    flag | run.flag, &ez);
	return ez;
}

struct Pair {
	std::vector<uint8_t> q, t;
	std::string label;
};

std::vector<Pair> makePairs(uint32_t seed)
{
	std::mt19937 rng(seed);
	std::vector<Pair> out;
	for (int len : {1, 2, 7, 16, 17, 31, 64, 100, 257}) {
		for (double div : {0.0, 0.05, 0.15, 0.4}) {
			Pair p;
			p.t = ksw_ref::randomSeq(rng, len + (int)(rng() % 8), 0.01);
			p.q = ksw_ref::mutate(rng, std::vector<uint8_t>(p.t.begin(), p.t.begin() + len), div);
			p.label = "len=" + std::to_string(len) + " div=" + std::to_string(div);
			out.push_back(std::move(p));
		}
		Pair u;
		u.t = ksw_ref::randomSeq(rng, len, 0.0), u.q = ksw_ref::randomSeq(rng, len + 3, 0.0);
		u.label = "unrelated len=" + std::to_string(len);
		out.push_back(std::move(u));
	}
	return out;
}

class KswReferenceTest : public ::testing::TestWithParam<KernelCase>
{
};

TEST_P(KswReferenceTest, GlobalAlignmentIsOptimal)
{
	const KernelSetup run = makeRun(GetParam());
	for (const Pair& p : makePairs(11)) {
		const ksw_ref::Result ref = ksw_ref::align(p.q, p.t, run.sc);
		for (int flag : {0, KSW_EZ_RIGHT}) {
			ksw_extz_t ez = runSse(GetParam(), run, p.q, p.t, -1, -1, -1, flag);
			EXPECT_EQ(ksw_ref::compare(ez, ref, p.q, p.t, run.sc, false, -1), "") << p.label << " flag=" << flag;
			free(ez.cigar);
		}
	}
}

TEST_P(KswReferenceTest, ExtensionFindsTrueMaximum)
{
	const KernelSetup run = makeRun(GetParam());
	for (const Pair& p : makePairs(12)) {
		const ksw_ref::Result ref = ksw_ref::align(p.q, p.t, run.sc);
		for (int end_bonus : {0, 5, 50}) {
			ksw_extz_t ez = runSse(GetParam(), run, p.q, p.t, -1, -1, end_bonus, KSW_EZ_EXTZ_ONLY);
			EXPECT_EQ(ksw_ref::compare(ez, ref, p.q, p.t, run.sc, true, end_bonus), "") << p.label << " end_bonus=" << end_bonus;
			free(ez.cigar);
		}
	}
}

// A band can only lower the score, and the CIGAR must stay inside it and still score what is reported.
// Restricted to related sequences with room for their indel drift, as in minimap2's gap fills: when the
// band is within a few cells of the length difference, upstream 2.31 KSW2 itself reports scores its
// CIGAR does not reach.
TEST_P(KswReferenceTest, BandedAlignmentNeverBeatsReferenceAndStaysInBand)
{
	const KernelSetup run = makeRun(GetParam());
	for (const Pair& p : makePairs(13)) {
		if (p.label.rfind("unrelated", 0) == 0 || p.label.find("div=0.4") != std::string::npos) continue;
		const ksw_ref::Result ref = ksw_ref::align(p.q, p.t, run.sc);
		for (int w : {32, 64}) {
			ksw_extz_t ez = runSse(GetParam(), run, p.q, p.t, w, -1, -1, 0);
			EXPECT_LE(ez.score, ref.score) << p.label << " w=" << w;
			if (ez.score > KSW_NEG_INF && ez.n_cigar > 0) {
				int s, qe, te;
				ASSERT_TRUE(ksw_ref::rescore(ez.cigar, ez.n_cigar, p.q, p.t, run.sc, &s, &qe, &te)) << p.label;
				EXPECT_EQ(s, ez.score) << p.label << " w=" << w;
				int qi = 0, ti = 0;
				for (int c = 0; c < ez.n_cigar; c++) {
					const int op = ez.cigar[c] & 0xf, len = ez.cigar[c] >> 4;
					for (int l = 0; l < len; l++) {
						if (op != KSW_CIGAR_DEL) qi++;
						if (op != KSW_CIGAR_INS) ti++;
						EXPECT_LE(std::abs(qi - ti), w) << p.label << " w=" << w;
					}
				}
			}
			free(ez.cigar);
		}
	}
}

// Z-drop may stop early but never invents a score above the unbanded optimum.
TEST_P(KswReferenceTest, ZdropNeverExceedsReferenceMaximum)
{
	const KernelSetup run = makeRun(GetParam());
	for (const Pair& p : makePairs(14)) {
		const ksw_ref::Result ref = ksw_ref::align(p.q, p.t, run.sc);
		ksw_extz_t ez = runSse(GetParam(), run, p.q, p.t, -1, 20, -1, KSW_EZ_EXTZ_ONLY);
		EXPECT_LE((int)ez.max, ref.max) << p.label;
		if (ez.max_q >= 0) EXPECT_EQ(ref.at(ez.max_t, ez.max_q), (int)ez.max) << p.label;
		free(ez.cigar);
	}
}

INSTANTIATE_TEST_SUITE_P(Kernels, KswReferenceTest, ::testing::ValuesIn(kKernels),
    [](const ::testing::TestParamInfo<KernelCase>& info) { return std::string(info.param.name); });

TEST(KswReferenceSelfTest, KnownSmallAlignments)
{
	ksw_ref::Scoring sc;
	ksw_gen_simple_mat(5, sc.mat, 2, 4, 1);
	sc.q = 4, sc.e = 2, sc.q2 = 24, sc.e2 = 1;
	const std::vector<uint8_t> acgt = {0, 1, 2, 3};
	EXPECT_EQ(ksw_ref::align(acgt, acgt, sc).score, 8);
	EXPECT_EQ(ksw_ref::align({0, 1, 3}, acgt, sc).score, 2 * 3 - (4 + 2)) << "one deletion";
	EXPECT_EQ(ksw_ref::align({0, 1, 1, 3}, acgt, sc).score, 2 * 3 - 4) << "one mismatch";
	const std::vector<uint8_t> t(60, 0), q = {0, 0};
	EXPECT_EQ(ksw_ref::align(q, t, sc).score, 4 - (24 + 58)) << "long gap uses the second model";
	EXPECT_EQ(ksw_ref::align(q, t, sc).max, 4);
}

} // namespace
