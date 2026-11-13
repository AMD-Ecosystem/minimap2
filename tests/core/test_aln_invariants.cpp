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
 * CPU alignments of every read in every dataset must be consistent with their
 * sequences (see test_aln_invariants.h).
 */

#include "test_map_common.h"
#include "test_aln_invariants.h"
#include <functional>
#include <string>

namespace
{

class AlignmentInvariantTest : public MapParamTestFixture
{
      protected:
	void checkAllReads(const mm_mapopt_t& o, const char* variant)
	{
		int n_checked = 0;
		for (int i = 0; i < n_query_seqs; i++) {
			const mm_bseq1_t& q = getQuerySeq(i);
			int n = 0;
			mm_reg1_t* regs = mm_map(mi, q.l_seq, q.seq, &n, tbuf, &o, q.name);
			for (int j = 0; j < n; j++, n_checked++)
				EXPECT_EQ(aln_invariants::check(mi, &o, q, regs[j]), "") << variant << " read " << q.name << " hit " << j;
			for (int j = 0; j < n; j++) free(regs[j].p);
			free(regs);
		}
		EXPECT_GT(n_checked, 0) << variant;
	}
};

TEST_P(AlignmentInvariantTest, CpuAlignmentsMatchTheirSequences)
{
	ASSERT_NE(mi, nullptr);
	mm_mapopt_t o = opt;
	o.flag |= MM_F_CIGAR;
	checkAllReads(o, "default");
}

TEST_P(AlignmentInvariantTest, CpuAlignmentsWithSecondariesAndInversions)
{
	ASSERT_NE(mi, nullptr);
	mm_mapopt_t o = opt;
	o.flag |= MM_F_CIGAR | MM_F_ALL_CHAINS;
	o.zdrop = o.zdrop_inv = 50;
	checkAllReads(o, "all chains, low z-drop");
}

TEST_P(AlignmentInvariantTest, CpuAlignmentsAcrossPresets)
{
	ASSERT_NE(mi, nullptr);
	for (const char* preset : aln_invariants::presets()) checkAllReads(aln_invariants::presetOpt(preset, mi, 0), preset);
}

INSTANTIATE_TEST_SUITE_P(AllTestData, AlignmentInvariantTest, ::testing::ValuesIn(aln_invariants::uniqueDatasets()), testDataNameGenerator);

class AlignmentInvariantCheckerTest : public BehavioralTestFixture
{
};

TEST_F(AlignmentInvariantCheckerTest, RejectsCorruptedAlignments)
{
	ASSERT_NE(mi, nullptr);
	opt.flag |= MM_F_CIGAR;
	int qi = -1, n = 0, best = -1;
	mm_reg1_t* regs = nullptr;
	for (int i = 0; i < n_query_seqs && best < 0; i++) {
		const mm_bseq1_t& s = getQuerySeq(i);
		regs = mm_map(mi, s.l_seq, s.seq, &n, tbuf, &opt, s.name);
		for (int j = 0; j < n; j++)
			if (regs[j].p && regs[j].p->n_cigar > 2 && (best < 0 || regs[j].p->n_cigar > regs[best].p->n_cigar)) best = j;
		if (best >= 0) {
			qi = i;
			break;
		}
		for (int j = 0; j < n; j++) free(regs[j].p);
		free(regs);
		regs = nullptr;
	}
	ASSERT_GE(best, 0) << "no gapped alignment in the representative dataset";
	const mm_bseq1_t& q = getQuerySeq(qi);
	const mm_reg1_t& base = regs[best];
	ASSERT_EQ(aln_invariants::check(mi, &opt, q, base), "");

	const size_t extra_bytes = sizeof(mm_extra_t) + base.p->n_cigar * sizeof(uint32_t);
	const std::vector<std::pair<const char*, std::function<void(mm_reg1_t&)>>> corruptions = {
	    {"CIGAR longer than the query span", [](mm_reg1_t& r) { r.p->cigar[0] += 1 << 4; }},
	    {"reference interval shifted", [](mm_reg1_t& r) { r.rs += 1, r.re += 1; }},
	    {"mlen off by one", [](mm_reg1_t& r) { r.mlen -= 1; }},
	    {"blen off by one", [](mm_reg1_t& r) { r.blen += 1; }},
	    {"dp_score below the CIGAR's score", [](mm_reg1_t& r) { r.p->dp_score -= 1; }},
	    {"dp_score far above the CIGAR's score", [](mm_reg1_t& r) { r.p->dp_score += 1000; }},
	    {"leading insertion", [](mm_reg1_t& r) { r.p->cigar[0] = (r.p->cigar[0] & ~0xfu) | MM_CIGAR_INS; }},
	    {"wrong strand", [](mm_reg1_t& r) { r.rev = !r.rev; }},
	    {"mapq above 60", [](mm_reg1_t& r) { r.mapq = 61; }},
	};
	for (const auto& c : corruptions) {
		mm_reg1_t r = base;
		r.p = (mm_extra_t*)malloc(extra_bytes);
		memcpy(r.p, base.p, extra_bytes);
		c.second(r);
		EXPECT_NE(aln_invariants::check(mi, &opt, q, r), "") << c.first;
		free(r.p);
	}
	for (int j = 0; j < n; j++) free(regs[j].p);
	free(regs);
}

} // namespace
