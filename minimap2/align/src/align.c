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

#include <assert.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include "align_priv.h"
#include "misc.h"
#include "index.h"
#include "ksw2.h"
#include "kalloc.h"
#include "khash.h"
#include "mm_log.h"
#include "mm_profiler.h"
#include "mm_json_dump.h"

#ifdef HAVE_GPU_ALIGNMENT
/* Forward declarations for batched GPU alignment dispatcher (gpu_align_batch.cpp) */
void ksw_extd2_gpu_batch_wrapper(void *km, int qlen, const uint8_t *query,
                                  int tlen, const uint8_t *target,
                                  int8_t m, const int8_t *mat,
                                  int8_t gapo, int8_t gape,
                                  int8_t gapo2, int8_t gape2,
                                  int w, int zdrop, int end_bonus,
                                  int flag, ksw_extz_t *ez);
void ksw_extd2_gpu_batch_flush(void);

/* Option A — multialign batch API (gpu_align_batch.cpp) */
void ksw_extd2_gpu_multialign_init_batch(int8_t q, int8_t e,
                                          int8_t q2, int8_t e2,
                                          const int8_t *mat,
                                          int zdrop, int end_bonus);
void ksw_extd2_gpu_multialign_submit(void *km, int qlen, const uint8_t *query,
                                      int tlen, const uint8_t *target,
                                      int w, ksw_extz_t *ez);
int  ksw_extd2_gpu_multialign_run(int flag);
const ksw_extz_t *ksw_extd2_gpu_multialign_results(void);
void ksw_extd2_gpu_multialign_reset(void);
#endif

static void ksw_gen_simple_mat(int m, int8_t *mat, int8_t a, int8_t b, int8_t sc_ambi)
{
	int i, j;
	a = a < 0? -a : a;
	b = b > 0? -b : b;
	sc_ambi = sc_ambi > 0? -sc_ambi : sc_ambi;
	for (i = 0; i < m - 1; ++i) {
		for (j = 0; j < m - 1; ++j)
			mat[i * m + j] = i == j? a : b;
		mat[i * m + m - 1] = sc_ambi;
	}
	for (j = 0; j < m; ++j)
		mat[(m - 1) * m + j] = sc_ambi;
}

static inline void mm_seq_rev(uint32_t len, uint8_t *seq)
{
	uint32_t i;
	uint8_t t;
	for (i = 0; i < len>>1; ++i)
		t = seq[i], seq[i] = seq[len - 1 - i], seq[len - 1 - i] = t;
}

static inline void update_max_zdrop(int32_t score, int i, int j, int32_t *max, int *max_i, int *max_j, int e, int *max_zdrop, int pos[2][2])
{
	if (score < *max) {
		int li = i - *max_i;
		int lj = j - *max_j;
		int diff = li > lj? li - lj : lj - li;
		int z = *max - score - diff * e;
		if (z > *max_zdrop) {
			*max_zdrop = z;
			pos[0][0] = *max_i, pos[0][1] = i;
			pos[1][0] = *max_j, pos[1][1] = j;
		}
	} else *max = score, *max_i = i, *max_j = j;
}

static int mm_test_zdrop(void *km, const mm_mapopt_t *opt, const uint8_t *qseq, const uint8_t *tseq, uint32_t n_cigar, uint32_t *cigar, const int8_t *mat)
{
	uint32_t k;
	int32_t score = 0, max = INT32_MIN, max_i = -1, max_j = -1, i = 0, j = 0, max_zdrop = 0;
	int pos[2][2] = {{-1, -1}, {-1, -1}}, q_len, t_len;

	// find the score and the region where score drops most along diagonal
	for (k = 0, score = 0; k < n_cigar; ++k) {
		uint32_t l, op = cigar[k]&0xf, len = cigar[k]>>4;
		if (op == MM_CIGAR_MATCH) {
			for (l = 0; l < len; ++l) {
				score += mat[tseq[i + l] * 5 + qseq[j + l]];
				update_max_zdrop(score, i+l, j+l, &max, &max_i, &max_j, opt->e, &max_zdrop, pos);
			}
			i += len, j += len;
		} else if (op == MM_CIGAR_INS || op == MM_CIGAR_DEL || op == MM_CIGAR_N_SKIP) {
			score -= opt->q + opt->e * len;
			if (op == MM_CIGAR_INS) j += len;
			else i += len;
			update_max_zdrop(score, i, j, &max, &max_i, &max_j, opt->e, &max_zdrop, pos);
		}
	}

	// test if there is an inversion in the most dropped region
	q_len = pos[1][1] - pos[1][0], t_len = pos[0][1] - pos[0][0];
	if (!(opt->flag&(MM_F_SPLICE|MM_F_SR|MM_F_FOR_ONLY|MM_F_REV_ONLY)) && max_zdrop > opt->zdrop_inv && q_len < opt->max_gap && t_len < opt->max_gap) {
		uint8_t *qseq2;
		void *qp;
		int q_off, t_off;
		qseq2 = (uint8_t*)kmalloc(km, q_len);
		for (i = 0; i < q_len; ++i) {
			int c = qseq[pos[1][1] - i - 1];
			qseq2[i] = c >= 4? 4 : 3 - c;
		}
		qp = ksw_ll_qinit(km, 2, q_len, qseq2, 5, mat);
		score = ksw_ll_i16(qp, t_len, tseq + pos[0][0], opt->q, opt->e, &q_off, &t_off);
		kfree(km, qseq2);
		kfree(km, qp);
		if (score >= opt->min_chain_score * opt->a && score >= opt->min_dp_max)
			return 2; // there is a potential inversion
	}
	return max_zdrop > opt->zdrop? 1 : 0;
}

static void mm_fix_cigar(mm_reg1_t *r, const uint8_t *qseq, const uint8_t *tseq, int *qshift, int *tshift)
{
	mm_extra_t *p = r->p;
	int32_t toff = 0, qoff = 0, to_shrink = 0;
	uint32_t k;
	*qshift = *tshift = 0;
	if (p->n_cigar <= 1) return;
	for (k = 0; k < p->n_cigar; ++k) { // indel left alignment
		uint32_t op = p->cigar[k]&0xf, len = p->cigar[k]>>4;
		if (len == 0) to_shrink = 1;
		if (op == MM_CIGAR_MATCH) {
			toff += len, qoff += len;
		} else if (op == MM_CIGAR_INS || op == MM_CIGAR_DEL) {
			if (k > 0 && k < p->n_cigar - 1 && (p->cigar[k-1]&0xf) == 0 && (p->cigar[k+1]&0xf) == 0) {
				int l, prev_len = p->cigar[k-1] >> 4;
				if (op == MM_CIGAR_INS) {
					for (l = 0; l < prev_len; ++l)
						if (qseq[qoff - 1 - l] != qseq[qoff + len - 1 - l])
							break;
				} else {
					for (l = 0; l < prev_len; ++l)
						if (tseq[toff - 1 - l] != tseq[toff + len - 1 - l])
							break;
				}
				if (l > 0)
					p->cigar[k-1] -= l<<4, p->cigar[k+1] += l<<4, qoff -= l, toff -= l;
				if (l == prev_len) to_shrink = 1;
			}
			if (op == MM_CIGAR_INS) qoff += len;
			else toff += len;
		} else if (op == MM_CIGAR_N_SKIP) {
			toff += len;
		}
	}
	assert(qoff == r->qe - r->qs && toff == r->re - r->rs);
	for (k = 0; k < p->n_cigar - 2; ++k) { // fix CIGAR like 5I6D7I
		if ((p->cigar[k]&0xf) > 0 && (p->cigar[k]&0xf) + (p->cigar[k+1]&0xf) == 3) {
			uint32_t l, s[3] = {0,0,0};
			for (l = k; l < p->n_cigar; ++l) { // count number of adjacent I and D
				uint32_t op = p->cigar[l]&0xf;
				if (op == MM_CIGAR_INS || op == MM_CIGAR_DEL || p->cigar[l]>>4 == 0)
					s[op] += p->cigar[l] >> 4;
				else break;
			}
			if (s[1] > 0 && s[2] > 0 && l - k > 2) { // turn to a single I and a single D
				p->cigar[k]   = s[1]<<4|MM_CIGAR_INS;
				p->cigar[k+1] = s[2]<<4|MM_CIGAR_DEL;
				for (k += 2; k < l; ++k)
					p->cigar[k] &= 0xf;
				to_shrink = 1;
			}
			k = l;
		}
	}
	if (to_shrink) { // squeeze out zero-length operations
		int32_t l = 0;
		for (k = 0; k < p->n_cigar; ++k) // squeeze out zero-length operations
			if (p->cigar[k]>>4 != 0)
				p->cigar[l++] = p->cigar[k];
		p->n_cigar = l;
		for (k = l = 0; k < p->n_cigar; ++k) // merge two adjacent operations if they are the same
			if (k == p->n_cigar - 1 || (p->cigar[k]&0xf) != (p->cigar[k+1]&0xf))
				p->cigar[l++] = p->cigar[k];
			else p->cigar[k+1] += p->cigar[k]>>4<<4; // add length to the next CIGAR operator
		p->n_cigar = l;
	}
	if ((p->cigar[0]&0xf) == MM_CIGAR_INS || (p->cigar[0]&0xf) == MM_CIGAR_DEL) { // get rid of leading I or D
		int32_t l = p->cigar[0] >> 4;
		if ((p->cigar[0]&0xf) == MM_CIGAR_INS) {
			if (r->rev) r->qe -= l;
			else r->qs += l;
			*qshift = l;
		} else r->rs += l, *tshift = l;
		--p->n_cigar;
		memmove(p->cigar, p->cigar + 1, p->n_cigar * 4);
	}
}

static void mm_update_cigar_eqx(mm_reg1_t *r, const uint8_t *qseq, const uint8_t *tseq) // written by @armintoepfer
{
	uint32_t n_EQX = 0;
	uint32_t k, l, m, cap, toff = 0, qoff = 0, n_M = 0;
	mm_extra_t *p;
	if (r->p == 0) return;
	for (k = 0; k < r->p->n_cigar; ++k) {
		uint32_t op = r->p->cigar[k]&0xf, len = r->p->cigar[k]>>4;
		if (op == MM_CIGAR_MATCH) {
			while (len > 0) {
				for (l = 0; l < len && qseq[qoff + l] == tseq[toff + l]; ++l) {} // run of "="; TODO: N<=>N is converted to "="
				if (l > 0) { ++n_EQX; len -= l; toff += l; qoff += l; }

				for (l = 0; l < len && qseq[qoff + l] != tseq[toff + l]; ++l) {} // run of "X"
				if (l > 0) { ++n_EQX; len -= l; toff += l; qoff += l; }
			}
			++n_M;
		} else if (op == MM_CIGAR_INS) {
			qoff += len;
		} else if (op == MM_CIGAR_DEL) {
			toff += len;
		} else if (op == MM_CIGAR_N_SKIP) {
			toff += len;
		}
	}
	// update in-place if we can
	if (n_EQX == n_M) {
		for (k = 0; k < r->p->n_cigar; ++k) {
			uint32_t op = r->p->cigar[k]&0xf, len = r->p->cigar[k]>>4;
			if (op == MM_CIGAR_MATCH) r->p->cigar[k] = len << 4 | MM_CIGAR_EQ_MATCH;
		}
		return;
	}
	// allocate new storage
	cap = r->p->n_cigar + (n_EQX - n_M) + sizeof(mm_extra_t);
	kroundup32(cap);
	p = (mm_extra_t*)calloc(cap, 4);
	memcpy(p, r->p, sizeof(mm_extra_t));
	p->capacity = cap;
	// update cigar while copying
	toff = qoff = m = 0;
	for (k = 0; k < r->p->n_cigar; ++k) {
		uint32_t op = r->p->cigar[k]&0xf, len = r->p->cigar[k]>>4;
		if (op == MM_CIGAR_MATCH) {
			while (len > 0) {
				// match
				for (l = 0; l < len && qseq[qoff + l] == tseq[toff + l]; ++l) {}
				if (l > 0) p->cigar[m++] = l << 4 | MM_CIGAR_EQ_MATCH;
				len -= l;
				toff += l, qoff += l;
				// mismatch
				for (l = 0; l < len && qseq[qoff + l] != tseq[toff + l]; ++l) {}
				if (l > 0) p->cigar[m++] = l << 4 | MM_CIGAR_X_MISMATCH;
				len -= l;
				toff += l, qoff += l;
			}
			continue;
		} else if (op == MM_CIGAR_INS) {
			qoff += len;
		} else if (op == MM_CIGAR_DEL) {
			toff += len;
		} else if (op == MM_CIGAR_N_SKIP) {
			toff += len;
		}
		p->cigar[m++] = r->p->cigar[k];
	}
	p->n_cigar = m;
	free(r->p);
	r->p = p;
}

