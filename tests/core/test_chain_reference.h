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
 * Brute-force O(n^2) chaining DP used as an oracle for mg_lchain_dp (CPU) and
 * GPU chaining. It applies the same anchor window and link score as minimap2's
 * chaining model but none of its search heuristics (max_skip, max_iter, the
 * max_ii shortcut), so it always finds the optimal chain score.
 */

#ifndef TEST_CHAIN_REFERENCE_H
#define TEST_CHAIN_REFERENCE_H

#include "minimap.h"
#include "chain_priv.h"
#include "misc.h"
#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace chain_ref
{

struct Params {
	int max_dist_x, max_dist_y, bw;
	float pen_gap, pen_skip;
	int is_cdna, n_seg;
};

inline Params fromOpt(const mm_mapopt_t& o, int k, int n_seg = 1)
{
	Params p{o.max_gap, o.max_gap, o.bw, o.chain_gap_scale * 0.01f * k, o.chain_skip_scale * 0.01f * k,
	    !!(o.flag & MM_F_SPLICE), n_seg};
	if (p.max_dist_x < p.bw) p.max_dist_x = p.bw;
	if (p.max_dist_y < p.bw && !p.is_cdna) p.max_dist_y = p.bw;
	return p;
}

inline int32_t qspan(const mm128_t& a) { return (int32_t)(a.y >> 32 & 0xff); }
inline int32_t seg(const mm128_t& a) { return (int32_t)((a.y & MM_SEED_SEG_MASK) >> MM_SEED_SEG_SHIFT); }

// Score of linking anchor j (earlier) to anchor i, or INT32_MIN when they cannot be linked.
inline int32_t link(const mm128_t& ai, const mm128_t& aj, const Params& p)
{
	if (ai.x >> 32 != aj.x >> 32 || ai.x > aj.x + (uint64_t)p.max_dist_x) return INT32_MIN;
	const int32_t dq = (int32_t)ai.y - (int32_t)aj.y, dr = (int32_t)(ai.x - aj.x);
	const bool same = seg(ai) == seg(aj);
	if (dq <= 0 || dq > p.max_dist_x) return INT32_MIN;
	if (same && (dr == 0 || dq > p.max_dist_y)) return INT32_MIN;
	const int32_t dd = std::abs(dr - dq);
	if (same && dd > p.bw) return INT32_MIN;
	if (p.n_seg > 1 && !p.is_cdna && same && dr > p.max_dist_y) return INT32_MIN;
	const int32_t dg = std::min(dr, dq);
	int32_t sc = std::min(qspan(aj), dg);
	if (dd || dg > qspan(aj)) {
		const float lin = p.pen_gap * (float)dd + p.pen_skip * (float)dg;
		const float lg = dd >= 1 ? mg_log2(dd + 1) : 0.0f;
		if (p.is_cdna || !same) {
			if (!same && dr == 0)
				++sc;
			else if (dr > dq || !same)
				sc -= (int)(lin < lg ? lin : lg);
			else
				sc -= (int)(lin + .5f * lg);
		} else {
			sc -= (int)(lin + .5f * lg);
		}
	}
	return sc;
}

// Optimal score of a chain ending at each anchor; anchors must be sorted by x.
inline std::vector<int32_t> bestEndingAt(const std::vector<mm128_t>& a, const Params& p)
{
	std::vector<int32_t> f(a.size());
	for (size_t i = 0; i < a.size(); i++) {
		f[i] = qspan(a[i]);
		for (size_t j = 0; j < i; j++) {
			const int32_t sc = link(a[i], a[j], p);
			if (sc != INT32_MIN) f[i] = std::max(f[i], f[j] + sc);
		}
	}
	return f;
}

// Score of a chain read in anchor order, or INT32_MIN if a consecutive pair cannot be linked.
inline int64_t pathScore(const mm128_t* a, int n, const Params& p)
{
	int64_t s = qspan(a[0]);
	for (int k = 1; k < n; k++) {
		const int32_t sc = link(a[k], a[k - 1], p);
		if (sc == INT32_MIN) return INT32_MIN;
		s += sc;
	}
	return s;
}

struct Chains {
	std::vector<mm128_t> a; // chained anchors, chain after chain
	std::vector<uint64_t> u; // score << 32 | anchor count, one per chain
};

// Empty when every chain is linkable and bounded by the optimum; exact=true also requires the top chain to be optimal.
inline std::string check(const std::vector<mm128_t>& a, const Params& p, const Chains& c, bool exact)
{
	std::ostringstream os;
	const std::vector<int32_t> f = bestEndingAt(a, p);
	std::map<std::pair<uint64_t, uint64_t>, size_t> idx;
	for (size_t i = a.size(); i-- > 0;) idx[{a[i].x, a[i].y}] = i;
	const int32_t best = *std::max_element(f.begin(), f.end());
	int32_t top = INT32_MIN;
	size_t off = 0, top_off = 0;
	int top_n = 0;
	for (uint64_t u : c.u) {
		const int32_t sc = (int32_t)(u >> 32), n = (int32_t)u;
		const mm128_t* ch = &c.a[off];
		if (pathScore(ch, n, p) == INT32_MIN) os << "chain at " << off << " has an unlinkable step; ";
		const auto it = idx.find({ch[n - 1].x, ch[n - 1].y});
		if (it == idx.end()) {
			os << "chain at " << off << " ends at an anchor not in the input; ";
		} else if (sc > f[it->second]) {
			os << "chain score " << sc << " beats the optimum " << f[it->second] << " ending at its last anchor; ";
		}
		if (sc > top) top = sc, top_off = off, top_n = n;
		off += n;
	}
	if (top > best) os << "top score " << top << " beats the optimum " << best << "; ";
	if (exact && !c.u.empty()) {
		if (top != best) os << "top score " << top << " != optimum " << best << "; ";
		const int64_t ps = pathScore(&c.a[top_off], top_n, p);
		if (ps != top) os << "top chain rescores to " << ps << ", reported " << top << "; ";
	}
	if (c.u.empty() && !a.empty()) os << "no chain reported; ";
	return os.str();
}

// mg_lchain_dp on a copy of the anchors.
inline Chains runCpuDp(const std::vector<mm128_t>& in, const Params& p, int max_skip, int max_iter, int min_cnt, int min_sc)
{
	Chains c;
	mm128_t* a = (mm128_t*)malloc(in.size() * sizeof(mm128_t));
	memcpy(a, in.data(), in.size() * sizeof(mm128_t));
	int n_u = 0;
	uint64_t* u = nullptr;
	mm128_t* b = mg_lchain_dp(p.max_dist_x, p.max_dist_y, p.bw, max_skip, max_iter, min_cnt, min_sc, p.pen_gap, p.pen_skip,
	    p.is_cdna, p.n_seg, (int64_t)in.size(), a, &n_u, &u, nullptr);
	int64_t n_v = 0;
	for (int i = 0; i < n_u; i++) n_v += (int32_t)u[i];
	c.u.assign(u, u + n_u);
	c.a.assign(b, b + n_v);
	free(u);
	free(b);
	return c;
}

inline mm128_t anchor(uint32_t rid, bool rev, int32_t t, int32_t q, int32_t span)
{
	mm128_t m;
	m.x = (uint64_t)rev << 63 | (uint64_t)rid << 32 | (uint32_t)t;
	m.y = (uint64_t)span << 32 | (uint32_t)q;
	return m;
}

// Colinear runs with indels and jumps on several contigs and both strands, plus random noise anchors.
inline std::vector<mm128_t> syntheticAnchors(std::mt19937& rng, int n_runs, int noise)
{
	std::vector<mm128_t> a;
	for (int r = 0; r < n_runs; r++) {
		const uint32_t rid = rng() % 3;
		const bool rev = rng() & 1;
		int32_t t = 1000 + (int32_t)(rng() % 20000), q = (int32_t)(rng() % 2000);
		const int len = 3 + (int)(rng() % 40);
		for (int k = 0; k < len; k++) {
			const int32_t span = 11 + (int32_t)(rng() % 10);
			a.push_back(anchor(rid, rev, t, q, span));
			const int32_t step = 5 + (int32_t)(rng() % 40), indel = (int32_t)(rng() % 7) - 3;
			t += step + (rng() % 10 == 0 ? (int32_t)(rng() % 300) : 0);
			q += step + indel;
		}
	}
	for (int k = 0; k < noise; k++)
		a.push_back(anchor(rng() % 3, rng() & 1, (int32_t)(rng() % 30000), (int32_t)(rng() % 3000), 11 + (int32_t)(rng() % 10)));
	std::sort(a.begin(), a.end(), [](const mm128_t& x, const mm128_t& y) { return x.x != y.x ? x.x < y.x : x.y < y.y; });
	return a;
}

} // namespace chain_ref

#endif // TEST_CHAIN_REFERENCE_H
