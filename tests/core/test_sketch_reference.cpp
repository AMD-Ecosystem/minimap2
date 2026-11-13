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
 * mm_sketch against a brute-force (w,k)-minimizer definition: every k-mer that
 * is minimal (by hash) in some window of w consecutive k-mers of an N-free
 * stretch, all ties included, plus the minimum of a final stretch too short to
 * hold a full window. Odd k only, so no k-mer is its own reverse complement.
 */

#include "seed_priv.h"
#include "kvec.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdlib>
#include <deque>
#include <random>
#include <sstream>
#include <string>
#include <vector>

extern "C" unsigned char seq_nt4_table[256];

namespace
{

// The invertible integer hash minimap2 orders k-mers by (part of the minimizer definition, not the algorithm).
uint64_t hash64(uint64_t key, uint64_t mask)
{
	key = (~key + (key << 21)) & mask;
	key = key ^ key >> 24;
	key = ((key + (key << 3)) + (key << 8)) & mask;
	key = key ^ key >> 14;
	key = ((key + (key << 2)) + (key << 4)) & mask;
	key = key ^ key >> 28;
	key = (key + (key << 31)) & mask;
	return key;
}

struct Slot {
	uint64_t x = UINT64_MAX, y = UINT64_MAX;
	int l = 0; // k-mers seen in the current N-free stretch, including this one
};

// One slot per k-mer end position (per homopolymer run with HPC); x/y as stored by mm_sketch, MAX when invalid.
std::vector<Slot> slotsOf(const std::string& s, int k, bool hpc, uint32_t rid = 0)
{
	const uint64_t mask = (1ULL << 2 * k) - 1, shift = 2 * (k - 1);
	uint64_t fwd = 0, rev = 0;
	std::vector<Slot> slots;
	std::deque<int> runs;
	int l = 0, span = 0;
	const int len = (int)s.size();
	for (int i = 0; i < len; i++) {
		const int c = seq_nt4_table[(uint8_t)s[i]];
		Slot slot;
		if (c < 4) {
			if (hpc) {
				int run = 1;
				while (i + run < len && seq_nt4_table[(uint8_t)s[i + run]] == c) run++;
				i += run - 1;
				runs.push_back(run), span += run;
				if ((int)runs.size() > k) span -= runs.front(), runs.pop_front();
			} else {
				span = std::min(l + 1, k);
			}
			fwd = (fwd << 2 | c) & mask;
			rev = (rev >> 2) | (3ULL ^ c) << shift;
			const int z = fwd < rev ? 0 : 1;
			slot.l = ++l;
			if (l >= k && span < 256) {
				slot.x = hash64(z ? rev : fwd, mask) << 8 | span;
				slot.y = (uint64_t)rid << 32 | (uint32_t)i << 1 | z;
			}
		} else {
			l = 0, span = 0, runs.clear();
		}
		slots.push_back(slot);
	}
	return slots;
}

std::vector<mm128_t> referenceMinimizers(const std::string& s, int w, int k, uint32_t rid, bool hpc)
{
	const std::vector<Slot> slots = slotsOf(s, k, hpc, rid);
	std::vector<mm128_t> out;
	auto add = [&](const Slot& sl) {
		mm128_t m;
		m.x = sl.x, m.y = sl.y;
		out.push_back(m);
	};
	for (size_t t = w - 1; t < slots.size(); t++) {
		if (slots[t].l < w + k - 1) continue;
		uint64_t mn = UINT64_MAX;
		for (size_t j = t + 1 - w; j <= t; j++) mn = std::min(mn, slots[j].x);
		if (mn == UINT64_MAX) continue;
		for (size_t j = t + 1 - w; j <= t; j++)
			if (slots[j].x == mn) add(slots[j]);
	}
	size_t st = slots.size();
	while (st > 0 && slots[st - 1].l > 0) st--;
	if (st < slots.size() && slots.back().l < w + k - 1) {
		const Slot* best = nullptr;
		for (size_t j = st; j < slots.size(); j++)
			if (slots[j].x != UINT64_MAX && (!best || slots[j].x <= best->x)) best = &slots[j];
		if (best) add(*best);
	}
	std::sort(out.begin(), out.end(), [](const mm128_t& a, const mm128_t& b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
	out.erase(std::unique(out.begin(), out.end(), [](const mm128_t& a, const mm128_t& b) { return a.x == b.x && a.y == b.y; }), out.end());
	return out;
}

// Soundness and coverage on any input: each output is a real k-mer that is minimal in some window of w slots, the
// output is position-sorted and duplicate-free, and every full window inside an N-free stretch has one of its minima
// in the output, except windows in the last w slots of a stretch that an N terminates.
std::string checkProperties(const std::string& s, int w, int k, bool hpc, const std::vector<mm128_t>& got, uint32_t rid)
{
	std::ostringstream os;
	const std::vector<Slot> sl = slotsOf(s, k, hpc, rid);
	std::vector<size_t> byPos;
	for (size_t j = 0; j < sl.size(); j++)
		if (sl[j].x != UINT64_MAX) byPos.push_back(j);
	auto slotOf = [&](const mm128_t& m) -> long {
		for (size_t j : byPos)
			if (sl[j].y == m.y) return (long)j;
		return -1;
	};
	std::vector<char> chosen(sl.size(), 0);
	for (size_t i = 0; i < got.size(); i++) {
		if (i > 0 && (got[i].y < got[i - 1].y || (got[i].y == got[i - 1].y && got[i].x == got[i - 1].x))) {
			os << "output unsorted or duplicated at " << i << "; ";
			break;
		}
		const long j = slotOf(got[i]);
		if (j < 0 || sl[j].x != got[i].x) {
			os << "output " << i << " is not a k-mer of the input; ";
			continue;
		}
		chosen[j] = 1;
		bool is_min = false;
		for (long t = j; t < j + w && t < (long)sl.size() && !is_min; t++) {
			uint64_t mn = UINT64_MAX;
			for (long q = std::max(0L, t - w + 1); q <= t; q++) mn = std::min(mn, sl[q].x);
			is_min = mn == sl[j].x;
		}
		if (!is_min) os << "output at pos " << ((uint32_t)got[i].y >> 1) << " is not a window minimum; ";
	}
	for (size_t t = w - 1; t < sl.size(); t++) {
		if (sl[t].l < w + k - 1) continue;
		size_t e = t;
		while (e + 1 < sl.size() && sl[e + 1].l > 0) e++;
		if (e + 1 < sl.size() && e - t < (size_t)w) continue;
		uint64_t mn = UINT64_MAX;
		bool covered = false;
		for (size_t q = t + 1 - w; q <= t; q++) mn = std::min(mn, sl[q].x);
		for (size_t q = t + 1 - w; q <= t; q++) covered |= chosen[q] && sl[q].x == mn;
		if (mn != UINT64_MAX && !covered) {
			os << "window ending at slot " << t << " has no minimizer; ";
			break;
		}
	}
	return os.str();
}

std::vector<mm128_t> sketch(const std::string& s, int w, int k, uint32_t rid, bool hpc)
{
	mm128_v v = {0, 0, 0};
	mm_sketch(nullptr, s.c_str(), (int)s.size(), w, k, rid, hpc, &v);
	std::vector<mm128_t> out(v.a, v.a + v.n);
	free(v.a);
	return out;
}

std::string diff(const std::vector<mm128_t>& got, const std::vector<mm128_t>& want)
{
	std::ostringstream os;
	for (size_t i = 1; i < got.size(); i++)
		if (got[i].y < got[i - 1].y) {
			os << "output not sorted by position at " << i << "; ";
			break;
		}
	std::vector<mm128_t> g = got;
	std::sort(g.begin(), g.end(), [](const mm128_t& a, const mm128_t& b) { return a.y != b.y ? a.y < b.y : a.x < b.x; });
	if (std::adjacent_find(g.begin(), g.end(), [](const mm128_t& a, const mm128_t& b) { return a.x == b.x && a.y == b.y; }) != g.end())
		os << "duplicate minimizer; ";
	auto key = [](const mm128_t& m) { return std::make_pair(m.y, m.x); };
	size_t i = 0, j = 0, missing = 0, extra = 0;
	std::string first;
	while (i < g.size() || j < want.size()) {
		if (j == want.size() || (i < g.size() && key(g[i]) < key(want[j]))) {
			if (first.empty()) first = "extra at pos " + std::to_string((uint32_t)g[i].y >> 1);
			extra++, i++;
		} else if (i == g.size() || key(want[j]) < key(g[i])) {
			if (first.empty()) first = "missing at pos " + std::to_string((uint32_t)want[j].y >> 1);
			missing++, j++;
		} else {
			i++, j++;
		}
	}
	if (missing || extra) os << missing << " missing, " << extra << " extra (first: " << first << "); ";
	return os.str();
}

std::string randomSeq(std::mt19937& rng, int n, double n_frac, double hp_frac)
{
	std::uniform_real_distribution<double> u(0., 1.);
	std::string s;
	while ((int)s.size() < n) {
		if (u(rng) < n_frac) {
			s.append(1 + rng() % 30, 'N');
		} else {
			const char c = "ACGTacgt"[rng() % 8];
			s.append(u(rng) < hp_frac ? 2 + rng() % 12 : 1, c);
		}
	}
	s.resize(n);
	return s;
}

struct SketchCase {
	int w, k;
	bool hpc;
};

class SketchReferenceTest : public ::testing::TestWithParam<SketchCase>
{
};

bool hasN(const std::string& s) { return s.find_first_of("Nn") != std::string::npos; }

// True when some window's minimum hash is shared by two k-mers (identical canonical k-mers).
bool hasTiedWindow(const std::string& s, int w, int k, bool hpc)
{
	const std::vector<Slot> sl = slotsOf(s, k, hpc);
	for (size_t t = w - 1; t < sl.size(); t++) {
		uint64_t mn = UINT64_MAX;
		int cnt = 0;
		for (size_t j = t + 1 - w; j <= t; j++) {
			if (sl[j].x < mn)
				mn = sl[j].x, cnt = 1;
			else if (sl[j].x == mn)
				cnt++;
		}
		if (mn != UINT64_MAX && cnt > 1) return true;
	}
	return false;
}

// Without N bases or tied minima, mm_sketch must reproduce the textbook minimizer set exactly.
TEST_P(SketchReferenceTest, MatchesTextbookDefinitionWithoutNsOrTies)
{
	const SketchCase c = GetParam();
	std::mt19937 rng(c.w * 100 + c.k + c.hpc);
	int compared = 0;
	for (int it = 0; it < 60; it++) {
		const int len = it < 10 ? 1 + it * 3 : 50 + (int)(rng() % 3000);
		const std::string s = randomSeq(rng, len, 0.0, c.hpc ? 0.3 : 0.05);
		if (hasTiedWindow(s, c.w, c.k, c.hpc)) continue;
		compared++;
		EXPECT_EQ(diff(sketch(s, c.w, c.k, 7, c.hpc), referenceMinimizers(s, c.w, c.k, 7, c.hpc)), "")
		    << "w=" << c.w << " k=" << c.k << " hpc=" << c.hpc << " len=" << len << " it=" << it;
	}
	EXPECT_GT(compared, 25);
}

// With N bases and repeats, upstream mm_sketch may drop a tied minimum or the pending minimum of a stretch that
// ends at an N (see AGENTS.md); every output must still be a window minimum and every other window covered.
TEST_P(SketchReferenceTest, OutputIsSoundAndCoversWindowsWithNsAndRepeats)
{
	const SketchCase c = GetParam();
	std::mt19937 rng(c.w * 1000 + c.k + c.hpc);
	std::vector<std::string> inputs;
	for (int it = 0; it < 40; it++) inputs.push_back(randomSeq(rng, 50 + (int)(rng() % 3000), 0.01, c.hpc ? 0.3 : 0.05));
	for (const std::string unit : {"AC", "ACG", "AACCGT", "ACGTTGCA"}) {
		std::string s;
		while (s.size() < 600) s += unit + (s.size() % 200 == 0 ? "NNN" : "");
		inputs.push_back(s);
	}
	for (size_t i = 0; i < inputs.size(); i++)
		EXPECT_EQ(checkProperties(inputs[i], c.w, c.k, c.hpc, sketch(inputs[i], c.w, c.k, 2, c.hpc), 2), "")
		    << "w=" << c.w << " k=" << c.k << " hpc=" << c.hpc << " input " << i;
}

const SketchCase kSketchCases[] = {
    {10, 15, false}, {5, 15, false}, {1, 15, false}, {19, 19, false}, {25, 27, false}, {11, 21, false},
    {10, 15, true}, {19, 19, true}, {5, 11, true},
};

INSTANTIATE_TEST_SUITE_P(Params, SketchReferenceTest, ::testing::ValuesIn(kSketchCases),
    [](const ::testing::TestParamInfo<SketchCase>& info) {
	    return "w" + std::to_string(info.param.w) + "_k" + std::to_string(info.param.k) + (info.param.hpc ? "_hpc" : "");
    });

TEST(SketchReferenceSelfTest, KnownSequences)
{
	EXPECT_TRUE(referenceMinimizers("NNNNNNNN", 5, 15, 0, false).empty());
	EXPECT_TRUE(referenceMinimizers("ACGTACG", 5, 15, 0, false).empty()) << "shorter than k";
	const std::vector<mm128_t> one = referenceMinimizers("ACGTTGCAAGCTTAG", 5, 15, 3, false);
	ASSERT_EQ(one.size(), 1u) << "exactly one k-mer: the final short stretch keeps it";
	EXPECT_EQ(one[0].y >> 32, 3u);
	EXPECT_EQ((uint32_t)one[0].y >> 1, 14u);
	EXPECT_EQ(one[0].x & 0xff, 15u);
	const std::vector<mm128_t> hp = referenceMinimizers("AAAACCCCGGGGTTTTAAAACCCCGGGGTTTTAAAACCCCGGGGTTTTAAAACCCCGGGGTTTT", 1, 11, 0, true);
	ASSERT_FALSE(hp.empty());
	EXPECT_EQ(hp[0].x & 0xff, 44u) << "11 runs of 4 bases span 44 bases";
}

TEST(SketchReferenceSelfTest, PropertyCheckRejectsCorruptedOutput)
{
	std::mt19937 rng(9);
	const std::string s = randomSeq(rng, 2000, 0.0, 0.05);
	std::vector<mm128_t> good = sketch(s, 10, 15, 0, false);
	ASSERT_GT(good.size(), 10u);
	ASSERT_EQ(checkProperties(s, 10, 15, false, good, 0), "");

	std::vector<mm128_t> dropped = good;
	dropped.erase(dropped.begin() + good.size() / 2);
	EXPECT_NE(checkProperties(s, 10, 15, false, dropped, 0), "") << "missing minimizer";

	std::vector<mm128_t> wrong_hash = good;
	wrong_hash[3].x ^= 1ULL << 20;
	EXPECT_NE(checkProperties(s, 10, 15, false, wrong_hash, 0), "") << "hash not of this k-mer";

	const std::vector<Slot> sl = slotsOf(s, 15, false);
	std::vector<mm128_t> extra = good;
	for (size_t j = 30; j < sl.size(); j++) {
		if (std::none_of(good.begin(), good.end(), [&](const mm128_t& m) { return m.y == sl[j].y; })) {
			mm128_t m;
			m.x = sl[j].x, m.y = sl[j].y;
			extra.push_back(m);
			break;
		}
	}
	std::sort(extra.begin(), extra.end(), [](const mm128_t& a, const mm128_t& b) { return a.y < b.y; });
	EXPECT_NE(checkProperties(s, 10, 15, false, extra, 0), "") << "non-minimal k-mer";
}

} // namespace