static void mm_update_extra(mm_reg1_t *r, const uint8_t *qseq, const uint8_t *tseq, const int8_t *mat, int8_t q, int8_t e, int is_eqx, int log_gap)
{
	uint32_t k, l;
	int32_t qshift, tshift, toff = 0, qoff = 0;
	double s = 0.0, max = 0.0;
	mm_extra_t *p = r->p;
	if (p == 0) return;
	mm_fix_cigar(r, qseq, tseq, &qshift, &tshift);
	qseq += qshift, tseq += tshift; // qseq and tseq may be shifted due to the removal of leading I/D
	r->blen = r->mlen = 0;
	for (k = 0; k < p->n_cigar; ++k) {
		uint32_t op = p->cigar[k]&0xf, len = p->cigar[k]>>4;
		if (op == MM_CIGAR_MATCH) {
			int n_ambi = 0, n_diff = 0;
			for (l = 0; l < len; ++l) {
				int cq = qseq[qoff + l], ct = tseq[toff + l];
				if (ct > 3 || cq > 3) ++n_ambi;
				else if (ct != cq) ++n_diff;
				s += mat[ct * 5 + cq];
				if (s < 0) s = 0;
				else max = max > s? max : s;
			}
			r->blen += len - n_ambi, r->mlen += len - (n_ambi + n_diff), p->n_ambi += n_ambi;
			toff += len, qoff += len;
		} else if (op == MM_CIGAR_INS) {
			int n_ambi = 0;
			for (l = 0; l < len; ++l)
				if (qseq[qoff + l] > 3) ++n_ambi;
			r->blen += len - n_ambi, p->n_ambi += n_ambi;
			if (log_gap) s -= q + (double)e * mg_log2(1.0 + len);
			else s -= q + e;
			if (s < 0) s = 0;
			qoff += len;
		} else if (op == MM_CIGAR_DEL) {
			int n_ambi = 0;
			for (l = 0; l < len; ++l)
				if (tseq[toff + l] > 3) ++n_ambi;
			r->blen += len - n_ambi, p->n_ambi += n_ambi;
			if (log_gap) s -= q + (double)e * mg_log2(1.0 + len);
			else s -= q + e;
			if (s < 0) s = 0;
			toff += len;
		} else if (op == MM_CIGAR_N_SKIP) {
			toff += len;
		}
	}
	p->dp_max = (int32_t)(max + .499);
	assert(qoff == r->qe - r->qs && toff == r->re - r->rs);
	if (is_eqx) mm_update_cigar_eqx(r, qseq, tseq); // NB: it has to be called here as changes to qseq and tseq are not returned
}

static void mm_append_cigar(mm_reg1_t *r, uint32_t n_cigar, uint32_t *cigar) // TODO: this calls the libc realloc()
{
	mm_extra_t *p;
	if (n_cigar == 0) return;
	if (r->p == 0) {
		uint32_t capacity = n_cigar + sizeof(mm_extra_t)/4;
		kroundup32(capacity);
		r->p = (mm_extra_t*)calloc(capacity, 4);
		r->p->capacity = capacity;
	} else if (r->p->n_cigar + n_cigar + sizeof(mm_extra_t)/4 > r->p->capacity) {
		r->p->capacity = r->p->n_cigar + n_cigar + sizeof(mm_extra_t)/4;
		kroundup32(r->p->capacity);
		r->p = (mm_extra_t*)realloc(r->p, r->p->capacity * 4);
	}
	p = r->p;
	if (p->n_cigar > 0 && (p->cigar[p->n_cigar-1]&0xf) == (cigar[0]&0xf)) { // same CIGAR op at the boundary
		p->cigar[p->n_cigar-1] += cigar[0]>>4<<4;
		if (n_cigar > 1) memcpy(p->cigar + p->n_cigar, cigar + 1, (n_cigar - 1) * 4);
		p->n_cigar += n_cigar - 1;
	} else {
		memcpy(p->cigar + p->n_cigar, cigar, n_cigar * 4);
		p->n_cigar += n_cigar;
	}
}

static void mm_align_pair(void *km, const mm_mapopt_t *opt, int qlen, const uint8_t *qseq, int tlen, const uint8_t *tseq, const uint8_t *junc, const int8_t *mat, int w, int end_bonus, int zdrop, int flag, ksw_extz_t *ez)
{
	if (mm_dbg_flag & MM_DBG_PRINT_ALN_SEQ) {
		int i;
		mm_log_debug("===> q=(%d,%d), e=(%d,%d), bw=%d, flag=%d, zdrop=%d <===", opt->q, opt->q2, opt->e, opt->e2, w, flag, opt->zdrop);
		for (i = 0; i < tlen; ++i) fputc("ACGTN"[tseq[i]], stderr);
		fputc('\n', stderr);
		for (i = 0; i < qlen; ++i) fputc("ACGTN"[qseq[i]], stderr);
		fputc('\n', stderr);
	}
	if (opt->max_sw_mat > 0 && (int64_t)tlen * qlen > opt->max_sw_mat) {
		ksw_reset_extz(ez);
		ez->zdropped = 1;
	} else if (opt->flag & MM_F_SPLICE)
		ksw_exts2_sse(km, qlen, qseq, tlen, tseq, 5, mat, opt->q, opt->e, opt->q2, opt->noncan, zdrop, opt->junc_bonus, flag, junc, ez);
	else if (opt->q == opt->q2 && opt->e == opt->e2)
#ifdef HAVE_GPU_ALIGNMENT
		if (opt->flag & MM_F_GPU_ALIGN) {
			// printf("calling extz2_gpu kernel\n");
			ksw_extz2_gpu_wrapper(km, qlen, qseq, tlen, tseq, 5, mat, opt->q, opt->e, w, zdrop, end_bonus, flag, ez);
		} else
#endif
		{
			// printf("calling extz2_sse\n");
			ksw_extz2_sse(km, qlen, qseq, tlen, tseq, 5, mat, opt->q, opt->e, w, zdrop, end_bonus, flag, ez);
		}
	else
#ifdef HAVE_GPU_ALIGNMENT
		if (opt->flag & MM_F_GPU_ALIGN) {
			// printf("calling extd2_gpu kernel\n");
			ksw_extd2_gpu_batch_wrapper(km, qlen, qseq, tlen, tseq, 5, mat, opt->q, opt->e, opt->q2, opt->e2, w, zdrop, end_bonus, flag, ez);
		} else
#endif
		{
			// printf("calling extd2_sse\n");
			ksw_extd2_sse(km, qlen, qseq, tlen, tseq, 5, mat, opt->q, opt->e, opt->q2, opt->e2, w, zdrop, end_bonus, flag, ez);
		}
	// if (mm_dbg_flag & MM_DBG_PRINT_ALN_SEQ) {
	// 	int i;
	// 	fprintf(stderr, "score=%d, cigar=", ez->score);
	// 	for (i = 0; i < ez->n_cigar; ++i)
	// 		fprintf(stderr, "%d%c", ez->cigar[i]>>4, MM_CIGAR_STR[ez->cigar[i]&0xf]);
	// 	fprintf(stderr, "\n");
	// }
}

static inline int mm_get_hplen_back(const mm_idx_t *mi, uint32_t rid, uint32_t x)
{
	int64_t i, off0 = mi->seq[rid].offset, off = off0 + x;
	int c = mm_seq4_get(mi->S, off);
	for (i = off - 1; i >= off0; --i)
		if (mm_seq4_get(mi->S, i) != c) break;
	return (int)(off - i);
}

static inline void mm_adjust_minier(const mm_idx_t *mi, uint8_t *const qseq0[2], mm128_t *a, int32_t *r, int32_t *q)
{
	if (mi->flag & MM_I_HPC) {
		const uint8_t *qseq = qseq0[a->x>>63];
		int i, c;
		*q = (int32_t)a->y;
		for (i = *q - 1, c = qseq[*q]; i > 0; --i)
			if (qseq[i] != c) break;
		*q = i + 1;
		c = mm_get_hplen_back(mi, a->x<<1>>33, (int32_t)a->x);
		*r = (int32_t)a->x + 1 - c;
	} else {
		*r = (int32_t)a->x - (mi->k>>1);
		*q = (int32_t)a->y - (mi->k>>1);
	}
}

static int *collect_long_gaps(void *km, int as1, int cnt1, mm128_t *a, int min_gap, int *n_)
{
	int i, n, *K;
	*n_ = 0;
	for (i = 1, n = 0; i < cnt1; ++i) { // count the number of gaps longer than min_gap
		int gap = ((int32_t)a[as1 + i].y - a[as1 + i - 1].y) - ((int32_t)a[as1 + i].x - a[as1 + i - 1].x);
		if (gap < -min_gap || gap > min_gap) ++n;
	}
	if (n <= 1) return 0;
	K = (int*)kmalloc(km, n * sizeof(int));
	for (i = 1, n = 0; i < cnt1; ++i) { // store the positions of long gaps
		int gap = ((int32_t)a[as1 + i].y - a[as1 + i - 1].y) - ((int32_t)a[as1 + i].x - a[as1 + i - 1].x);
		if (gap < -min_gap || gap > min_gap)
			K[n++] = i;
	}
	*n_ = n;
	return K;
}

static void mm_filter_bad_seeds(void *km, int as1, int cnt1, mm128_t *a, int min_gap, int diff_thres, int max_ext_len, int max_ext_cnt)
{
	int max_st, max_en, n, i, k, max, *K;
	K = collect_long_gaps(km, as1, cnt1, a, min_gap, &n);
	if (K == 0) return;
	max = 0, max_st = max_en = -1;
	for (k = 0;; ++k) { // traverse long gaps
		int gap, l, n_ins = 0, n_del = 0, qs, rs, max_diff = 0, max_diff_l = -1;
		if (k == n || k >= max_en) {
			if (max_en > 0)
				for (i = K[max_st]; i < K[max_en]; ++i)
					a[as1 + i].y |= MM_SEED_IGNORE;
			max = 0, max_st = max_en = -1;
			if (k == n) break;
		}
		i = K[k];
		gap = ((int32_t)a[as1 + i].y - (int32_t)a[as1 + i - 1].y) - (int32_t)(a[as1 + i].x - a[as1 + i - 1].x);
		if (gap > 0) n_ins += gap;
		else n_del += -gap;
		qs = (int32_t)a[as1 + i - 1].y;
		rs = (int32_t)a[as1 + i - 1].x;
		for (l = k + 1; l < n && l <= k + max_ext_cnt; ++l) {
			int j = K[l], diff;
			if ((int32_t)a[as1 + j].y - qs > max_ext_len || (int32_t)a[as1 + j].x - rs > max_ext_len) break;
			gap = ((int32_t)a[as1 + j].y - (int32_t)a[as1 + j - 1].y) - (int32_t)(a[as1 + j].x - a[as1 + j - 1].x);
			if (gap > 0) n_ins += gap;
			else n_del += -gap;
			diff = n_ins + n_del - abs(n_ins - n_del);
			if (max_diff < diff)
				max_diff = diff, max_diff_l = l;
		}
		if (max_diff > diff_thres && max_diff > max)
			max = max_diff, max_st = k, max_en = max_diff_l;
	}
	kfree(km, K);
}

static void mm_filter_bad_seeds_alt(void *km, int as1, int cnt1, mm128_t *a, int min_gap, int max_ext)
{
	int n, k, *K;
	K = collect_long_gaps(km, as1, cnt1, a, min_gap, &n);
	if (K == 0) return;
	for (k = 0; k < n;) {
		int i = K[k], l;
		int gap1 = ((int32_t)a[as1 + i].y - (int32_t)a[as1 + i - 1].y) - ((int32_t)a[as1 + i].x - (int32_t)a[as1 + i - 1].x);
		int re1 = (int32_t)a[as1 + i].x;
		int qe1 = (int32_t)a[as1 + i].y;
		gap1 = gap1 > 0? gap1 : -gap1;
		for (l = k + 1; l < n; ++l) {
			int j = K[l], gap2, q_span_pre, rs2, qs2, m;
			if ((int32_t)a[as1 + j].y - qe1 > max_ext || (int32_t)a[as1 + j].x - re1 > max_ext) break;
			gap2 = ((int32_t)a[as1 + j].y - (int32_t)a[as1 + j - 1].y) - (int32_t)(a[as1 + j].x - a[as1 + j - 1].x);
			q_span_pre = a[as1 + j - 1].y >> 32 & 0xff;
			rs2 = (int32_t)a[as1 + j - 1].x + q_span_pre;
			qs2 = (int32_t)a[as1 + j - 1].y + q_span_pre;
			m = rs2 - re1 < qs2 - qe1? rs2 - re1 : qs2 - qe1;
			gap2 = gap2 > 0? gap2 : -gap2;
			if (m > gap1 + gap2) break;
			re1 = (int32_t)a[as1 + j].x;
			qe1 = (int32_t)a[as1 + j].y;
			gap1 = gap2;
		}
		if (l > k + 1) {
			int j, end = K[l - 1];
			for (j = K[k]; j < end; ++j)
				a[as1 + j].y |= MM_SEED_IGNORE;
			a[as1 + end].y |= MM_SEED_LONG_JOIN;
		}
		k = l;
	}
	kfree(km, K);
}

static void mm_fix_bad_ends(const mm_reg1_t *r, const mm128_t *a, int bw, int min_match, int32_t *as, int32_t *cnt)
{
	int32_t i, l, m;
	*as = r->as, *cnt = r->cnt;
	if (r->cnt < 3) return;
	m = l = a[r->as].y >> 32 & 0xff;
	for (i = r->as + 1; i < r->as + r->cnt - 1; ++i) {
		int32_t lq, lr, min, max;
		int32_t q_span = a[i].y >> 32 & 0xff;
		if (a[i].y & MM_SEED_LONG_JOIN) break;
		lr = (int32_t)a[i].x - (int32_t)a[i-1].x;
		lq = (int32_t)a[i].y - (int32_t)a[i-1].y;
		min = lr < lq? lr : lq;
		max = lr > lq? lr : lq;
		if (max - min > l >> 1) *as = i;
		l += min;
		m += min < q_span? min : q_span;
		if (l >= bw << 1 || (m >= min_match && m >= bw) || m >= r->mlen >> 1) break;
	}
	*cnt = r->as + r->cnt - *as;
	m = l = a[r->as + r->cnt - 1].y >> 32 & 0xff;
	for (i = r->as + r->cnt - 2; i > *as; --i) {
		int32_t lq, lr, min, max;
		int32_t q_span = a[i+1].y >> 32 & 0xff;
		if (a[i+1].y & MM_SEED_LONG_JOIN) break;
		lr = (int32_t)a[i+1].x - (int32_t)a[i].x;
		lq = (int32_t)a[i+1].y - (int32_t)a[i].y;
		min = lr < lq? lr : lq;
		max = lr > lq? lr : lq;
		if (max - min > l >> 1) *cnt = i + 1 - *as;
		l += min;
		m += min < q_span? min : q_span;
		if (l >= bw << 1 || (m >= min_match && m >= bw) || m >= r->mlen >> 1) break;
	}
}

