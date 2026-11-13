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
 * mg_lchain_dp against a brute-force chaining DP (test_chain_reference.h) on
 * synthetic anchor sets and on real anchors from every dataset.
 */

#include "test_map_common.h"
#include "test_chain_reference.h"

namespace
{

using chain_ref::Chains;
using chain_ref::check;

Chains runDp(const std::vector<mm128_t>& in, const chain_ref::Params& p, int max_skip, int max_iter)
{
	return chain_ref::runCpuDp(in, p, max_skip, max_iter, 1, 0);
}

chain_ref::Params params(const char* preset)
{
	mm_idxopt_t io;
	mm_mapopt_t o;
	mm_set_opt(0, &io, &o);
	mm_set_opt(preset, &io, &o);
	return chain_ref::fromOpt(o, io.k);
}

TEST(ChainReferenceTest, ExhaustiveDpIsOptimalOnSyntheticAnchors)
{
	std::mt19937 rng(5);
	for (int it = 0; it < 60; it++) {
		const std::vector<mm128_t> a = chain_ref::syntheticAnchors(rng, 1 + it % 8, (it * 7) % 60);
		for (const char* preset : {"map-ont", "map-hifi", "splice"}) {
			const chain_ref::Params p = params(preset);
			// Splice disables max_drop, so the top chain is traced back to its true start.
			const bool exact = p.is_cdna;
			EXPECT_EQ(check(a, p, runDp(a, p, INT32_MAX, INT32_MAX), exact), "") << preset << " it=" << it << " n=" << a.size();
		}
	}
}

TEST(ChainReferenceTest, HeuristicDpNeverBeatsOptimum)
{
	std::mt19937 rng(6);
	for (int it = 0; it < 60; it++) {
		const std::vector<mm128_t> a = chain_ref::syntheticAnchors(rng, 1 + it % 8, (it * 13) % 200);
		const chain_ref::Params p = params("map-ont");
		for (int max_skip : {1, 25})
			for (int max_iter : {5, 5000})
				EXPECT_EQ(check(a, p, runDp(a, p, max_skip, max_iter), false), "")
				    << "it=" << it << " max_skip=" << max_skip << " max_iter=" << max_iter;
	}
}

TEST(ChainReferenceTest, LinkScoreMatchesHandComputedCases)
{
	const chain_ref::Params p = params("map-ont");
	using chain_ref::anchor;
	EXPECT_EQ(chain_ref::link(anchor(0, 0, 120, 120, 15), anchor(0, 0, 100, 100, 15), p), 15) << "diagonal, gap > span";
	EXPECT_EQ(chain_ref::link(anchor(0, 0, 110, 110, 15), anchor(0, 0, 100, 100, 15), p), 10) << "overlapping anchors";
	EXPECT_EQ(chain_ref::link(anchor(1, 0, 120, 120, 15), anchor(0, 0, 100, 100, 15), p), INT32_MIN) << "different contig";
	EXPECT_EQ(chain_ref::link(anchor(0, 1, 120, 120, 15), anchor(0, 0, 100, 100, 15), p), INT32_MIN) << "different strand";
	EXPECT_EQ(chain_ref::link(anchor(0, 0, 120, 100, 15), anchor(0, 0, 100, 100, 15), p), INT32_MIN) << "no query progress";
	EXPECT_EQ(chain_ref::link(anchor(0, 0, 100 + p.bw + 50, 140, 15), anchor(0, 0, 100, 100, 15), p), INT32_MIN) << "outside band";
	EXPECT_LT(chain_ref::link(anchor(0, 0, 130, 120, 15), anchor(0, 0, 100, 100, 15), p), 15) << "a 10 bp deletion is penalised";
}

TEST(ChainReferenceTest, CheckerRejectsChainsScoredUnderOtherPenalties)
{
	std::mt19937 rng(7);
	const chain_ref::Params p = params("splice");
	chain_ref::Params cheap = p;
	cheap.pen_gap *= 0.25f, cheap.pen_skip *= 0.25f;
	int rejected = 0;
	for (int it = 0; it < 20; it++) {
		const std::vector<mm128_t> a = chain_ref::syntheticAnchors(rng, 4, 20);
		rejected += check(a, p, runDp(a, cheap, INT32_MAX, INT32_MAX), true) != "";
	}
	EXPECT_GT(rejected, 10);
}

class ChainReferenceDatasetTest : public MapParamTestFixture
{
};

// Real anchors: the exhaustive DP must be optimal and the default heuristics must never beat it.
TEST_P(ChainReferenceDatasetTest, RealAnchorsMatchBruteForce)
{
	ASSERT_NE(mi, nullptr);
	ScopedMemPool km;
	const mm_bseq1_t& q = getPrimaryQuery();
	chain_read_t read = createReadFromSeq(km, q);
	mm_map_seed(mi, &opt, &read, &tbuf->timers.seed, km, NULL);
	ASSERT_GT(read.n, 0);
	std::vector<mm128_t> a(read.a, read.a + read.n);
	std::sort(a.begin(), a.end(), [](const mm128_t& x, const mm128_t& y) { return x.x != y.x ? x.x < y.x : x.y < y.y; });
	chain_ref::Params p = chain_ref::fromOpt(opt, mi->k);
	EXPECT_EQ(check(a, p, runDp(a, p, INT32_MAX, INT32_MAX), false), "") << q.name << " exhaustive";
	EXPECT_EQ(check(a, p, runDp(a, p, opt.max_chain_skip, opt.max_chain_iter), false), "") << q.name << " default";
	p.is_cdna = 1;
	EXPECT_EQ(check(a, p, runDp(a, p, INT32_MAX, INT32_MAX), true), "") << q.name << " exhaustive cdna";
}

INSTANTIATE_TEST_SUITE_P(AllTestData, ChainReferenceDatasetTest, ::testing::ValuesIn(getTestDataWithAnchors()), testDataNameGenerator);

} // namespace
