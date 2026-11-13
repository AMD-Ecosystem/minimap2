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
 * GPU-aligned output of every read in every dataset must be consistent with
 * its sequences (see tests/core/test_aln_invariants.h).
 */

#include "test_gpu_common.h"
#include "test_aln_invariants.h"

namespace
{

class GpuAlignmentInvariantTest : public GpuAlignParamTest
{
      protected:
	void checkAllReads(const mm_mapopt_t& o, const char* variant)
	{
		const mm_mapopt_t saved = opt;
		opt = o;
		int n_checked = 0;
		for (int i = 0; i < n_query_seqs; i++) {
			ScopedMemPool km;
			const mm_bseq1_t& q = getQuerySeq(i);
			chain_read_t read = createReadFromSeq(km, q);
			mm_reg1_t* regs[1] = {nullptr};
			int n_regs[1] = {0};
			runAlignPipeline(read, regs, n_regs, km);
			for (int j = 0; j < n_regs[0]; j++, n_checked++)
				EXPECT_EQ(aln_invariants::check(mi, &opt, q, regs[0][j]), "") << variant << " read " << q.name << " hit " << j;
			freeAlignmentResults(regs[0], n_regs[0]);
		}
		opt = saved;
		EXPECT_GT(n_checked, 0) << variant;
	}
};

TEST_P(GpuAlignmentInvariantTest, GpuAlignmentsMatchTheirSequences)
{
	mm_mapopt_t o = opt;
	o.flag |= MM_F_ALL_CHAINS;
	o.zdrop = o.zdrop_inv = 50;
	checkAllReads(opt, "default");
	checkAllReads(o, "all chains, low z-drop");
	for (const char* preset : aln_invariants::presets()) checkAllReads(aln_invariants::presetOpt(preset, mi, MM_F_GPU_ALIGN), preset);
}

INSTANTIATE_TEST_SUITE_P(AllTestData, GpuAlignmentInvariantTest, ::testing::ValuesIn(aln_invariants::uniqueDatasets()), testDataNameGenerator);

} // namespace
