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
 * GPU chaining against the brute-force chaining DP (tests/core/test_chain_reference.h).
 * Long-join and the repeat-rescue re-chain are disabled so the GPU DP output is
 * observed directly.
 */

#include "test_gpu_common.h"
#include "test_chain_reference.h"

namespace
{

class GpuChainReferenceTest : public GpuChainParamTest
{
      protected:
	// Seeds the primary read, returns its anchors sorted by reference position, and GPU-chains it.
	std::vector<mm128_t> seedAndChain(ScopedMemPool& km, chain_read_t& read)
	{
		read = createReadFromSeq(km, getPrimaryQuery());
		mm_map_seed(mi, &opt, &read, &tbuf->timers.seed, km, NULL);
		std::vector<mm128_t> a(read.a, read.a + read.n);
		std::sort(a.begin(), a.end(), [](const mm128_t& x, const mm128_t& y) { return x.x != y.x ? x.x < y.x : x.y < y.y; });
		runGpuChaining(mi, &opt, &read, 1, km);
		return a;
	}

	chain_ref::Chains gpuChains(const chain_read_t& read)
	{
		chain_ref::Chains c;
		c.u.assign(read.u, read.u + read.n_u);
		int64_t n_v = 0;
		for (uint64_t u : c.u) n_v += (int32_t)u;
		c.a.assign(read.a, read.a + n_v);
		return c;
	}

	void SetUp() override
	{
		GpuChainParamTest::SetUp();
		opt.flag |= MM_F_NO_LJOIN;
		opt.max_occ = opt.mid_occ;
	}
};

// --gpu-chain-exact (finite max_chain_skip, pull kernels): identical to mg_lchain_dp and bounded by the optimum.
TEST_P(GpuChainReferenceTest, ExactModeMatchesCpuDpAndNeverBeatsOptimum)
{
	ScopedMemPool km;
	chain_read_t read;
	const std::vector<mm128_t> a = seedAndChain(km, read);
	ASSERT_GE((int)a.size(), GpuEnvironment::s_min_n);
	const chain_ref::Params p = chain_ref::fromOpt(opt, mi->k);
	const chain_ref::Chains gpu = gpuChains(read);
	EXPECT_EQ(chain_ref::check(a, p, gpu, false), "");
	const chain_ref::Chains cpu = chain_ref::runCpuDp(a, p, opt.max_chain_skip, opt.max_chain_iter, opt.min_cnt, opt.min_chain_score);
	EXPECT_EQ(gpu.u, cpu.u) << "chain scores/counts differ from mg_lchain_dp";
	EXPECT_TRUE(gpu.a.size() == cpu.a.size() && std::equal(gpu.a.begin(), gpu.a.end(), cpu.a.begin(),
	    [](const mm128_t& x, const mm128_t& y) { return x.x == y.x && x.y == y.y; }))
	    << "chained anchors differ from mg_lchain_dp";
}

// Default --gpu-chain (max_chain_skip = infinity, push kernel): not bit-exact, but every chain must be valid and optimal-bounded.
TEST_P(GpuChainReferenceTest, PushModeNeverBeatsOptimum)
{
	opt.max_chain_skip = INT32_MAX;
	ScopedMemPool km;
	chain_read_t read;
	const std::vector<mm128_t> a = seedAndChain(km, read);
	const chain_ref::Params p = chain_ref::fromOpt(opt, mi->k);
	EXPECT_EQ(chain_ref::check(a, p, gpuChains(read), false), "");
}

INSTANTIATE_TEST_SUITE_P(AllTestData, GpuChainReferenceTest, ::testing::ValuesIn(getTestDataForGpuChain()), testDataNameGenerator);

} // namespace