static void mm_max_stretch(const mm_reg1_t *r, const mm128_t *a, int32_t *as, int32_t *cnt)
{
	int32_t i, score, max_score, len, max_i, max_len;

	*as = r->as, *cnt = r->cnt;
	if (r->cnt < 2) return;

	max_score = -1, max_i = -1, max_len = 0;
	score = a[r->as].y >> 32 & 0xff, len = 1;
	for (i = r->as + 1; i < r->as + r->cnt; ++i) {
		int32_t lq, lr, q_span;
		q_span = a[i].y >> 32 & 0xff;
		lr = (int32_t)a[i].x - (int32_t)a[i-1].x;
		lq = (int32_t)a[i].y - (int32_t)a[i-1].y;
		if (lq == lr) {
			score += lq < q_span? lq : q_span;
			++len;
		} else {
			if (score > max_score)
				max_score = score, max_len = len, max_i = i - len;
			score = q_span, len = 1;
		}
	}
	if (score > max_score)
		max_score = score, max_len = len, max_i = i - len;
	*as = max_i, *cnt = max_len;
}

static int mm_seed_ext_score(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, const int8_t mat[25], int qlen, uint8_t *qseq0[2], const mm128_t *a)
{
	uint8_t *qseq, *tseq;
	int q_span = a->y>>32&0xff, qs, qe, rs, re, rid, score, q_off, t_off, ext_len = opt->anchor_ext_len;
	void *qp;
	rid = a->x<<1>>33;
	re = (uint32_t)a->x + 1, rs = re - q_span;
	qe = (uint32_t)a->y + 1, qs = qe - q_span;
	rs = rs - ext_len > 0? rs - ext_len : 0;
	qs = qs - ext_len > 0? qs - ext_len : 0;
	re = re + ext_len < (int32_t)mi->seq[rid].len? re + ext_len : mi->seq[rid].len;
	qe = qe + ext_len < qlen? qe + ext_len : qlen;
	tseq = (uint8_t*)kmalloc(km, re - rs);
	if (opt->flag & MM_F_QSTRAND) {
		qseq = qseq0[0] + qs;
		mm_idx_getseq2(mi, a->x>>63, rid, rs, re, tseq);
	} else {
		qseq = qseq0[a->x>>63] + qs;
		mm_idx_getseq(mi, rid, rs, re, tseq);
	}
	qp = ksw_ll_qinit(km, 2, qe - qs, qseq, 5, mat);
	score = ksw_ll_i16(qp, re - rs, tseq, opt->q, opt->e, &q_off, &t_off);
	kfree(km, tseq);
	kfree(km, qp);
	return score;
}

static void mm_fix_bad_ends_splice(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, const mm_reg1_t *r, const int8_t mat[25], int qlen, uint8_t *qseq0[2], const mm128_t *a, int *as1, int *cnt1)
{ // this assumes a very crude k-mer based mode; it is not necessary to use a good model just for filtering bounary exons
	int score;
	double log_gap;
	*as1 = r->as, *cnt1 = r->cnt;
	if (r->cnt < 3) return;
	log_gap = log((int32_t)a[r->as + 1].x - (int32_t)a[r->as].x);
	if ((a[r->as].y>>32&0xff) < log_gap + opt->anchor_ext_shift) {
		score = mm_seed_ext_score(km, opt, mi, mat, qlen, qseq0, &a[r->as]);
		if ((double)score / mat[0] < log_gap + opt->anchor_ext_shift) // a more exact format is "score < log_4(gap) + shift"
			++(*as1), --(*cnt1);
	}
	log_gap = log((int32_t)a[r->as + r->cnt - 1].x - (int32_t)a[r->as + r->cnt - 2].x);
	if ((a[r->as + r->cnt - 1].y>>32&0xff) < log_gap + opt->anchor_ext_shift) {
		score = mm_seed_ext_score(km, opt, mi, mat, qlen, qseq0, &a[r->as + r->cnt - 1]);
		if ((double)score / mat[0] < log_gap + opt->anchor_ext_shift)
			--(*cnt1);
	}
}

#ifdef HAVE_GPU_ALIGNMENT
/* Per-gap metadata for cross-read GPU batching. */
typedef struct {
	int32_t rs, qs, re, qe;
	int bw1, a_idx;
} GapMeta;

/* Per-region state spanning all 4 GPU alignment phases.
 * Created by mm_align1_gpu_submit; freed by caller after mm_align1_gpu_finish. */
typedef struct {
	/* Gap state (allocated and freed by submit/finish helpers) */
	GapMeta   *gmeta;
	ksw_extz_t *ez_arr;
	int        *zdrop_codes;
	int         n_gaps;
	int         n_sp1, n_sp2;
	/* Working coordinates — updated by finish */
	int32_t     re1, qe1;
	int         dropped;
	/* Pre-GPU setup state — needed by zdrop/finish phases */
	int32_t     as1, cnt1;
	int         extra_flag;
	int         rev, rid;
	/* Back-references */
	void           *km;
	const mm_mapopt_t *opt;
	const mm_idx_t    *mi;
	int                qlen;
	uint8_t          **qseq0;
	mm_reg1_t         *r, *r2;
	int                n_a;
	mm128_t           *a;
} GpuAlignState;

/* Full per-region state for cross-read batching.
 * Holds pre-GPU setup state so the finalize phase can run right extension.
 * Created by mm_align1_setup; freed by mm_align1_finalize. */
typedef struct {
	/* Fields mirroring mm_align1 locals needed after GPU phases */
	int32_t     rs1, qs1;
	int32_t     re0, qe0;
	int32_t     re1, qe1;
	int32_t     bw, bw_long;
	int32_t     rs, qs;         /* first-anchor positions (start of gap fill) */
	int32_t     re_last, qe_last; /* last-anchor positions (start of right ext) */
	int32_t     as1, cnt1;
	int         extra_flag;
	int         rev, rid;
	int         dropped;
	int         is_sr, is_splice;
	int8_t      mat[25];
	/* GPU sub-state (null if no GPU gaps) */
	GpuAlignState *gpu;
	/* Back-references */
	void           *km;
	const mm_mapopt_t *opt;
	const mm_idx_t    *mi;
	int                qlen;
	uint8_t          **qseq0;
	mm_reg1_t         *r, *r2;
	int                n_a;
	mm128_t           *a;
	ksw_extz_t        *ez;
	int                splice_flag;
	/* rs0 for tseq/junc re-allocation in finalize */
	int32_t            rs0_orig;
} Mm1RegionState;

/* ---- Phase 1: collect gaps + submit first-pass alignments (no run) ----
 * tseq_buf/junc_buf: caller-provided scratch buffers sized >= re0-rs0, or NULL
 * to have the function allocate/free per-gap internally. */
static int mm_align1_gpu_submit(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi,
                                 int qlen, uint8_t *qseq0[2],
                                 mm_reg1_t *r, mm_reg1_t *r2, int n_a, mm128_t *a,
                                 int extra_flag, int rev, int rid,
                                 int32_t as1, int32_t cnt1,
                                 int32_t rs, int32_t qs,
                                 uint8_t *tseq_buf, uint8_t *junc_buf,
                                 int8_t *mat, int bw_long,
                                 GpuAlignState **out_state)
{
	GpuAlignState *st = (GpuAlignState*)kmalloc(km, sizeof(GpuAlignState));
	st->gmeta      = (GapMeta*)kmalloc(km, cnt1 * sizeof(GapMeta));
	st->ez_arr     = (ksw_extz_t*)kcalloc(km, cnt1, sizeof(ksw_extz_t));
	st->zdrop_codes = (int*)kcalloc(km, cnt1, sizeof(int));
	st->n_gaps     = 0;
	st->km = km; st->opt = opt; st->mi = mi; st->qlen = qlen;
	st->qseq0 = qseq0; st->r = r; st->r2 = r2; st->n_a = n_a; st->a = a;
	st->extra_flag = extra_flag; st->rev = rev; st->rid = rid;
	st->as1 = as1; st->cnt1 = cnt1;

	uint8_t *qseq;
	int32_t i, rs2 = rs, qs2 = qs;
	int32_t re = 0, qe = 0;

	for (i = 1; i < cnt1; ++i) {
		if ((a[as1+i].y & (MM_SEED_IGNORE|MM_SEED_TANDEM)) && i != cnt1-1) continue;
		mm_adjust_minier(mi, qseq0, &a[as1+i], &re, &qe);
		if (i == cnt1-1 || (a[as1+i].y&MM_SEED_LONG_JOIN) ||
		    (qe-qs2 >= opt->min_ksw_len && re-rs2 >= opt->min_ksw_len)) {
			int bw1 = bw_long;
			uint8_t *tseq_local = tseq_buf, *junc_local = junc_buf;
			int need_free = 0;
			if (!tseq_local) {
				tseq_local = (uint8_t*)kmalloc(km, re-rs2);
				junc_local = (uint8_t*)kmalloc(km, re-rs2);
				need_free = 1;
			}
			if (a[as1+i].y & MM_SEED_LONG_JOIN)
				bw1 = qe-qs2 > re-rs2 ? qe-qs2 : re-rs2;
			if (opt->flag & MM_F_QSTRAND) {
				qseq = &qseq0[0][qs2];
				mm_idx_getseq2(mi, rev, rid, rs2, re, tseq_local);
			} else {
				qseq = &qseq0[rev][qs2];
				mm_idx_getseq(mi, rid, rs2, re, tseq_local);
			}
			st->gmeta[st->n_gaps].rs  = rs2; st->gmeta[st->n_gaps].qs  = qs2;
			st->gmeta[st->n_gaps].re  = re;  st->gmeta[st->n_gaps].qe  = qe;
			st->gmeta[st->n_gaps].bw1 = bw1; st->gmeta[st->n_gaps].a_idx = i;
			ksw_extd2_gpu_multialign_submit(km, qe-qs2, qseq, re-rs2, tseq_local, bw1,
			                                &st->ez_arr[st->n_gaps]);
			st->n_gaps++;
			rs2 = re; qs2 = qe;
			if (need_free) { kfree(km, tseq_local); kfree(km, junc_local); }
		}
	}
	st->re1 = re; st->qe1 = qe;
	st->dropped = 0; st->n_sp1 = 0; st->n_sp2 = 0;
	*out_state = st;
	return st->n_gaps;
}

/* ---- Phase 2a: zdrop check + submit zdrop1 gaps (no run) ----
 * tseq/junc: caller-provided scratch buffers (>= max gap size), or NULL to
 * allocate/free per-gap internally. */
static void mm_align1_gpu_zdrop1_submit(GpuAlignState *st,
                                         uint8_t *tseq, uint8_t *junc,
                                         int8_t *mat)
{
	void *km             = st->km;
	const mm_mapopt_t *opt = st->opt;
	const mm_idx_t *mi   = st->mi;
	uint8_t **qseq0      = st->qseq0;
	int rev = st->rev, rid = st->rid;
	uint8_t *qseq;
	int g;

	st->n_sp1 = 0;
	for (g = 0; g < st->n_gaps; g++) {
		GapMeta *gm = &st->gmeta[g];
		uint8_t *tseq_local = tseq, *junc_local = junc;
		int need_free = 0;
		if (!tseq_local) {
			tseq_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
			junc_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
			need_free = 1;
		}
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][gm->qs];
			mm_idx_getseq2(mi, rev, rid, gm->rs, gm->re, tseq_local);
		} else {
			qseq = &qseq0[rev][gm->qs];
			mm_idx_getseq(mi, rid, gm->rs, gm->re, tseq_local);
		}
		mm_idx_bed_junc(mi, rid, gm->rs, gm->re, junc_local);
		st->zdrop_codes[g] = mm_test_zdrop(km, opt, qseq, tseq_local,
		                                   st->ez_arr[g].n_cigar, st->ez_arr[g].cigar, mat);
		if (st->zdrop_codes[g] == 1) {
			if (st->ez_arr[g].n_cigar > 0) {
				kfree(km, st->ez_arr[g].cigar);
				st->ez_arr[g].cigar = NULL;
				st->ez_arr[g].n_cigar = 0; st->ez_arr[g].m_cigar = 0;
			}
			ksw_extd2_gpu_multialign_submit(km, gm->qe-gm->qs, qseq,
			                                gm->re-gm->rs, tseq_local, gm->bw1, &st->ez_arr[g]);
			st->n_sp1++;
		}
		if (need_free) { kfree(km, tseq_local); kfree(km, junc_local); }
	}
}

/* ---- Phase 2b: submit zdrop2 (inversion zdrop) gaps (no run) ----
 * tseq/junc: caller-provided scratch buffers, or NULL to allocate per-gap. */
