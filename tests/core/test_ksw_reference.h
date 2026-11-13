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
 * Textbook O(qlen * tlen) dual-affine DP used as an oracle for the KSW2
 * kernels (SSE and GPU). A gap of length l costs min(q + l*e, q2 + l*e2).
 */

#ifndef TEST_KSW_REFERENCE_H
#define TEST_KSW_REFERENCE_H

#include "ksw2.h"
#include <algorithm>
#include <cstdint>
#include <random>
#include <sstream>
#include <string>
#include <vector>

namespace ksw_ref
{

struct Scoring {
	int8_t mat[25];
	int q, e, q2, e2;
};

struct Result {
	int max = 0, mqe = KSW_NEG_INF, mte = KSW_NEG_INF, score = KSW_NEG_INF;
	std::vector<int> H; // (tlen+1) x (qlen+1); H[0][0] is the empty alignment
	int ql = 0, tl = 0;
	int at(int t, int q) const { return H[(size_t)(t + 1) * (ql + 1) + (q + 1)]; }
};

inline Result align(const std::vector<uint8_t>& qs, const std::vector<uint8_t>& ts, const Scoring& sc)
{
	const int NEG = KSW_NEG_INF / 2;
	const int Q = (int)qs.size(), T = (int)ts.size(), W = Q + 1;
	Result r;
	r.ql = Q, r.tl = T;
	r.H.assign((size_t)(T + 1) * W, NEG);
	std::vector<int> E1((T + 1) * W, NEG), E2((T + 1) * W, NEG), F1((T + 1) * W, NEG), F2((T + 1) * W, NEG);
	auto gap = [&](int l) { return std::min(sc.q + l * sc.e, sc.q2 + l * sc.e2); };
	r.H[0] = 0;
	for (int i = 1; i <= T; i++) {
		E1[i * W] = -(sc.q + i * sc.e), E2[i * W] = -(sc.q2 + i * sc.e2);
		r.H[i * W] = -gap(i);
	}
	for (int j = 1; j <= Q; j++) {
		F1[j] = -(sc.q + j * sc.e), F2[j] = -(sc.q2 + j * sc.e2);
		r.H[j] = -gap(j);
	}
	for (int i = 1; i <= T; i++) {
		for (int j = 1; j <= Q; j++) {
			const int k = i * W + j, up = k - W, left = k - 1;
			E1[k] = std::max(r.H[up] - sc.q - sc.e, E1[up] - sc.e);
			E2[k] = std::max(r.H[up] - sc.q2 - sc.e2, E2[up] - sc.e2);
			F1[k] = std::max(r.H[left] - sc.q - sc.e, F1[left] - sc.e);
			F2[k] = std::max(r.H[left] - sc.q2 - sc.e2, F2[left] - sc.e2);
			const int diag = r.H[up - 1] + sc.mat[ts[i - 1] * 5 + qs[j - 1]];
			r.H[k] = std::max({diag, E1[k], E2[k], F1[k], F2[k]});
			r.max = std::max(r.max, r.H[k]);
		}
	}
	for (int i = 1; i <= T; i++) r.mqe = std::max(r.mqe, r.H[i * W + Q]);
	for (int j = 1; j <= Q; j++) r.mte = std::max(r.mte, r.H[T * W + j]);
	r.score = r.H[T * W + Q];
	return r;
}

// Score of a CIGAR path from (0,0); also returns the end cell. Returns false if it leaves the matrix.
inline bool rescore(const uint32_t* cigar, int n_cigar, const std::vector<uint8_t>& qs, const std::vector<uint8_t>& ts,
    const Scoring& sc, int* score, int* q_end, int* t_end)
{
	int s = 0, qi = 0, ti = 0;
	for (int k = 0; k < n_cigar; k++) {
		const int op = cigar[k] & 0xf, len = cigar[k] >> 4;
		if (op == KSW_CIGAR_MATCH) {
			if (qi + len > (int)qs.size() || ti + len > (int)ts.size()) return false;
			for (int l = 0; l < len; l++) s += sc.mat[ts[ti + l] * 5 + qs[qi + l]];
			qi += len, ti += len;
		} else if (op == KSW_CIGAR_INS || op == KSW_CIGAR_DEL) {
			s -= std::min(sc.q + len * sc.e, sc.q2 + len * sc.e2);
			(op == KSW_CIGAR_INS ? qi : ti) += len;
			if (qi > (int)qs.size() || ti > (int)ts.size()) return false;
		} else {
			return false;
		}
	}
	*score = s, *q_end = qi - 1, *t_end = ti - 1;
	return true;
}

// Empty when the kernel output agrees with the reference for an unbanded, z-drop-free run.
inline std::string compare(const ksw_extz_t& ez, const Result& ref, const std::vector<uint8_t>& qs, const std::vector<uint8_t>& ts,
    const Scoring& sc, bool extension, int end_bonus)
{
	std::ostringstream os;
	if (extension) {
		if ((int)ez.max != ref.max) os << "max " << ez.max << " != ref " << ref.max << "; ";
		if (ez.mqe != ref.mqe) os << "mqe " << ez.mqe << " != ref " << ref.mqe << "; ";
		if (ez.mte != ref.mte) os << "mte " << ez.mte << " != ref " << ref.mte << "; ";
		if (ez.max_q >= 0 && ref.at(ez.max_t, ez.max_q) != (int)ez.max) os << "max cell (" << ez.max_t << "," << ez.max_q << ") does not hold max; ";
		if (ez.mqe_t >= 0 && ref.at(ez.mqe_t, ref.ql - 1) != ez.mqe) os << "mqe_t does not hold mqe; ";
		if (ez.mte_q >= 0 && ref.at(ref.tl - 1, ez.mte_q) != ez.mte) os << "mte_q does not hold mte; ";
		const bool want_reach = ref.mqe + end_bonus > ref.max;
		if (end_bonus >= 0 && !!ez.reach_end != want_reach) os << "reach_end " << ez.reach_end << " != expected " << want_reach << "; ";
	} else if (ez.score != ref.score) {
		os << "score " << ez.score << " != ref " << ref.score << "; ";
	}
	if (ez.n_cigar > 0) {
		int s, qe, te;
		if (!rescore(ez.cigar, ez.n_cigar, qs, ts, sc, &s, &qe, &te)) {
			os << "CIGAR leaves the matrix; ";
		} else {
			const int want = !extension ? ref.score : ez.reach_end ? ez.mqe : (int)ez.max;
			if (s != want) os << "CIGAR rescore " << s << " != " << want << "; ";
			if (ref.at(te, qe) != s) os << "CIGAR path score " << s << " is not optimal at its end cell (ref " << ref.at(te, qe) << "); ";
			if (!extension && (qe != ref.ql - 1 || te != ref.tl - 1)) os << "global CIGAR does not reach both ends; ";
		}
	}
	return os.str();
}

inline std::vector<uint8_t> randomSeq(std::mt19937& rng, int n, double n_frac)
{
	std::uniform_real_distribution<double> u(0., 1.);
	std::vector<uint8_t> s(n);
	for (auto& c : s) c = u(rng) < n_frac ? 4 : (uint8_t)(rng() & 3);
	return s;
}

// Copy of s with substitutions, deletions and insertions at rate div (split 60/20/20).
inline std::vector<uint8_t> mutate(std::mt19937& rng, const std::vector<uint8_t>& s, double div)
{
	std::uniform_real_distribution<double> u(0., 1.);
	std::vector<uint8_t> out;
	for (uint8_t c : s) {
		const double x = u(rng);
		if (x < div * 0.6)
			out.push_back((uint8_t)((c + 1 + rng() % 3) & 3));
		else if (x < div * 0.8)
			continue;
		else if (x < div)
			out.push_back(c), out.push_back((uint8_t)(rng() & 3));
		else
			out.push_back(c);
	}
	if (out.empty()) out.push_back(0);
	return out;
}

} // namespace ksw_ref

#endif // TEST_KSW_REFERENCE_H