static void mm_align1_gpu_zdrop2_submit(GpuAlignState *st,
                                         uint8_t *tseq, uint8_t *junc,
                                         int8_t *mat)
{
	void *km             = st->km;
	const mm_mapopt_t *opt = st->opt;
	const mm_idx_t *mi   = st->mi;
	uint8_t **qseq0      = st->qseq0;
	int rev = st->rev, rid = st->rid;
	uint8_t *qseq;
	int g;

	st->n_sp2 = 0;
	for (g = 0; g < st->n_gaps; g++) {
		if (st->zdrop_codes[g] != 2) continue;
		GapMeta *gm = &st->gmeta[g];
		uint8_t *tseq_local = tseq, *junc_local = junc;
		int need_free = 0;
		if (!tseq_local) {
			tseq_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
			junc_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
			need_free = 1;
		}
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][gm->qs];
			mm_idx_getseq2(mi, rev, rid, gm->rs, gm->re, tseq_local);
		} else {
			qseq = &qseq0[rev][gm->qs];
			mm_idx_getseq(mi, rid, gm->rs, gm->re, tseq_local);
		}
		if (st->ez_arr[g].n_cigar > 0) {
			kfree(km, st->ez_arr[g].cigar);
			st->ez_arr[g].cigar = NULL;
			st->ez_arr[g].n_cigar = 0; st->ez_arr[g].m_cigar = 0;
		}
		ksw_extd2_gpu_multialign_submit(km, gm->qe-gm->qs, qseq,
		                                gm->re-gm->rs, tseq_local, gm->bw1, &st->ez_arr[g]);
		st->n_sp2++;
		if (need_free) { kfree(km, tseq_local); kfree(km, junc_local); }
	}
}

/* ---- Phase 4: CIGAR accumulation + z-drop finalization ---- */
static void mm_align1_gpu_finish(GpuAlignState *st)
{
	void *km             = st->km;
	const mm_mapopt_t *opt = st->opt;
	mm_reg1_t *r         = st->r;
	mm_reg1_t *r2        = st->r2;
	mm128_t *a           = st->a;
	int32_t as1 = st->as1;
	int g;

	for (g = 0; g < st->n_gaps; g++) {
		GapMeta    *gm  = &st->gmeta[g];
		ksw_extz_t *ez_g = &st->ez_arr[g];
		int j;

		if (ez_g->n_cigar > 0)
			mm_append_cigar(r, ez_g->n_cigar, ez_g->cigar);
		if (ez_g->zdropped) {
			if (!r->p) {
				uint32_t capacity = sizeof(mm_extra_t)/4;
				kroundup32(capacity);
				r->p = (mm_extra_t*)calloc(capacity, 4);
				r->p->capacity = capacity;
			}
			for (j = gm->a_idx - 1; j >= 0; --j)
				if ((int32_t)a[as1+j].x <= gm->rs + ez_g->max_t) break;
			st->dropped = 1;
			if (j < 0) j = 0;
			r->p->dp_score += ez_g->max;
			st->re1 = gm->rs + (ez_g->max_t + 1);
			st->qe1 = gm->qs + (ez_g->max_q + 1);
			if (st->cnt1 - (j + 1) >= opt->min_cnt) {
				mm_split_reg(r, r2, as1 + j + 1 - r->as, st->qlen, a,
				             !!(opt->flag & MM_F_QSTRAND));
				if (st->zdrop_codes[g] == 2) r2->split_inv = 1;
			}
			break;
		} else {
			r->p->dp_score += ez_g->score;
			st->re1 = gm->re; st->qe1 = gm->qe;
		}
	}

	kfree(km, st->gmeta);   st->gmeta = NULL;
	kfree(km, st->ez_arr);  st->ez_arr = NULL;
	kfree(km, st->zdrop_codes); st->zdrop_codes = NULL;
	/* Caller must kfree(km, st) after reading re1/qe1/dropped */
}
/* ---- mm_align1_setup: pre-GPU setup + left extension ----
 * Returns 1 if GPU alignment should proceed (GPU flag set, not SR, dual-affine).
 * Returns 0 if the caller should fall back to CPU alignment.
 * Allocates state->km memory for tseq/junc; the finalize phase frees them. */
static int mm_align1_setup(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi,
                            int qlen, uint8_t *qseq0[2],
                            mm_reg1_t *r, mm_reg1_t *r2, int n_a, mm128_t *a,
                            ksw_extz_t *ez, int splice_flag,
                            Mm1RegionState *st)
{
	int is_sr = !!(opt->flag & MM_F_SR), is_splice = !!(opt->flag & MM_F_SPLICE);
	int32_t rid = a[r->as].x<<1>>33, rev = (int)(a[r->as].x>>63);
	int32_t as1, cnt1;
	uint8_t *tseq, *qseq, *junc;
	int32_t i, l, bw, bw_long, extra_flag = 0;
	int32_t rs0, re0, qs0, qe0;
	int32_t rs, re, qs, qe;
	int32_t rs1 = 0, qs1 = 0, re1, qe1;
	int8_t mat[25];

	if (is_sr) assert(!(mi->flag & MM_I_HPC));
	r2->cnt = 0;
	if (r->cnt == 0) return 0;

	ksw_gen_simple_mat(5, mat, opt->a, opt->b, opt->sc_ambi);
	bw = (int)(opt->bw * 1.5 + 1.);
	bw_long = (int)(opt->bw_long * 1.5 + 1.);
	if (bw_long < bw) bw_long = bw;

	if (is_sr && !(mi->flag & MM_I_HPC)) {
		mm_max_stretch(r, a, &as1, &cnt1);
		rs = (int32_t)a[as1].x + 1 - (int32_t)(a[as1].y>>32&0xff);
		qs = (int32_t)a[as1].y + 1 - (int32_t)(a[as1].y>>32&0xff);
		re = (int32_t)a[as1+cnt1-1].x + 1;
		qe = (int32_t)a[as1+cnt1-1].y + 1;
	} else {
		if (!(opt->flag & MM_F_NO_END_FLT)) {
			if (is_splice)
				mm_fix_bad_ends_splice(km, opt, mi, r, mat, qlen, qseq0, a, &as1, &cnt1);
			else
				mm_fix_bad_ends(r, a, opt->bw, opt->min_chain_score * 2, &as1, &cnt1);
		} else as1 = r->as, cnt1 = r->cnt;
		mm_filter_bad_seeds(km, as1, cnt1, a, 10, 40, opt->max_gap>>1, 10);
		mm_filter_bad_seeds_alt(km, as1, cnt1, a, 30, opt->max_gap>>1);
		mm_adjust_minier(mi, qseq0, &a[as1], &rs, &qs);
		mm_adjust_minier(mi, qseq0, &a[as1 + cnt1 - 1], &re, &qe);
	}
	assert(cnt1 > 0);

	if (is_splice) {
		if (splice_flag & MM_F_SPLICE_FOR) extra_flag |= rev? KSW_EZ_SPLICE_REV : KSW_EZ_SPLICE_FOR;
		if (splice_flag & MM_F_SPLICE_REV) extra_flag |= rev? KSW_EZ_SPLICE_FOR : KSW_EZ_SPLICE_REV;
		if (opt->flag & MM_F_SPLICE_FLANK) extra_flag |= KSW_EZ_SPLICE_FLANK;
	}

	if (is_sr) {
		qs0 = 0; qe0 = qlen;
		l = qs;
		l += l * opt->a + opt->end_bonus > opt->q? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		rs0 = rs - l > 0? rs - l : 0;
		l = qlen - qe;
		l += l * opt->a + opt->end_bonus > opt->q? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		re0 = re + l < (int32_t)mi->seq[rid].len? re + l : mi->seq[rid].len;
	} else {
		rs0 = (int32_t)a[r->as].x + 1 - (int32_t)(a[r->as].y>>32&0xff);
		qs0 = (int32_t)a[r->as].y + 1 - (int32_t)(a[r->as].y>>32&0xff);
		if (rs0 < 0) rs0 = 0;
		assert(qs0 >= 0);
		rs1 = qs1 = 0;
		for (i = r->as - 1, l = 0; i >= 0 && a[i].x>>32 == a[r->as].x>>32; --i) {
			int32_t x = (int32_t)a[i].x + 1 - (int32_t)(a[i].y>>32&0xff);
			int32_t y = (int32_t)a[i].y + 1 - (int32_t)(a[i].y>>32&0xff);
			if (x < rs0 && y < qs0) {
				if (++l > opt->min_cnt) {
					l = rs0 - x > qs0 - y? rs0 - x : qs0 - y;
					rs1 = rs0 - l; qs1 = qs0 - l;
					if (rs1 < 0) rs1 = 0;
					break;
				}
			}
		}
		if (qs > 0 && rs > 0) {
			l = qs < opt->max_gap? qs : opt->max_gap;
			qs1 = qs1 > qs - l? qs1 : qs - l;
			qs0 = qs0 < qs1? qs0 : qs1;
			l += l * opt->a > opt->q? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap? l : opt->max_gap;
			l = l < rs? l : rs;
			rs1 = rs1 > rs - l? rs1 : rs - l;
			rs0 = rs0 < rs1? rs0 : rs1;
			rs0 = rs0 < rs? rs0 : rs;
		} else rs0 = rs, qs0 = qs;
		re0 = (int32_t)a[r->as + r->cnt - 1].x + 1;
		qe0 = (int32_t)a[r->as + r->cnt - 1].y + 1;
		re1 = mi->seq[rid].len; qe1 = qlen;
		for (i = r->as + r->cnt, l = 0; i < n_a && a[i].x>>32 == a[r->as].x>>32; ++i) {
			int32_t x = (int32_t)a[i].x + 1;
			int32_t y = (int32_t)a[i].y + 1;
			if (x > re0 && y > qe0) {
				if (++l > opt->min_cnt) {
					l = x - re0 > y - qe0? x - re0 : y - qe0;
					re1 = re0 + l; qe1 = qe0 + l;
					break;
				}
			}
		}
		if (qe < qlen && re < (int32_t)mi->seq[rid].len) {
			l = qlen - qe < opt->max_gap? qlen - qe : opt->max_gap;
			qe1 = qe1 < qe + l? qe1 : qe + l;
			qe0 = qe0 > qe1? qe0 : qe1;
			l += l * opt->a > opt->q? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap? l : opt->max_gap;
			l = l < (int32_t)mi->seq[rid].len - re? l : mi->seq[rid].len - re;
			re1 = re1 < re + l? re1 : re + l;
			re0 = re0 > re1? re0 : re1;
		} else re0 = re, qe0 = qe;
	}
	if (a[r->as].y & MM_SEED_SELF) {
		int max_ext = r->qs > r->rs? r->qs - r->rs : r->rs - r->qs;
		if (r->rs - rs0 > max_ext) rs0 = r->rs - max_ext;
		if (r->qs - qs0 > max_ext) qs0 = r->qs - max_ext;
		max_ext = r->qe > r->re? r->qe - r->re : r->re - r->qe;
		if (re0 - r->re > max_ext) re0 = r->re + max_ext;
		if (qe0 - r->qe > max_ext) qe0 = r->qe + max_ext;
	}

	assert(re0 > rs0);
	tseq = (uint8_t*)kmalloc(km, re0 - rs0);
	junc = (uint8_t*)kmalloc(km, re0 - rs0);

	/* Left extension */
	if (qs > 0 && rs > 0) {
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][qs0];
			mm_idx_getseq2(mi, rev, rid, rs0, rs, tseq);
		} else {
			qseq = &qseq0[rev][qs0];
			mm_idx_getseq(mi, rid, rs0, rs, tseq);
		}
		mm_idx_bed_junc(mi, rid, rs0, rs, junc);
		mm_seq_rev(qs - qs0, qseq);
		mm_seq_rev(rs - rs0, tseq);
		mm_seq_rev(rs - rs0, junc);
		mm_align_pair(km, opt, qs - qs0, qseq, rs - rs0, tseq, junc, mat, bw,
		              opt->end_bonus, r->split_inv? opt->zdrop_inv : opt->zdrop,
		              extra_flag|KSW_EZ_EXTZ_ONLY|KSW_EZ_RIGHT|KSW_EZ_REV_CIGAR, ez);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		rs1 = rs - (ez->reach_end? ez->mqe_t + 1 : ez->max_t + 1);
		qs1 = qs - (ez->reach_end? qs - qs0 : ez->max_q + 1);
		mm_seq_rev(qs - qs0, qseq);
	} else { rs1 = rs; qs1 = qs; }
	re1 = rs; qe1 = qs;
	assert(qs1 >= 0 && rs1 >= 0);

	/* Free temporary tseq/junc — will be re-allocated in finalize */
	kfree(km, tseq);
	kfree(km, junc);

	/* Populate state for subsequent phases */
	memcpy(st->mat, mat, 25);
	st->rs1 = rs1; st->qs1 = qs1;
	st->re0 = re0; st->qe0 = qe0;
	st->re1 = re1; st->qe1 = qe1;
	st->bw = bw; st->bw_long = bw_long;
	st->rs = rs; st->qs = qs;
	st->re_last = re; st->qe_last = qe;   /* last anchor — start of right ext */
	st->as1 = as1; st->cnt1 = cnt1;
	st->extra_flag = extra_flag;
	st->rev = rev; st->rid = rid;
	st->dropped = 0;
	st->is_sr = is_sr; st->is_splice = is_splice;
	st->gpu = NULL;
	st->km = km; st->opt = opt; st->mi = mi; st->qlen = qlen;
	st->qseq0 = qseq0; st->r = r; st->r2 = r2;
	st->n_a = n_a; st->a = a; st->ez = ez; st->splice_flag = splice_flag;
	st->rs0_orig = rs0;

#ifdef HAVE_GPU_ALIGNMENT
	if ((opt->flag & MM_F_GPU_ALIGN) && !is_sr && opt->q != opt->q2)
		return 1;  /* caller handles GPU phases */
#endif
	return 0;
}

/* ---- mm_align1_finalize: right extension + coordinate finalization ---- */
static void mm_align1_finalize(Mm1RegionState *st)
{
	void *km             = st->km;
	const mm_mapopt_t *opt = st->opt;
	const mm_idx_t *mi   = st->mi;
	int qlen = st->qlen;
	uint8_t **qseq0      = st->qseq0;
	mm_reg1_t *r         = st->r;
	ksw_extz_t *ez       = st->ez;
	int rev = st->rev, rid = st->rid;
	int32_t re0 = st->re0, qe0 = st->qe0;
	int32_t rs1 = st->rs1, qs1 = st->qs1;
	int32_t bw = st->bw;
	int extra_flag = st->extra_flag;
	int8_t *mat = st->mat;
	uint8_t *tseq, *qseq, *junc;
	/* re1/qe1: aligned region end; re_last/qe_last: last anchor (right ext start) */
	int32_t re1, qe1;
	int32_t re_last = st->re_last, qe_last = st->qe_last;
	int dropped;

	/* Re-allocate tseq/junc (size = re0 - rs0, same as original mm_align1) */
	tseq = (uint8_t*)kmalloc(km, st->re0 - st->rs0_orig);
	junc = (uint8_t*)kmalloc(km, st->re0 - st->rs0_orig);

	/* Extract final re1/qe1/dropped from GPU state (if any) */
	if (st->gpu) {
		re1 = st->gpu->re1; qe1 = st->gpu->qe1; dropped = st->gpu->dropped;
		kfree(km, st->gpu); st->gpu = NULL;
	} else {
		re1 = st->re1; qe1 = st->qe1; dropped = st->dropped;
	}

	/* Right extension: from last anchor (re_last/qe_last) to re0/qe0 */
	if (!dropped && qe_last < qe0 && re_last < re0) {
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][qe_last];
			mm_idx_getseq2(mi, rev, rid, re_last, re0, tseq);
		} else {
			qseq = &qseq0[rev][qe_last];
			mm_idx_getseq(mi, rid, re_last, re0, tseq);
		}
		mm_idx_bed_junc(mi, rid, re_last, re0, junc);
		mm_align_pair(km, opt, qe0 - qe_last, qseq, re0 - re_last, tseq, junc, mat,
		              bw, opt->end_bonus, opt->zdrop, extra_flag|KSW_EZ_EXTZ_ONLY, ez);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		re1 = re_last + (ez->reach_end? ez->mqe_t + 1 : ez->max_t + 1);
		qe1 = qe_last + (ez->reach_end? qe0 - qe_last : ez->max_q + 1);
	}
	assert(qe1 <= qlen);

	r->rs = rs1; r->re = re1;
	if (!rev || (opt->flag & MM_F_QSTRAND)) r->qs = qs1, r->qe = qe1;
	else r->qs = qlen - qe1, r->qe = qlen - qs1;

	assert(re1 - rs1 <= re0 - st->rs0_orig);
	if (r->p) {
		if (opt->flag & MM_F_QSTRAND) {
			mm_idx_getseq2(mi, r->rev, rid, rs1, re1, tseq);
			qseq = &qseq0[0][qs1];
		} else {
			mm_idx_getseq(mi, rid, rs1, re1, tseq);
			qseq = &qseq0[r->rev][qs1];
		}
		mm_update_extra(r, qseq, tseq, mat, opt->q, opt->e, opt->flag & MM_F_EQX, !(opt->flag & MM_F_SR));
		if (rev && r->p->trans_strand)
			r->p->trans_strand ^= 3;
	}

	kfree(km, tseq);
	kfree(km, junc);
}

#endif /* HAVE_GPU_ALIGNMENT */

static void mm_align1(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, int qlen, uint8_t *qseq0[2], mm_reg1_t *r, mm_reg1_t *r2, int n_a, mm128_t *a, ksw_extz_t *ez, int splice_flag)
{
	MM_PROFILE_ALIGN("align1");
	int is_sr = !!(opt->flag & MM_F_SR), is_splice = !!(opt->flag & MM_F_SPLICE);
	int32_t rid = a[r->as].x<<1>>33, rev = a[r->as].x>>63, as1, cnt1;
	uint8_t *tseq, *qseq, *junc;
	int32_t i, l, bw, bw_long, dropped = 0, extra_flag = 0, rs0, re0, qs0, qe0;
	int32_t rs, re, qs, qe;
	int32_t rs1, qs1, re1, qe1;
	int8_t mat[25];

	if (is_sr) assert(!(mi->flag & MM_I_HPC)); // HPC won't work with SR because with HPC we can't easily tell if there is a gap

	r2->cnt = 0;
	if (r->cnt == 0) {
		MM_PROFILE_RANGE_POP();
		return;
	}
	ksw_gen_simple_mat(5, mat, opt->a, opt->b, opt->sc_ambi);
	bw = (int)(opt->bw * 1.5 + 1.);
	bw_long = (int)(opt->bw_long * 1.5 + 1.);
	if (bw_long < bw) bw_long = bw;

	if (is_sr && !(mi->flag & MM_I_HPC)) {
		mm_max_stretch(r, a, &as1, &cnt1);
		rs = (int32_t)a[as1].x + 1 - (int32_t)(a[as1].y>>32&0xff);
		qs = (int32_t)a[as1].y + 1 - (int32_t)(a[as1].y>>32&0xff);
		re = (int32_t)a[as1+cnt1-1].x + 1;
		qe = (int32_t)a[as1+cnt1-1].y + 1;
	} else {
		if (!(opt->flag & MM_F_NO_END_FLT)) {
			if (is_splice)
				mm_fix_bad_ends_splice(km, opt, mi, r, mat, qlen, qseq0, a, &as1, &cnt1);
			else
				mm_fix_bad_ends(r, a, opt->bw, opt->min_chain_score * 2, &as1, &cnt1);
		} else as1 = r->as, cnt1 = r->cnt;
		mm_filter_bad_seeds(km, as1, cnt1, a, 10, 40, opt->max_gap>>1, 10);
		mm_filter_bad_seeds_alt(km, as1, cnt1, a, 30, opt->max_gap>>1);
		mm_adjust_minier(mi, qseq0, &a[as1], &rs, &qs);
		mm_adjust_minier(mi, qseq0, &a[as1 + cnt1 - 1], &re, &qe);
	}
	assert(cnt1 > 0);

	if (is_splice) {
		if (splice_flag & MM_F_SPLICE_FOR) extra_flag |= rev? KSW_EZ_SPLICE_REV : KSW_EZ_SPLICE_FOR;
		if (splice_flag & MM_F_SPLICE_REV) extra_flag |= rev? KSW_EZ_SPLICE_FOR : KSW_EZ_SPLICE_REV;
		if (opt->flag & MM_F_SPLICE_FLANK) extra_flag |= KSW_EZ_SPLICE_FLANK;
	}

	/* Look for the start and end of regions to perform DP. This sounds easy
	 * but is in fact tricky. Excessively small regions lead to unnecessary
	 * clippings and lose alignable sequences. Excessively large regions
	 * occasionally lead to large overlaps between two chains and may cause
	 * loss of alignments in corner cases. */
	if (is_sr) {
		qs0 = 0, qe0 = qlen;
		l = qs;
		l += l * opt->a + opt->end_bonus > opt->q? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		rs0 = rs - l > 0? rs - l : 0;
		l = qlen - qe;
		l += l * opt->a + opt->end_bonus > opt->q? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		re0 = re + l < (int32_t)mi->seq[rid].len? re + l : mi->seq[rid].len;
	} else {
		// compute rs0 and qs0
		rs0 = (int32_t)a[r->as].x + 1 - (int32_t)(a[r->as].y>>32&0xff);
		qs0 = (int32_t)a[r->as].y + 1 - (int32_t)(a[r->as].y>>32&0xff);
		if (rs0 < 0) rs0 = 0; // this may happen when HPC is in use
		assert(qs0 >= 0); // this should never happen, or it is logic error
		rs1 = qs1 = 0;
		for (i = r->as - 1, l = 0; i >= 0 && a[i].x>>32 == a[r->as].x>>32; --i) { // inspect nearby seeds
			int32_t x = (int32_t)a[i].x + 1 - (int32_t)(a[i].y>>32&0xff);
			int32_t y = (int32_t)a[i].y + 1 - (int32_t)(a[i].y>>32&0xff);
			if (x < rs0 && y < qs0) {
				if (++l > opt->min_cnt) {
					l = rs0 - x > qs0 - y? rs0 - x : qs0 - y;
					rs1 = rs0 - l, qs1 = qs0 - l;
					if (rs1 < 0) rs1 = 0; // not strictly necessary; better have this guard for explicit
					break;
				}
			}
		}
		if (qs > 0 && rs > 0) {
			l = qs < opt->max_gap? qs : opt->max_gap;
			qs1 = qs1 > qs - l? qs1 : qs - l;
			qs0 = qs0 < qs1? qs0 : qs1; // at least include qs0
			l += l * opt->a > opt->q? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap? l : opt->max_gap;
			l = l < rs? l : rs;
			rs1 = rs1 > rs - l? rs1 : rs - l;
			rs0 = rs0 < rs1? rs0 : rs1;
			rs0 = rs0 < rs? rs0 : rs;
		} else rs0 = rs, qs0 = qs;
		// compute re0 and qe0
		re0 = (int32_t)a[r->as + r->cnt - 1].x + 1;
		qe0 = (int32_t)a[r->as + r->cnt - 1].y + 1;
		re1 = mi->seq[rid].len, qe1 = qlen;
		for (i = r->as + r->cnt, l = 0; i < n_a && a[i].x>>32 == a[r->as].x>>32; ++i) { // inspect nearby seeds
			int32_t x = (int32_t)a[i].x + 1;
			int32_t y = (int32_t)a[i].y + 1;
			if (x > re0 && y > qe0) {
				if (++l > opt->min_cnt) {
					l = x - re0 > y - qe0? x - re0 : y - qe0;
					re1 = re0 + l, qe1 = qe0 + l;
					break;
				}
			}
		}
		if (qe < qlen && re < (int32_t)mi->seq[rid].len) {
			l = qlen - qe < opt->max_gap? qlen - qe : opt->max_gap;
			qe1 = qe1 < qe + l? qe1 : qe + l;
			qe0 = qe0 > qe1? qe0 : qe1; // at least include qe0
			l += l * opt->a > opt->q? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap? l : opt->max_gap;
			l = l < (int32_t)mi->seq[rid].len - re? l : mi->seq[rid].len - re;
			re1 = re1 < re + l? re1 : re + l;
			re0 = re0 > re1? re0 : re1;
		} else re0 = re, qe0 = qe;
	}
	if (a[r->as].y & MM_SEED_SELF) {
		int max_ext = r->qs > r->rs? r->qs - r->rs : r->rs - r->qs;
		if (r->rs - rs0 > max_ext) rs0 = r->rs - max_ext;
		if (r->qs - qs0 > max_ext) qs0 = r->qs - max_ext;
		max_ext = r->qe > r->re? r->qe - r->re : r->re - r->qe;
		if (re0 - r->re > max_ext) re0 = r->re + max_ext;
		if (qe0 - r->qe > max_ext) qe0 = r->qe + max_ext;
	}

	assert(re0 > rs0);
	tseq = (uint8_t*)kmalloc(km, re0 - rs0);
	junc = (uint8_t*)kmalloc(km, re0 - rs0);

	if (qs > 0 && rs > 0) { // left extension; probably the condition can be changed to "qs > qs0 && rs > rs0"
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][qs0];
			mm_idx_getseq2(mi, rev, rid, rs0, rs, tseq);
		} else {
			qseq = &qseq0[rev][qs0];
			mm_idx_getseq(mi, rid, rs0, rs, tseq);
		}
		mm_idx_bed_junc(mi, rid, rs0, rs, junc);
		mm_seq_rev(qs - qs0, qseq);
		mm_seq_rev(rs - rs0, tseq);
		mm_seq_rev(rs - rs0, junc);
		mm_align_pair(km, opt, qs - qs0, qseq, rs - rs0, tseq, junc, mat, bw, opt->end_bonus, r->split_inv? opt->zdrop_inv : opt->zdrop, extra_flag|KSW_EZ_EXTZ_ONLY|KSW_EZ_RIGHT|KSW_EZ_REV_CIGAR, ez);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		rs1 = rs - (ez->reach_end? ez->mqe_t + 1 : ez->max_t + 1);
		qs1 = qs - (ez->reach_end? qs - qs0 : ez->max_q + 1);
		mm_seq_rev(qs - qs0, qseq);
	} else rs1 = rs, qs1 = qs;
	re1 = rs, qe1 = qs;
	assert(qs1 >= 0 && rs1 >= 0);

#ifdef HAVE_GPU_ALIGNMENT
	/* GPU multialign batch path: dual-affine gapped alignment only. */
	if ((opt->flag & MM_F_GPU_ALIGN) && !is_sr && opt->q != opt->q2) {
		GpuAlignState *st = NULL;
		int n_gaps = mm_align1_gpu_submit(km, opt, mi, qlen, qseq0, r, r2, n_a, a,
		                                   extra_flag, rev, rid, as1, cnt1, rs, qs,
		                                   tseq, junc, mat, bw_long, &st);
		if (n_gaps > 0 && ksw_extd2_gpu_multialign_run(extra_flag | KSW_EZ_APPROX_MAX) > 0) {
			ksw_extd2_gpu_multialign_reset();
			mm_align1_gpu_zdrop1_submit(st, tseq, junc, mat);
			if (st->n_sp1 > 0) ksw_extd2_gpu_multialign_run(extra_flag);
			mm_align1_gpu_zdrop2_submit(st, tseq, junc, mat);
			if (st->n_sp2 > 0) ksw_extd2_gpu_multialign_run(extra_flag);
			ksw_extd2_gpu_multialign_reset();
			mm_align1_gpu_finish(st);
			re1 = st->re1; qe1 = st->qe1; dropped = st->dropped;
			kfree(km, st);
		} else if (st != NULL) {
			kfree(km, st->gmeta);
			kfree(km, st->ez_arr);
			kfree(km, st->zdrop_codes);
			kfree(km, st);
		}
	} else
#endif /* HAVE_GPU_ALIGNMENT */
	for (i = is_sr? cnt1 - 1 : 1; i < cnt1; ++i) { // gap filling
		if ((a[as1+i].y & (MM_SEED_IGNORE|MM_SEED_TANDEM)) && i != cnt1 - 1) continue;
		if (is_sr && !(mi->flag & MM_I_HPC)) {
			re = (int32_t)a[as1 + i].x + 1;
			qe = (int32_t)a[as1 + i].y + 1;
		} else mm_adjust_minier(mi, qseq0, &a[as1 + i], &re, &qe);
		re1 = re, qe1 = qe;
		if (i == cnt1 - 1 || (a[as1+i].y&MM_SEED_LONG_JOIN) || (qe - qs >= opt->min_ksw_len && re - rs >= opt->min_ksw_len)) {
			int j, bw1 = bw_long, zdrop_code;
			if (a[as1+i].y & MM_SEED_LONG_JOIN)
				bw1 = qe - qs > re - rs? qe - qs : re - rs;
			// perform alignment
			if (opt->flag & MM_F_QSTRAND) {
				qseq = &qseq0[0][qs];
				mm_idx_getseq2(mi, rev, rid, rs, re, tseq);
			} else {
				qseq = &qseq0[rev][qs];
				mm_idx_getseq(mi, rid, rs, re, tseq);
			}
			mm_idx_bed_junc(mi, rid, rs, re, junc);
			if (is_sr) { // perform ungapped alignment
				assert(qe - qs == re - rs);
				ksw_reset_extz(ez);
				for (j = 0, ez->score = 0; j < qe - qs; ++j) {
					if (qseq[j] >= 4 || tseq[j] >= 4) ez->score += opt->e2;
					else ez->score += qseq[j] == tseq[j]? opt->a : -opt->b;
				}
				ez->cigar = ksw_push_cigar(km, &ez->n_cigar, &ez->m_cigar, ez->cigar, MM_CIGAR_MATCH, qe - qs);
			} else { // perform normal gapped alignment
				mm_align_pair(km, opt, qe - qs, qseq, re - rs, tseq, junc, mat, bw1, -1, opt->zdrop, extra_flag|KSW_EZ_APPROX_MAX, ez); // first pass: with approximate Z-drop
			}
			// test Z-drop and inversion Z-drop
			if ((zdrop_code = mm_test_zdrop(km, opt, qseq, tseq, ez->n_cigar, ez->cigar, mat)) != 0)
				mm_align_pair(km, opt, qe - qs, qseq, re - rs, tseq, junc, mat, bw1, -1, zdrop_code == 2? opt->zdrop_inv : opt->zdrop, extra_flag, ez); // second pass: lift approximate
			// update CIGAR
			if (ez->n_cigar > 0)
				mm_append_cigar(r, ez->n_cigar, ez->cigar);
			if (ez->zdropped) { // truncated by Z-drop; TODO: sometimes Z-drop kicks in because the next seed placement is wrong. This can be fixed in principle.
				if (!r->p) {
					assert(ez->n_cigar == 0);
					uint32_t capacity = sizeof(mm_extra_t)/4;
					kroundup32(capacity);
					r->p = (mm_extra_t*)calloc(capacity, 4);
					r->p->capacity = capacity;
				}
				for (j = i - 1; j >= 0; --j)
					if ((int32_t)a[as1 + j].x <= rs + ez->max_t)
						break;
				dropped = 1;
				if (j < 0) j = 0;
				r->p->dp_score += ez->max;
				re1 = rs + (ez->max_t + 1);
				qe1 = qs + (ez->max_q + 1);
				if (cnt1 - (j + 1) >= opt->min_cnt) {
					mm_split_reg(r, r2, as1 + j + 1 - r->as, qlen, a, !!(opt->flag&MM_F_QSTRAND));
					if (zdrop_code == 2) r2->split_inv = 1;
				}
				break;
			} else r->p->dp_score += ez->score;
			rs = re, qs = qe;
		}
	}

	if (!dropped && qe < qe0 && re < re0) { // right extension
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][qe];
			mm_idx_getseq2(mi, rev, rid, re, re0, tseq);
		} else {
			qseq = &qseq0[rev][qe];
			mm_idx_getseq(mi, rid, re, re0, tseq);
		}
		mm_idx_bed_junc(mi, rid, re, re0, junc);
		mm_align_pair(km, opt, qe0 - qe, qseq, re0 - re, tseq, junc, mat, bw, opt->end_bonus, opt->zdrop, extra_flag|KSW_EZ_EXTZ_ONLY, ez);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		re1 = re + (ez->reach_end? ez->mqe_t + 1 : ez->max_t + 1);
		qe1 = qe + (ez->reach_end? qe0 - qe : ez->max_q + 1);
	}
	assert(qe1 <= qlen);

	r->rs = rs1, r->re = re1;
	if (!rev || (opt->flag & MM_F_QSTRAND)) r->qs = qs1, r->qe = qe1;
	else r->qs = qlen - qe1, r->qe = qlen - qs1;

	assert(re1 - rs1 <= re0 - rs0);
	if (r->p) {
		if (opt->flag & MM_F_QSTRAND) {
			mm_idx_getseq2(mi, r->rev, rid, rs1, re1, tseq);
			qseq = &qseq0[0][qs1];
		} else {
			mm_idx_getseq(mi, rid, rs1, re1, tseq);
			qseq = &qseq0[r->rev][qs1];
		}
		mm_update_extra(r, qseq, tseq, mat, opt->q, opt->e, opt->flag & MM_F_EQX, !(opt->flag & MM_F_SR));
		if (rev && r->p->trans_strand)
			r->p->trans_strand ^= 3; // flip to the read strand

		// Print final accumulated CIGAR from GPU alignment
#ifdef DEBUG_GPU_ALIGNMENT
		if (r->p->n_cigar > 0) {
			char cigar_dbg[512];
			int dbg_off = snprintf(cigar_dbg, sizeof(cigar_dbg), "[GPU FINAL CIGAR] n_cigar=%d: ", r->p->n_cigar);
			for (uint32_t k = 0; k < r->p->n_cigar && dbg_off < (int)sizeof(cigar_dbg) - 16; ++k) {
				int w = snprintf(cigar_dbg + dbg_off, sizeof(cigar_dbg) - dbg_off,
				                 "%u%c", r->p->cigar[k] >> 4, "MIDNSHP=XB"[r->p->cigar[k] & 0xf]);
				if (w > 0) dbg_off += w; else break;
			}
			mm_log_debug("%s", cigar_dbg);
		}
#endif

#ifdef HAVE_GPU_ALIGNMENT
		// Print full CIGAR string from GPU alignment (high verbosity: MM_DBG_PRINT_ALN_SEQ)
		if ((mm_dbg_flag & MM_DBG_PRINT_ALN_SEQ) && (opt->flag & MM_F_GPU_ALIGN) && r->p->n_cigar > 0) {
			// Build CIGAR string efficiently to avoid multiple mm_log_debug calls
			char cigar_buf[512];
			int offset = snprintf(cigar_buf, sizeof(cigar_buf), "[GPU FINAL CIGAR] n_cigar=%d: ", r->p->n_cigar);
			for (uint32_t k = 0; k < r->p->n_cigar && offset < (int)sizeof(cigar_buf) - 16; ++k) {
				int written = snprintf(cigar_buf + offset, sizeof(cigar_buf) - offset, 
				                       "%u%c", r->p->cigar[k] >> 4, "MIDNSHP=XB"[r->p->cigar[k] & 0xf]);
				if (written > 0) offset += written;
				else break;
			}
			mm_log_debug("%s", cigar_buf);
		}
#endif
	}

	kfree(km, tseq);
	kfree(km, junc);
	MM_PROFILE_RANGE_POP();
}

static int mm_align1_inv(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, int qlen, uint8_t *qseq0[2], const mm_reg1_t *r1, const mm_reg1_t *r2, mm_reg1_t *r_inv, ksw_extz_t *ez)
{ // NB: this doesn't work with the qstrand mode
	int tl, ql, score, ret = 0, q_off, t_off;
	uint8_t *tseq, *qseq;
	int8_t mat[25];
	void *qp;

	memset(r_inv, 0, sizeof(mm_reg1_t));
	if (!(r1->split&1) || !(r2->split&2)) return 0;
	if (r1->id != r1->parent && r1->parent != MM_PARENT_TMP_PRI) return 0;
	if (r2->id != r2->parent && r2->parent != MM_PARENT_TMP_PRI) return 0;
	if (r1->rid != r2->rid || r1->rev != r2->rev) return 0;
	ql = r1->rev? r1->qs - r2->qe : r2->qs - r1->qe;
	tl = r2->rs - r1->re;
	if (ql < opt->min_chain_score || ql > opt->max_gap) return 0;
	if (tl < opt->min_chain_score || tl > opt->max_gap) return 0;

	ksw_gen_simple_mat(5, mat, opt->a, opt->b, opt->sc_ambi);
	tseq = (uint8_t*)kmalloc(km, tl);
	mm_idx_getseq(mi, r1->rid, r1->re, r2->rs, tseq);
	qseq = r1->rev? &qseq0[0][r2->qe] : &qseq0[1][qlen - r2->qs];

	mm_seq_rev(ql, qseq);
	mm_seq_rev(tl, tseq);
	qp = ksw_ll_qinit(km, 2, ql, qseq, 5, mat);
	score = ksw_ll_i16(qp, tl, tseq, opt->q, opt->e, &q_off, &t_off);
	kfree(km, qp);
	mm_seq_rev(ql, qseq);
	mm_seq_rev(tl, tseq);
	if (score < opt->min_dp_max) goto end_align1_inv;
	q_off = ql - (q_off + 1), t_off = tl - (t_off + 1);
	mm_align_pair(km, opt, ql - q_off, qseq + q_off, tl - t_off, tseq + t_off, 0, mat, (int)(opt->bw * 1.5), -1, opt->zdrop, KSW_EZ_EXTZ_ONLY, ez);
	if (ez->n_cigar == 0) goto end_align1_inv; // should never be here
	mm_append_cigar(r_inv, ez->n_cigar, ez->cigar);
	r_inv->p->dp_score = ez->max;
	r_inv->id = -1;
	r_inv->parent = MM_PARENT_UNSET;
	r_inv->inv = 1;
	r_inv->rev = !r1->rev;
	r_inv->rid = r1->rid;
	r_inv->div = -1.0f;
	if (r_inv->rev == 0) {
		r_inv->qs = r2->qe + q_off;
		r_inv->qe = r_inv->qs + ez->max_q + 1;
	} else {
		r_inv->qe = r2->qs - q_off;
		r_inv->qs = r_inv->qe - (ez->max_q + 1);
	}
	r_inv->rs = r1->re + t_off;
	r_inv->re = r_inv->rs + ez->max_t + 1;
	mm_update_extra(r_inv, &qseq[q_off], &tseq[t_off], mat, opt->q, opt->e, opt->flag & MM_F_EQX, !(opt->flag & MM_F_SR));
	ret = 1;
end_align1_inv:
	kfree(km, tseq);
	return ret;
}

static inline mm_reg1_t *mm_insert_reg(const mm_reg1_t *r, int i, int *n_regs, mm_reg1_t *regs)
{
	regs = (mm_reg1_t*)realloc(regs, (*n_regs + 1) * sizeof(mm_reg1_t));
	if (i + 1 != *n_regs)
		memmove(&regs[i + 2], &regs[i + 1], sizeof(mm_reg1_t) * (*n_regs - i - 1));
	regs[i + 1] = *r;
	++*n_regs;
	return regs;
}

static inline void mm_count_gaps(const mm_reg1_t *r, int32_t *n_gap_, int32_t *n_gapo_)
{
	uint32_t i;
	int32_t n_gapo = 0, n_gap = 0;
	*n_gap_ = *n_gapo_ = -1;
	if (r->p == 0) return;
	for (i = 0; i < r->p->n_cigar; ++i) {
		int32_t op = r->p->cigar[i] & 0xf, len = r->p->cigar[i] >> 4;
		if (op == MM_CIGAR_INS || op == MM_CIGAR_DEL)
			++n_gapo, n_gap += len;
	}
	*n_gap_ = n_gap, *n_gapo_ = n_gapo;
}

double mm_event_identity(const mm_reg1_t *r)
{
	int32_t n_gap, n_gapo;
	if (r->p == 0) return -1.0f;
	mm_count_gaps(r, &n_gap, &n_gapo);
	return (double)r->mlen / (r->blen + r->p->n_ambi - n_gap + n_gapo);
}

static int32_t mm_recal_max_dp(const mm_reg1_t *r, double b2, int32_t match_sc)
{
	uint32_t i;
	int32_t n_gap = 0, n_gapo = 0, n_mis;
	double gap_cost = 0.0;
	if (r->p == 0) return -1;
	for (i = 0; i < r->p->n_cigar; ++i) {
		int32_t op = r->p->cigar[i] & 0xf, len = r->p->cigar[i] >> 4;
		if (op == MM_CIGAR_INS || op == MM_CIGAR_DEL) {
			gap_cost += b2 + (double)mg_log2(1.0 + len);
			++n_gapo, n_gap += len;
		}
	}
	n_mis = r->blen + r->p->n_ambi - r->mlen - n_gap;
	return (int32_t)(match_sc * (r->mlen - b2 * n_mis - gap_cost) + .499);
}

void mm_update_dp_max(int qlen, int n_regs, mm_reg1_t *regs, float frac, int a, int b)
{
	int32_t max = -1, max2 = -1, i, max_i = -1;
	double div, b2;
	if (n_regs < 2) return;
	for (i = 0; i < n_regs; ++i) {
		mm_reg1_t *r = &regs[i];
		if (r->p == 0) continue;
		if (r->p->dp_max > max) max2 = max, max = r->p->dp_max, max_i = i;
		else if (r->p->dp_max > max2) max2 = r->p->dp_max;
	}
	if (max_i < 0 || max < 0 || max2 < 0) return;
	if (regs[max_i].qe - regs[max_i].qs < (double)qlen * frac) return;
	if (max2 < (double)max * frac) return;
	div = 1. - mm_event_identity(&regs[max_i]);
	if (div < 0.02) div = 0.02;
	b2 = 0.5 / div; // max value: 25
	if (b2 * a < b) b2 = (double)a / b;
	for (i = 0; i < n_regs; ++i) {
		mm_reg1_t *r = &regs[i];
		if (r->p == 0) continue;
		r->p->dp_max = mm_recal_max_dp(r, b2, a);
		if (r->p->dp_max < 0) r->p->dp_max = 0;
	}
}

mm_reg1_t *mm_align_skeleton(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, int qlen, const char *qstr, int *n_regs_, mm_reg1_t *regs, mm128_t *a)
{
	MM_PROFILE_ALIGN("align_skeleton");
	extern unsigned char seq_nt4_table[256];
	int32_t i, n_regs = *n_regs_, n_a;
	uint8_t *qseq0[2];
	ksw_extz_t ez;

	// encode the query sequence
	qseq0[0] = (uint8_t*)kmalloc(km, qlen * 2);
	qseq0[1] = qseq0[0] + qlen;
	for (i = 0; i < qlen; ++i) {
		qseq0[0][i] = seq_nt4_table[(uint8_t)qstr[i]];
		qseq0[1][qlen - 1 - i] = qseq0[0][i] < 4? 3 - qseq0[0][i] : 4;
	}

	// align through seed hits
	n_a = mm_squeeze_a(km, n_regs, regs, a);
	memset(&ez, 0, sizeof(ksw_extz_t));
	for (i = 0; i < n_regs; ++i) {
		mm_reg1_t r2;
		if ((opt->flag&MM_F_SPLICE) && (opt->flag&MM_F_SPLICE_FOR) && (opt->flag&MM_F_SPLICE_REV)) { // then do two rounds of alignments for both strands
			mm_reg1_t s[2], s2[2];
			int which, trans_strand;
			s[0] = s[1] = regs[i];
			mm_align1(km, opt, mi, qlen, qseq0, &s[0], &s2[0], n_a, a, &ez, MM_F_SPLICE_FOR);
			mm_align1(km, opt, mi, qlen, qseq0, &s[1], &s2[1], n_a, a, &ez, MM_F_SPLICE_REV);
			if (s[0].p->dp_score > s[1].p->dp_score) which = 0, trans_strand = 1;
			else if (s[0].p->dp_score < s[1].p->dp_score) which = 1, trans_strand = 2;
			else trans_strand = 3, which = (qlen + s[0].p->dp_score) & 1; // randomly choose a strand, effectively
			if (which == 0) {
				regs[i] = s[0], r2 = s2[0];
				free(s[1].p);
			} else {
				regs[i] = s[1], r2 = s2[1];
				free(s[0].p);
			}
			regs[i].p->trans_strand = trans_strand;
		} else { // one round of alignment
			mm_align1(km, opt, mi, qlen, qseq0, &regs[i], &r2, n_a, a, &ez, opt->flag);
			if (opt->flag&MM_F_SPLICE)
				regs[i].p->trans_strand = opt->flag&MM_F_SPLICE_FOR? 1 : 2;
		}
		if (r2.cnt > 0) regs = mm_insert_reg(&r2, i, &n_regs, regs);
		if (i > 0 && regs[i].split_inv && !(opt->flag & MM_F_NO_INV)) {
			if (mm_align1_inv(km, opt, mi, qlen, qseq0, &regs[i-1], &regs[i], &r2, &ez)) {
				regs = mm_insert_reg(&r2, i, &n_regs, regs);
				++i; // skip the inserted INV alignment
			}
		}
	}
	*n_regs_ = n_regs;
	kfree(km, qseq0[0]);
	kfree(km, ez.cigar);
	mm_filter_regs(opt, qlen, n_regs_, regs);
	if (!(opt->flag&MM_F_SR) && !opt->split_prefix && qlen >= opt->rank_min_len) {
		mm_update_dp_max(qlen, *n_regs_, regs, opt->rank_frac, opt->a, opt->b);
		mm_filter_regs(opt, qlen, n_regs_, regs);
	}
	mm_hit_sort(km, n_regs_, regs, opt->alt_drop);
	MM_PROFILE_RANGE_POP();
	return regs;
}

#ifdef HAVE_GPU_ALIGNMENT
/* Cross-region batched alignment skeleton: same as mm_align_skeleton but
 * collects all regions' first-pass gaps before firing a single GPU run().
 * Splice double-strand path falls back to mm_align1 (2 runs per region).
 * Returns the same regs array (possibly reallocated).
 * Caller must call ksw_extd2_gpu_multialign_reset() if needed. */
static mm_reg1_t *mm_align_skeleton_batched(void *km, const mm_mapopt_t *opt,
                                              const mm_idx_t *mi, int qlen,
                                              const char *qstr, int *n_regs_,
                                              mm_reg1_t *regs, mm128_t *a)
{
	MM_PROFILE_ALIGN("align_skeleton_batched");
	extern unsigned char seq_nt4_table[256];
	int32_t i, n_regs = *n_regs_, n_a;
	uint8_t *qseq0[2];
	ksw_extz_t ez;
	int do_batch = (opt->flag & MM_F_GPU_ALIGN) && !(opt->flag & MM_F_SR) &&
	               opt->q != opt->q2 &&
	               !((opt->flag & MM_F_SPLICE) &&
	                 (opt->flag & MM_F_SPLICE_FOR) && (opt->flag & MM_F_SPLICE_REV));

	qseq0[0] = (uint8_t*)kmalloc(km, qlen * 2);
	qseq0[1] = qseq0[0] + qlen;
	for (i = 0; i < qlen; ++i) {
		qseq0[0][i] = seq_nt4_table[(uint8_t)qstr[i]];
		qseq0[1][qlen - 1 - i] = qseq0[0][i] < 4? 3 - qseq0[0][i] : 4;
	}

	n_a = mm_squeeze_a(km, n_regs, regs, a);
	memset(&ez, 0, sizeof(ksw_extz_t));

	if (!do_batch) {
		/* Fall back to serial path */
		for (i = 0; i < n_regs; ++i) {
			mm_reg1_t r2;
			if ((opt->flag&MM_F_SPLICE) && (opt->flag&MM_F_SPLICE_FOR) && (opt->flag&MM_F_SPLICE_REV)) {
				mm_reg1_t s[2], s2[2]; int which, trans_strand;
				s[0] = s[1] = regs[i];
				mm_align1(km, opt, mi, qlen, qseq0, &s[0], &s2[0], n_a, a, &ez, MM_F_SPLICE_FOR);
				mm_align1(km, opt, mi, qlen, qseq0, &s[1], &s2[1], n_a, a, &ez, MM_F_SPLICE_REV);
				if (s[0].p->dp_score > s[1].p->dp_score) which = 0, trans_strand = 1;
				else if (s[0].p->dp_score < s[1].p->dp_score) which = 1, trans_strand = 2;
				else trans_strand = 3, which = (qlen + s[0].p->dp_score) & 1;
				if (which == 0) { regs[i] = s[0]; r2 = s2[0]; free(s[1].p); }
				else            { regs[i] = s[1]; r2 = s2[1]; free(s[0].p); }
				regs[i].p->trans_strand = trans_strand;
			} else {
				mm_align1(km, opt, mi, qlen, qseq0, &regs[i], &r2, n_a, a, &ez, opt->flag);
				if (opt->flag & MM_F_SPLICE) regs[i].p->trans_strand = opt->flag&MM_F_SPLICE_FOR? 1 : 2;
			}
			if (r2.cnt > 0) regs = mm_insert_reg(&r2, i, &n_regs, regs);
			if (i > 0 && regs[i].split_inv && !(opt->flag & MM_F_NO_INV)) {
				mm_reg1_t r_inv;
				if (mm_align1_inv(km, opt, mi, qlen, qseq0, &regs[i-1], &regs[i], &r_inv, &ez)) {
					regs = mm_insert_reg(&r_inv, i, &n_regs, regs);
					++i;
				}
			}
		}
		goto done;
	}

	/* ---- Batched GPU path ---- */
	{
		/* Per-region state array */
		Mm1RegionState *states = (Mm1RegionState*)kcalloc(km, n_regs, sizeof(Mm1RegionState));
		/* setup_done[i]: mm_align1_setup ran (left ext done, states[i] valid) */
		int *setup_done = (int*)kcalloc(km, n_regs, sizeof(int));
		/* has_gpu[i]: GPU gaps were submitted for region i */
		int *has_gpu = (int*)kcalloc(km, n_regs, sizeof(int));
		int any_gpu = 0, total_p1 = 0;
		mm_reg1_t *r2s = (mm_reg1_t*)kcalloc(km, n_regs, sizeof(mm_reg1_t));

		/* Phase 1: setup + left extension + submit first-pass gaps for all regions.
		 * One init_batch before the loop so gaps accumulate across all regions.
		 * mat is deterministic from opt; compute once here rather than using
		 * states[i].mat (which isn't populated until after setup runs). */
		{ int8_t mat0[25]; ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
		  ksw_extd2_gpu_multialign_init_batch(opt->q, opt->e, opt->q2, opt->e2,
		                                      mat0, opt->zdrop, -1); }
		for (i = 0; i < n_regs; ++i) {
			int ret = mm_align1_setup(km, opt, mi, qlen, qseq0, &regs[i], &r2s[i],
			                          n_a, a, &ez, opt->flag, &states[i]);
			if (ret) {
				setup_done[i] = 1;
				GpuAlignState *gpu_st = NULL;
				int ng = mm_align1_gpu_submit(km, opt, mi, qlen, qseq0,
				                               &regs[i], &r2s[i], n_a, a,
				                               states[i].extra_flag, states[i].rev, states[i].rid,
				                               states[i].as1, states[i].cnt1,
				                               states[i].rs, states[i].qs,
				                               NULL, NULL,  /* tseq/junc: allocated per-gap */
				                               states[i].mat, states[i].bw_long, &gpu_st);
				if (ng > 0) {
					states[i].gpu = gpu_st;
					has_gpu[i] = 1; any_gpu = 1; total_p1 += ng;
				} else {
					/* No gaps: free empty gpu_st; finalize uses states[i].re1/qe1 */
					if (gpu_st) {
						kfree(km, gpu_st->gmeta);
						kfree(km, gpu_st->ez_arr);
						kfree(km, gpu_st->zdrop_codes);
						kfree(km, gpu_st);
					}
					states[i].gpu = NULL;
				}
			}
		}

		/* First-pass GPU run — one sync for all regions */
		if (any_gpu && ksw_extd2_gpu_multialign_run(KSW_EZ_APPROX_MAX) > 0) {
			ksw_extd2_gpu_multialign_reset();
			int any_sp1 = 0, any_sp2 = 0;
			int combined_flag = 0;
			for (i = 0; i < n_regs; ++i)
				if (has_gpu[i]) combined_flag |= states[i].extra_flag;

			/* Phase 2: zdrop1 submit for all GPU regions */
			{ int8_t mat0[25]; ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
			  ksw_extd2_gpu_multialign_init_batch(opt->q, opt->e, opt->q2, opt->e2,
			                                      mat0, opt->zdrop, -1); }
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_zdrop1_submit(states[i].gpu, NULL, NULL, states[i].mat);
				if (states[i].gpu->n_sp1 > 0) any_sp1 = 1;
			}
			if (any_sp1) ksw_extd2_gpu_multialign_run(combined_flag);

			/* Phase 3: zdrop2 submit for all GPU regions */
			{ int8_t mat0[25]; ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
			  ksw_extd2_gpu_multialign_init_batch(opt->q, opt->e, opt->q2, opt->e2,
			                                      mat0, opt->zdrop_inv, -1); }
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_zdrop2_submit(states[i].gpu, NULL, NULL, states[i].mat);
				if (states[i].gpu->n_sp2 > 0) any_sp2 = 1;
			}
			if (any_sp2) ksw_extd2_gpu_multialign_run(combined_flag);

			ksw_extd2_gpu_multialign_reset();

			/* Phase 4: finish (CIGAR accumulation) for all GPU regions */
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_finish(states[i].gpu);
				/* states[i].gpu still allocated; mm_align1_finalize will free it */
			}
		} else if (any_gpu) {
			/* run() returned 0 — free GPU states */
			for (i = 0; i < n_regs; ++i) {
				if (states[i].gpu) {
					kfree(km, states[i].gpu->gmeta);
					kfree(km, states[i].gpu->ez_arr);
					kfree(km, states[i].gpu->zdrop_codes);
					kfree(km, states[i].gpu);
					states[i].gpu = NULL;
				}
			}
		}

		/* Finalize pass — right extension + coordinate finalization for all regions.
		 * Done before any mm_insert_reg so states[i].r == &regs[i] remains valid. */
		int orig_n_regs = n_regs;
		for (i = 0; i < orig_n_regs; ++i) {
			if (setup_done[i]) {
				/* mm_align1_finalize reads re1/qe1/dropped from states[i].gpu (if GPU) */
				mm_align1_finalize(&states[i]);
			} else if (regs[i].cnt > 0) {
				/* mm_align1_setup returned 0 (r->cnt==0) — full CPU fallback */
				mm_reg1_t r2_cpu;
				mm_align1(km, opt, mi, qlen, qseq0, &regs[i], &r2_cpu, n_a, a, &ez, opt->flag);
				/* Save r2_cpu in r2s slot for insertion below */
				if (r2_cpu.cnt > 0) r2s[i] = r2_cpu;
				if (opt->flag & MM_F_SPLICE) regs[i].p->trans_strand = opt->flag&MM_F_SPLICE_FOR? 1 : 2;
			}
		}

		/* Insertion + alignment pass — insert zdrop-split r2s and align each one
		 * serially via mm_align1 (which will handle further splits recursively). */
		int ins_offset = 0;
		for (i = 0; i < orig_n_regs; ++i) {
			if (r2s[i].cnt > 0) {
				int ins_pos = i + ins_offset;
				regs = mm_insert_reg(&r2s[i], ins_pos, &n_regs, regs);
				ins_offset++;
				/* regs[ins_pos+1] is the newly inserted r2 region — align it.
				 * mm_align1 handles recursive zdrop splits internally. */
				mm_reg1_t r2_of_r2;
				int j = ins_pos + 1;
				while (j < n_regs) {
					if (regs[j].p != NULL) break; /* already aligned */
					mm_align1(km, opt, mi, qlen, qseq0, &regs[j], &r2_of_r2, n_a, a, &ez, opt->flag);
					if (r2_of_r2.cnt > 0) {
						regs = mm_insert_reg(&r2_of_r2, j, &n_regs, regs);
						ins_offset++;
					}
					j++;
					if (j >= n_regs || regs[j].p != NULL) break;
				}
			}
		}

		/* INV alignment pass (serial — rare, requires adjacent region context) */
		for (i = 1; i < n_regs; ++i) {
			if (regs[i].split_inv && !(opt->flag & MM_F_NO_INV)) {
				mm_reg1_t r_inv;
				if (mm_align1_inv(km, opt, mi, qlen, qseq0, &regs[i-1], &regs[i], &r_inv, &ez)) {
					regs = mm_insert_reg(&r_inv, i, &n_regs, regs);
					++i;
				}
			}
		}

		kfree(km, states);
		kfree(km, setup_done);
		kfree(km, has_gpu);
		kfree(km, r2s);
	}

done:
	*n_regs_ = n_regs;
	kfree(km, qseq0[0]);
	kfree(km, ez.cigar);
	mm_filter_regs(opt, qlen, n_regs_, regs);
	if (!(opt->flag&MM_F_SR) && !opt->split_prefix && qlen >= opt->rank_min_len) {
		mm_update_dp_max(qlen, *n_regs_, regs, opt->rank_frac, opt->a, opt->b);
		mm_filter_regs(opt, qlen, n_regs_, regs);
	}
	mm_hit_sort(km, n_regs_, regs, opt->alt_drop);
	MM_PROFILE_RANGE_POP();
	return regs;
}
#endif /* HAVE_GPU_ALIGNMENT */

/* ============================================================================
 * STAGE 3 - Alignment Orchestration Functions
 * ============================================================================ */

/**
 * chain_post: Post-process chains - set parent relationships and select suboptimal chains
 */
static void chain_post(const mm_mapopt_t* opt, int max_chain_gap_ref, const mm_idx_t* mi,
                       void* km, int qlen, int n_segs, const int* qlens,
                       int* n_regs, mm_reg1_t* regs, mm128_t* a)
{
	MM_PROFILE_ALIGN("chain_post");
	if (!(opt->flag & MM_F_ALL_CHAINS)) { // don't choose primary mapping(s)
		mm_set_parent(km, opt->mask_level, opt->mask_len, *n_regs, regs, opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop);
		if (n_segs <= 1)
			mm_select_sub(km, opt->pri_ratio, mi->k * 2, opt->best_n, 1, opt->max_gap * 0.8, n_regs, regs);
		else
			mm_select_sub_multi(km, opt->pri_ratio, 0.2f, 0.7f, max_chain_gap_ref, mi->k * 2, opt->best_n, n_segs, qlens, n_regs, regs);
	}
	MM_PROFILE_RANGE_POP();
}

/**
 * align_regs: Perform sequence alignment on regions to generate CIGAR strings
 */
static mm_reg1_t* align_regs(const mm_mapopt_t* opt, const mm_idx_t* mi, void* km,
                             int qlen, const char* seq, int* n_regs,
                             mm_reg1_t* regs, mm128_t* a)
{
	MM_PROFILE_ALIGN("align_regs");
	if (!(opt->flag & MM_F_CIGAR)) {
		MM_PROFILE_RANGE_POP();
		return regs;
	}
#ifdef HAVE_GPU_ALIGNMENT
	if (opt->flag & MM_F_GPU_ALIGN)
		regs = mm_align_skeleton_batched(km, opt, mi, qlen, seq, n_regs, regs, a);
	else
#endif
	regs = mm_align_skeleton(km, opt, mi, qlen, seq, n_regs, regs, a); // this calls mm_filter_regs()
#ifdef HAVE_GPU_ALIGNMENT
	if (opt->flag & MM_F_GPU_ALIGN)
		ksw_extd2_gpu_batch_flush();
#endif
	if (!(opt->flag & MM_F_ALL_CHAINS)) { // don't choose primary mapping(s)
		mm_set_parent(km, opt->mask_level, opt->mask_len, *n_regs, regs, opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop);
		mm_select_sub(km, opt->pri_ratio, mi->k * 2, opt->best_n, 0, opt->max_gap * 0.8, n_regs, regs);
		mm_set_sam_pri(*n_regs, regs);
	}
	MM_PROFILE_RANGE_POP();
	return regs;
}

/**
 * mm_map_align: STAGE 3 - Align chains and generate final mappings
 * @param mi minimap2 index
 * @param opt mapping options
 * @param read_ query read structure (containing chains from Stage 2)
 * @param regs output array of mapping regions (one per segment)
 * @param n_regs output number of mappings per segment
 * @param t_align optional pointer to alignment timer (can be NULL to skip timing)
 * @param km memory pool for allocation
 * 
 * Third and final stage of the mapping pipeline:
 * 1. Converts chains into mapping regions with reference coordinates
 * 2. Filters regions and estimates error rates
 * 3. Performs sequence alignment if CIGAR strings requested
 * 4. Computes mapping quality (MAPQ) scores
 * 5. Handles paired-end pairing if PE mode
 * 
 * Produces final output mappings with all metrics needed for SAM/PAF output.
 */
void mm_map_align(const mm_idx_t* mi, const mm_mapopt_t* opt,
    chain_read_t* read_, mm_reg1_t** regs, int* n_regs, mm_stage_timer_t* t_align, void* km)
{
	MM_PROFILE_ALIGN("mm_map_align");
	
	int n_segs = read_->n_seg;
	const int* qlens = read_->qlens;
	const char** seqs = read_->qseqs;
	const char* qname = read_->seq.name;
	int rep_len = read_->rep_len;
	int frag_gap = read_->frag_gap;
	int qlen_sum = read_->seq.qlen_sum;
	int* n_regs0 = &read_->n_u;
	int n_mini_pos = read_->n_mini_pos;
	uint64_t** mini_pos = &read_->mini_pos;
	uint64_t* u = read_->u;
	mm128_t* a = read_->a;

#ifdef MM_DEBUG_ALIGN_VERBOSE
	mm_log_debug("DEBUG_ALIGN_INPUT: qname=%s n_seg=%d qlen_sum=%d n_chains=%d rep_len=%d frag_gap=%d n_mini_pos=%d",
	    qname, n_segs, qlen_sum, *n_regs0, rep_len, frag_gap, n_mini_pos);
	// Print chain info (u array)
	int64_t anchor_offset = 0;
	for (int ci = 0; ci < *n_regs0; ci++) {
		int32_t chain_len = (int32_t)(u[ci] & 0xFFFFFFFF);
		int32_t chain_score = (int32_t)(u[ci] >> 32);
		mm_log_debug("DEBUG_ALIGN_CHAIN_IN: %d score=%d len=%d", ci, chain_score, chain_len);
		// Print first and last anchor of each chain
		if (chain_len > 0) {
			uint32_t first_qpos = (uint32_t)(a[anchor_offset].y & 0xFFFFFFFF);
			uint32_t first_tpos = (uint32_t)(a[anchor_offset].x);
			uint32_t last_qpos = (uint32_t)(a[anchor_offset + chain_len - 1].y & 0xFFFFFFFF);
			uint32_t last_tpos = (uint32_t)(a[anchor_offset + chain_len - 1].x);
			mm_log_debug("  First anchor: qpos=%u, tpos=%u; Last anchor: qpos=%u, tpos=%u",
			    first_qpos, first_tpos, last_qpos, last_tpos);
		}
		anchor_offset += chain_len;
	}
#endif

	int i, j;
	int max_chain_gap_ref = frag_gap;
	int is_sr = !!(opt->flag & MM_F_SR);
	uint32_t hash;
	mm_reg1_t* regs0;
	double t1 = t_align ? realtime() : 0;

	for (i = 0; i < n_segs; ++i) n_regs[i] = 0, regs[i] = 0; // initialize regs

	hash = qname && !(opt->flag & MM_F_NO_HASH_NAME) ? __ac_X31_hash_string(qname) : 0;
	hash ^= __ac_Wang_hash(qlen_sum) + __ac_Wang_hash(opt->seed);
	hash = __ac_Wang_hash(hash);

	regs0 = mm_gen_regs(km, hash, qlen_sum, *n_regs0, u, a, !!(opt->flag & MM_F_QSTRAND));
	if (mi->n_alt) {
		mm_mark_alt(mi, *n_regs0, regs0);
		mm_hit_sort(km, n_regs0, regs0, opt->alt_drop); // this step can be merged into mm_gen_regs(); will do if this shows up in profile
	}

	if (mm_dbg_flag & (MM_DBG_PRINT_SEED | MM_DBG_PRINT_CHAIN))
		for (j = 0; j < *n_regs0; ++j)
			for (i = regs0[j].as; i < regs0[j].as + regs0[j].cnt; ++i)
				mm_log_debug("CN\t%d\t%s\t%d\t%c\t%d\t%d\t%d", j, mi->seq[a[i].x << 1 >> 33].name, (int32_t)a[i].x, "+-"[a[i].x >> 63], (int32_t)a[i].y, (int32_t)(a[i].y >> 32 & 0xff),
				    i == regs0[j].as ? 0 : ((int32_t)a[i].y - (int32_t)a[i - 1].y) - ((int32_t)a[i].x - (int32_t)a[i - 1].x));

	chain_post(opt, max_chain_gap_ref, mi, km, qlen_sum, n_segs, qlens, n_regs0, regs0, a);
	if (!is_sr && !(opt->flag & MM_F_QSTRAND)) {
		mm_est_err(mi, qlen_sum, *n_regs0, regs0, a, n_mini_pos, *mini_pos);
		*n_regs0 = mm_filter_strand_retained(*n_regs0, regs0);
	}

	if (n_segs == 1) { // uni-segment
		regs0 = align_regs(opt, mi, km, qlens[0], seqs[0], n_regs0, regs0, a);
		regs0 = (mm_reg1_t*)realloc(regs0, sizeof(*regs0) * *n_regs0);
		mm_set_mapq(km, *n_regs0, regs0, opt->min_chain_score, opt->a, rep_len, is_sr);
		n_regs[0] = *n_regs0, regs[0] = regs0;
	} else { // multi-segment
		mm_seg_t* seg;
		seg = mm_seg_gen(km, hash, n_segs, qlens, *n_regs0, regs0, n_regs, regs, a); // split fragment chain to separate segment chains
		free(regs0);
		for (i = 0; i < n_segs; ++i) {
			mm_set_parent(km, opt->mask_level, opt->mask_len, n_regs[i], regs[i], opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop); // update mm_reg1_t::parent
			regs[i] = align_regs(opt, mi, km, qlens[i], seqs[i], &n_regs[i], regs[i], seg[i].a);
			mm_set_mapq(km, n_regs[i], regs[i], opt->min_chain_score, opt->a, rep_len, is_sr);
		}
		mm_seg_free(km, n_segs, seg);
		if (n_segs == 2 && opt->pe_ori >= 0 && (opt->flag & MM_F_CIGAR))
			mm_pair(km, max_chain_gap_ref, opt->pe_bonus, opt->a * 2 + opt->b, opt->a, qlens, n_regs, regs); // pairing
	}
	mm_stage_timer_record(t_align, realtime() - t1);

#ifdef MM_DEBUG_ALIGN_VERBOSE
	// Basic alignment summary (compile-time flag only - basic verbosity)
	// For full CIGAR strings, use --print-aln-seq runtime flag
	mm_log_debug("=== mm_map_align Results ===");
	mm_log_debug("Query: %s (length: %d, n_segs: %d)", qname, qlen_sum, n_segs);
	for (i = 0; i < n_segs; ++i) {
		mm_log_debug("Segment %d: n_regs=%d", i, n_regs[i]);
		for (j = 0; j < n_regs[i]; ++j) {
			mm_reg1_t* r = &regs[i][j];
			mm_log_debug("  Reg %d: rid=%d, score=%d, qs=%d, qe=%d, rs=%d, re=%d, mapq=%d, rev=%d",
			    j, r->rid, r->score, r->qs, r->qe, r->rs, r->re, r->mapq, r->rev);
			if (r->p) {
				mm_log_debug("    CIGAR: dp_score=%d, n_cigar=%d", r->p->dp_score, r->p->n_cigar);
			}
		}
	}
	mm_log_debug("============================");
#endif

	/* JSON dump for test data generation */
	mm_json_dump_alignments(qname, n_segs, qlen_sum, n_regs, regs, mi);

	kfree(km, a);
	kfree(km, u);
	kfree(km, *mini_pos);
	
	MM_PROFILE_RANGE_POP();
}
