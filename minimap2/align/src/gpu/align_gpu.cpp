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

/**
 * align_gpu.cpp
 *
 * Host-side GPU alignment orchestration. Two paths share the same four GPU
 * phase helpers (mm_align1_gpu_submit / zdrop1_submit / zdrop2_submit /
 * finish):
 *
 *   - mm_align1_gpu_inplace: per-region inline path called from mm_align1.
 *     One ksw_extd2_gpu_multialign_run() per phase, per region.
 *
 *   - mm_align_skeleton_batched: cross-region batched skeleton. Reduces
 *     per-region GPU sync overhead by interleaving the four phases of all
 *     regions in a query before each multialign_run().
 *
 * Contains no HIP device code, but compiled by the HIP toolchain via the
 * src/gpu/ glob in align/CMakeLists.txt. Shares helpers with align.c via
 * align_internal.h; exports declared in gpu/align_gpu.h.
 */

#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "align_internal.h"
#include "align_priv.h"
#include "gpu/align_gpu.h"
#include "hit_priv.h"
#include "index.h"
#include "kalloc.h"
#include "ksw2.h"
#include "misc.h" /* kroundup32 */
#include "mm_log.h"
#include "mm_profiler.h"

extern "C" unsigned char seq_nt4_table[256];

/* Per-gap metadata for cross-read GPU batching. */
typedef struct {
	int32_t rs, qs, re, qe;
	int bw1, a_idx;
} GapMeta;

/* Per-region state spanning all 4 GPU alignment phases.
 * Created by mm_align1_gpu_submit; freed by caller after mm_align1_gpu_finish. */
typedef struct {
	/* Gap state (allocated and freed by submit/finish helpers) */
	GapMeta* gmeta;
	ksw_extz_t* ez_arr;
	int* zdrop_codes;
	int n_gaps;
	int n_sp1, n_sp2;
	/* Working coordinates — updated by finish */
	int32_t re1, qe1;
	int dropped;
	/* Pre-GPU setup state — needed by zdrop/finish phases */
	int32_t as1, cnt1;
	int extra_flag;
	int rev, rid;
	/* Back-references */
	void* km;
	const mm_mapopt_t* opt;
	const mm_idx_t* mi;
	int qlen;
	uint8_t** qseq0;
	mm_reg1_t *r, *r2;
	int n_a;
	mm128_t* a;
	mm_gpu_align_ctx_t* gpu_align_ctx;
	int tid;
} GpuAlignState;

/* Full per-region state for cross-read batching.
 * Holds pre-GPU setup state so the finalize phase can run right extension.
 * Created by mm_align1_setup; freed by mm_align1_finalize. */
typedef struct {
	/* Fields mirroring mm_align1 locals needed after GPU phases */
	int32_t rs1, qs1;
	int32_t re0, qe0;
	int32_t re1, qe1;
	int32_t bw, bw_long;
	int32_t rs, qs; /* first-anchor positions (start of gap fill) */
	int32_t re_last, qe_last; /* last-anchor positions (start of right ext) */
	int32_t as1, cnt1;
	int extra_flag;
	int rev, rid;
	int dropped;
	int is_sr, is_splice;
	int8_t mat[25];
	/* GPU sub-state (null if no GPU gaps) */
	GpuAlignState* gpu;
	/* Back-references */
	void* km;
	const mm_mapopt_t* opt;
	const mm_idx_t* mi;
	int qlen;
	uint8_t** qseq0;
	mm_reg1_t *r, *r2;
	int n_a;
	mm128_t* a;
	ksw_extz_t* ez;
	int splice_flag;
	/* rs0 for tseq/junc re-allocation in finalize */
	int32_t rs0_orig;
} Mm1RegionState;

/* ---- Phase 1: collect gaps + submit first-pass alignments (no run) ----
 * tseq_buf: caller-provided scratch buffer (>= max gap target length), or NULL
 * to allocate per-gap internally. The GPU multialign API does not consume
 * splice-junction info, so no junc buffer is needed. */
static int mm_align1_gpu_submit(void* km, const mm_mapopt_t* opt, const mm_idx_t* mi, int qlen,
    uint8_t* qseq0[2], mm_reg1_t* r, mm_reg1_t* r2, int n_a, mm128_t* a, int extra_flag, int rev,
    int rid, int32_t as1, int32_t cnt1, int32_t rs, int32_t qs, uint8_t* tseq_buf, int bw_long,
    GpuAlignState** out_state, mm_gpu_align_ctx_t* gpu_align_ctx, int tid)
{
	GpuAlignState* st = (GpuAlignState*)kmalloc(km, sizeof(GpuAlignState));
	st->gmeta = (GapMeta*)kmalloc(km, cnt1 * sizeof(GapMeta));
	st->ez_arr = (ksw_extz_t*)kcalloc(km, cnt1, sizeof(ksw_extz_t));
	st->zdrop_codes = (int*)kcalloc(km, cnt1, sizeof(int));
	st->n_gaps = 0;
	st->km = km;
	st->opt = opt;
	st->mi = mi;
	st->qlen = qlen;
	st->qseq0 = qseq0;
	st->r = r;
	st->r2 = r2;
	st->n_a = n_a;
	st->a = a;
	st->extra_flag = extra_flag;
	st->rev = rev;
	st->rid = rid;
	st->as1 = as1;
	st->cnt1 = cnt1;
	st->gpu_align_ctx = gpu_align_ctx;
	st->tid = tid;

	uint8_t* qseq;
	int32_t i, rs2 = rs, qs2 = qs;
	int32_t re = 0, qe = 0;

	for (i = 1; i < cnt1; ++i) {
		if ((a[as1 + i].y & (MM_SEED_IGNORE | MM_SEED_TANDEM)) && i != cnt1 - 1) continue;
		mm_adjust_minier(mi, qseq0, &a[as1 + i], &re, &qe);
		if (i == cnt1 - 1 || (a[as1 + i].y & MM_SEED_LONG_JOIN) || (qe - qs2 >= opt->min_ksw_len && re - rs2 >= opt->min_ksw_len)) {
			int bw1 = bw_long;
			uint8_t* tseq_local = tseq_buf;
			int need_free = 0;
			if (!tseq_local) {
				tseq_local = (uint8_t*)kmalloc(km, re - rs2);
				need_free = 1;
			}
			if (a[as1 + i].y & MM_SEED_LONG_JOIN)
				bw1 = qe - qs2 > re - rs2 ? qe - qs2 : re - rs2;
			if (opt->flag & MM_F_QSTRAND) {
				qseq = &qseq0[0][qs2];
				mm_idx_getseq2(mi, rev, rid, rs2, re, tseq_local);
			} else {
				qseq = &qseq0[rev][qs2];
				mm_idx_getseq(mi, rid, rs2, re, tseq_local);
			}
			st->gmeta[st->n_gaps].rs = rs2;
			st->gmeta[st->n_gaps].qs = qs2;
			st->gmeta[st->n_gaps].re = re;
			st->gmeta[st->n_gaps].qe = qe;
			st->gmeta[st->n_gaps].bw1 = bw1;
			st->gmeta[st->n_gaps].a_idx = i;
			ksw_extd2_gpu_multialign_submit(st->gpu_align_ctx, st->tid, km, qe - qs2, qseq,
			    re - rs2, tseq_local, bw1, &st->ez_arr[st->n_gaps]);
			st->n_gaps++;
			rs2 = re;
			qs2 = qe;
			if (need_free) kfree(km, tseq_local);
		}
	}
	st->re1 = re;
	st->qe1 = qe;
	st->dropped = 0;
	st->n_sp1 = 0;
	st->n_sp2 = 0;
	*out_state = st;
	return st->n_gaps;
}

/* ---- Phase 2a: zdrop check + submit zdrop1 gaps (no run) ----
 * tseq: caller-provided scratch buffer, or NULL to allocate per-gap. */
static void mm_align1_gpu_zdrop1_submit(GpuAlignState* st, uint8_t* tseq, int8_t* mat)
{
	void* km = st->km;
	const mm_mapopt_t* opt = st->opt;
	const mm_idx_t* mi = st->mi;
	uint8_t** qseq0 = st->qseq0;
	int rev = st->rev, rid = st->rid;
	uint8_t* qseq;
	int g;

	st->n_sp1 = 0;
	for (g = 0; g < st->n_gaps; g++) {
		GapMeta* gm = &st->gmeta[g];
		uint8_t* tseq_local = tseq;
		int need_free = 0;
		if (!tseq_local) {
			tseq_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
			need_free = 1;
		}
		if (opt->flag & MM_F_QSTRAND) {
			qseq = &qseq0[0][gm->qs];
			mm_idx_getseq2(mi, rev, rid, gm->rs, gm->re, tseq_local);
		} else {
			qseq = &qseq0[rev][gm->qs];
			mm_idx_getseq(mi, rid, gm->rs, gm->re, tseq_local);
		}
		st->zdrop_codes[g] = mm_test_zdrop(
		    km, opt, qseq, tseq_local, st->ez_arr[g].n_cigar, st->ez_arr[g].cigar, mat);
		if (st->zdrop_codes[g] == 1) {
			if (st->ez_arr[g].n_cigar > 0) {
				kfree(km, st->ez_arr[g].cigar);
				st->ez_arr[g].cigar = NULL;
				st->ez_arr[g].n_cigar = 0;
				st->ez_arr[g].m_cigar = 0;
			}
			ksw_extd2_gpu_multialign_submit(st->gpu_align_ctx, st->tid, km, gm->qe - gm->qs,
			    qseq, gm->re - gm->rs, tseq_local, gm->bw1, &st->ez_arr[g]);
			st->n_sp1++;
		}
		if (need_free) kfree(km, tseq_local);
	}
}

/* ---- Phase 2b: submit zdrop2 (inversion zdrop) gaps (no run) ----
 * tseq: caller-provided scratch buffer, or NULL to allocate per-gap. */
static void mm_align1_gpu_zdrop2_submit(GpuAlignState* st, uint8_t* tseq)
{
	void* km = st->km;
	const mm_mapopt_t* opt = st->opt;
	const mm_idx_t* mi = st->mi;
	uint8_t** qseq0 = st->qseq0;
	int rev = st->rev, rid = st->rid;
	uint8_t* qseq;
	int g;

	st->n_sp2 = 0;
	for (g = 0; g < st->n_gaps; g++) {
		if (st->zdrop_codes[g] != 2) continue;
		GapMeta* gm = &st->gmeta[g];
		uint8_t* tseq_local = tseq;
		int need_free = 0;
		if (!tseq_local) {
			tseq_local = (uint8_t*)kmalloc(km, gm->re - gm->rs);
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
			st->ez_arr[g].n_cigar = 0;
			st->ez_arr[g].m_cigar = 0;
		}
		ksw_extd2_gpu_multialign_submit(st->gpu_align_ctx, st->tid, km, gm->qe - gm->qs, qseq,
		    gm->re - gm->rs, tseq_local, gm->bw1, &st->ez_arr[g]);
		st->n_sp2++;
		if (need_free) kfree(km, tseq_local);
	}
}

/* ---- Phase 4: CIGAR accumulation + z-drop finalization ---- */
static void mm_align1_gpu_finish(GpuAlignState* st)
{
	void* km = st->km;
	const mm_mapopt_t* opt = st->opt;
	mm_reg1_t* r = st->r;
	mm_reg1_t* r2 = st->r2;
	mm128_t* a = st->a;
	int32_t as1 = st->as1;
	int g;

	for (g = 0; g < st->n_gaps; g++) {
		GapMeta* gm = &st->gmeta[g];
		ksw_extz_t* ez_g = &st->ez_arr[g];
		int j;

		if (ez_g->n_cigar > 0)
			mm_append_cigar(r, ez_g->n_cigar, ez_g->cigar);
		if (ez_g->zdropped) {
			if (!r->p) {
				uint32_t capacity = sizeof(mm_extra_t) / 4;
				kroundup32(capacity);
				r->p = (mm_extra_t*)calloc(capacity, 4);
				r->p->capacity = capacity;
			}
			for (j = gm->a_idx - 1; j >= 0; --j)
				if ((int32_t)a[as1 + j].x <= gm->rs + ez_g->max_t) break;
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
			st->re1 = gm->re;
			st->qe1 = gm->qe;
		}
	}

	kfree(km, st->gmeta);
	st->gmeta = NULL;
	kfree(km, st->ez_arr);
	st->ez_arr = NULL;
	kfree(km, st->zdrop_codes);
	st->zdrop_codes = NULL;
	/* Caller must kfree(km, st) after reading re1/qe1/dropped */
}
/* ---- mm_align1_setup: pre-GPU setup + left extension ----
 * Returns 1 if GPU alignment should proceed (GPU flag set, not SR, dual-affine).
 * Returns 0 if the caller should fall back to CPU alignment.
 * Allocates state->km memory for tseq/junc; the finalize phase frees them. */
static int mm_align1_setup(void* km, const mm_mapopt_t* opt, const mm_idx_t* mi,
    int qlen, uint8_t* qseq0[2],
    mm_reg1_t* r, mm_reg1_t* r2, int n_a, mm128_t* a,
    ksw_extz_t* ez, int splice_flag,
    Mm1RegionState* st, const mm_core_ctx_t* ctx,
    mm_gpu_align_ctx_t* gpu_align_ctx)
{
	int is_sr = !!(opt->flag & MM_F_SR), is_splice = !!(opt->flag & MM_F_SPLICE);
	int32_t rid = a[r->as].x << 1 >> 33, rev = (int)(a[r->as].x >> 63);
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
		rs = (int32_t)a[as1].x + 1 - (int32_t)(a[as1].y >> 32 & 0xff);
		qs = (int32_t)a[as1].y + 1 - (int32_t)(a[as1].y >> 32 & 0xff);
		re = (int32_t)a[as1 + cnt1 - 1].x + 1;
		qe = (int32_t)a[as1 + cnt1 - 1].y + 1;
	} else {
		if (!(opt->flag & MM_F_NO_END_FLT)) {
			if (is_splice)
				mm_fix_bad_ends_splice(km, opt, mi, r, mat, qlen, qseq0, a, &as1, &cnt1);
			else
				mm_fix_bad_ends(r, a, opt->bw, opt->min_chain_score * 2, &as1, &cnt1);
		} else
			as1 = r->as, cnt1 = r->cnt;
		mm_filter_bad_seeds(km, as1, cnt1, a, 10, 40, opt->max_gap >> 1, 10);
		mm_filter_bad_seeds_alt(km, as1, cnt1, a, 30, opt->max_gap >> 1);
		mm_adjust_minier(mi, qseq0, &a[as1], &rs, &qs);
		mm_adjust_minier(mi, qseq0, &a[as1 + cnt1 - 1], &re, &qe);
	}
	assert(cnt1 > 0);

	if (is_splice) {
		if (splice_flag & MM_F_SPLICE_FOR) extra_flag |= rev ? KSW_EZ_SPLICE_REV : KSW_EZ_SPLICE_FOR;
		if (splice_flag & MM_F_SPLICE_REV) extra_flag |= rev ? KSW_EZ_SPLICE_FOR : KSW_EZ_SPLICE_REV;
		if (opt->flag & MM_F_SPLICE_FLANK) extra_flag |= KSW_EZ_SPLICE_FLANK;
	}

	if (is_sr) {
		qs0 = 0;
		qe0 = qlen;
		l = qs;
		l += l * opt->a + opt->end_bonus > opt->q ? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		rs0 = rs - l > 0 ? rs - l : 0;
		l = qlen - qe;
		l += l * opt->a + opt->end_bonus > opt->q ? (l * opt->a + opt->end_bonus - opt->q) / opt->e : 0;
		re0 = re + l < (int32_t)mi->seq[rid].len ? re + l : mi->seq[rid].len;
	} else {
		rs0 = (int32_t)a[r->as].x + 1 - (int32_t)(a[r->as].y >> 32 & 0xff);
		qs0 = (int32_t)a[r->as].y + 1 - (int32_t)(a[r->as].y >> 32 & 0xff);
		if (rs0 < 0) rs0 = 0;
		assert(qs0 >= 0);
		rs1 = qs1 = 0;
		for (i = r->as - 1, l = 0; i >= 0 && a[i].x >> 32 == a[r->as].x >> 32; --i) {
			int32_t x = (int32_t)a[i].x + 1 - (int32_t)(a[i].y >> 32 & 0xff);
			int32_t y = (int32_t)a[i].y + 1 - (int32_t)(a[i].y >> 32 & 0xff);
			if (x < rs0 && y < qs0) {
				if (++l > opt->min_cnt) {
					l = rs0 - x > qs0 - y ? rs0 - x : qs0 - y;
					rs1 = rs0 - l;
					qs1 = qs0 - l;
					if (rs1 < 0) rs1 = 0;
					break;
				}
			}
		}
		if (qs > 0 && rs > 0) {
			l = qs < opt->max_gap ? qs : opt->max_gap;
			qs1 = qs1 > qs - l ? qs1 : qs - l;
			qs0 = qs0 < qs1 ? qs0 : qs1;
			l += l * opt->a > opt->q ? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap ? l : opt->max_gap;
			l = l < rs ? l : rs;
			rs1 = rs1 > rs - l ? rs1 : rs - l;
			rs0 = rs0 < rs1 ? rs0 : rs1;
			rs0 = rs0 < rs ? rs0 : rs;
		} else
			rs0 = rs, qs0 = qs;
		re0 = (int32_t)a[r->as + r->cnt - 1].x + 1;
		qe0 = (int32_t)a[r->as + r->cnt - 1].y + 1;
		re1 = mi->seq[rid].len;
		qe1 = qlen;
		for (i = r->as + r->cnt, l = 0; i < n_a && a[i].x >> 32 == a[r->as].x >> 32; ++i) {
			int32_t x = (int32_t)a[i].x + 1;
			int32_t y = (int32_t)a[i].y + 1;
			if (x > re0 && y > qe0) {
				if (++l > opt->min_cnt) {
					l = x - re0 > y - qe0 ? x - re0 : y - qe0;
					re1 = re0 + l;
					qe1 = qe0 + l;
					break;
				}
			}
		}
		if (qe < qlen && re < (int32_t)mi->seq[rid].len) {
			l = qlen - qe < opt->max_gap ? qlen - qe : opt->max_gap;
			qe1 = qe1 < qe + l ? qe1 : qe + l;
			qe0 = qe0 > qe1 ? qe0 : qe1;
			l += l * opt->a > opt->q ? (l * opt->a - opt->q) / opt->e : 0;
			l = l < opt->max_gap ? l : opt->max_gap;
			l = l < (int32_t)mi->seq[rid].len - re ? l : mi->seq[rid].len - re;
			re1 = re1 < re + l ? re1 : re + l;
			re0 = re0 > re1 ? re0 : re1;
		} else
			re0 = re, qe0 = qe;
	}
	if (a[r->as].y & MM_SEED_SELF) {
		int max_ext = r->qs > r->rs ? r->qs - r->rs : r->rs - r->qs;
		if (r->rs - rs0 > max_ext) rs0 = r->rs - max_ext;
		if (r->qs - qs0 > max_ext) qs0 = r->qs - max_ext;
		max_ext = r->qe > r->re ? r->qe - r->re : r->re - r->qe;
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
		    opt->end_bonus, r->split_inv ? opt->zdrop_inv : opt->zdrop,
		    extra_flag | KSW_EZ_EXTZ_ONLY | KSW_EZ_RIGHT | KSW_EZ_REV_CIGAR, ez, ctx, gpu_align_ctx);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		rs1 = rs - (ez->reach_end ? ez->mqe_t + 1 : ez->max_t + 1);
		qs1 = qs - (ez->reach_end ? qs - qs0 : ez->max_q + 1);
		mm_seq_rev(qs - qs0, qseq);
	} else {
		rs1 = rs;
		qs1 = qs;
	}
	re1 = rs;
	qe1 = qs;
	assert(qs1 >= 0 && rs1 >= 0);

	/* Free temporary tseq/junc — will be re-allocated in finalize */
	kfree(km, tseq);
	kfree(km, junc);

	/* Populate state for subsequent phases */
	memcpy(st->mat, mat, 25);
	st->rs1 = rs1;
	st->qs1 = qs1;
	st->re0 = re0;
	st->qe0 = qe0;
	st->re1 = re1;
	st->qe1 = qe1;
	st->bw = bw;
	st->bw_long = bw_long;
	st->rs = rs;
	st->qs = qs;
	st->re_last = re;
	st->qe_last = qe; /* last anchor — start of right ext */
	st->as1 = as1;
	st->cnt1 = cnt1;
	st->extra_flag = extra_flag;
	st->rev = rev;
	st->rid = rid;
	st->dropped = 0;
	st->is_sr = is_sr;
	st->is_splice = is_splice;
	st->gpu = NULL;
	st->km = km;
	st->opt = opt;
	st->mi = mi;
	st->qlen = qlen;
	st->qseq0 = qseq0;
	st->r = r;
	st->r2 = r2;
	st->n_a = n_a;
	st->a = a;
	st->ez = ez;
	st->splice_flag = splice_flag;
	st->rs0_orig = rs0;

	if ((opt->flag & MM_F_GPU_ALIGN) && !is_sr && opt->q != opt->q2)
		return 1; /* caller handles GPU phases */
	return 0;
}

/* ---- mm_align1_finalize: right extension + coordinate finalization ---- */
static void mm_align1_finalize(Mm1RegionState* st, const mm_core_ctx_t* ctx, mm_gpu_align_ctx_t* gpu_align_ctx)
{
	void* km = st->km;
	const mm_mapopt_t* opt = st->opt;
	const mm_idx_t* mi = st->mi;
	int qlen = st->qlen;
	uint8_t** qseq0 = st->qseq0;
	mm_reg1_t* r = st->r;
	ksw_extz_t* ez = st->ez;
	int rev = st->rev, rid = st->rid;
	int32_t re0 = st->re0, qe0 = st->qe0;
	int32_t rs1 = st->rs1, qs1 = st->qs1;
	int32_t bw = st->bw;
	int extra_flag = st->extra_flag;
	int8_t* mat = st->mat;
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
		re1 = st->gpu->re1;
		qe1 = st->gpu->qe1;
		dropped = st->gpu->dropped;
		kfree(km, st->gpu);
		st->gpu = NULL;
	} else {
		re1 = st->re1;
		qe1 = st->qe1;
		dropped = st->dropped;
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
		    bw, opt->end_bonus, opt->zdrop, extra_flag | KSW_EZ_EXTZ_ONLY, ez, ctx, gpu_align_ctx);
		if (ez->n_cigar > 0) {
			mm_append_cigar(r, ez->n_cigar, ez->cigar);
			r->p->dp_score += ez->max;
		}
		re1 = re_last + (ez->reach_end ? ez->mqe_t + 1 : ez->max_t + 1);
		qe1 = qe_last + (ez->reach_end ? qe0 - qe_last : ez->max_q + 1);
	}
	assert(qe1 <= qlen);

	r->rs = rs1;
	r->re = re1;
	if (!rev || (opt->flag & MM_F_QSTRAND))
		r->qs = qs1, r->qe = qe1;
	else
		r->qs = qlen - qe1, r->qe = qlen - qs1;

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

/* Per-region GPU multialign — runs all 4 GPU phases inline for a single region.
 * Used by mm_align1 (CPU file) when the batched skeleton path isn't taken.
 * Updates *re1 / *qe1 / *dropped on success.  When n_gaps == 0 (single-anchor
 * region with no gaps to fill), this is a silent no-op — the out-pointers
 * stay at their pre-call values, which the caller has already set to rs/qs
 * for correct right extension.  A run() returning <= 0 with gaps queued
 * indicates an unrecoverable GPU error (memory allocation or kernel launch
 * failure); we log and exit rather than silently producing a broken
 * alignment. */
extern "C" void mm_align1_gpu_inplace(void* km, const mm_mapopt_t* opt, const mm_idx_t* mi,
    int qlen, uint8_t* qseq0[2], mm_reg1_t* r, mm_reg1_t* r2, int n_a, mm128_t* a, int extra_flag,
    int rev, int rid, int32_t as1, int32_t cnt1, int32_t rs, int32_t qs, uint8_t* tseq,
    int8_t* mat, int bw_long, int32_t* re1, int32_t* qe1, int* dropped,
    mm_gpu_align_ctx_t* gpu_align_ctx, int tid)
{
	GpuAlignState* st = NULL;
	int n_gaps = mm_align1_gpu_submit(km, opt, mi, qlen, qseq0, r, r2, n_a, a, extra_flag, rev, rid,
	    as1, cnt1, rs, qs, tseq, bw_long, &st, gpu_align_ctx, tid);
	if (n_gaps == 0) {
		if (st != NULL) {
			kfree(km, st->gmeta);
			kfree(km, st->ez_arr);
			kfree(km, st->zdrop_codes);
			kfree(km, st);
		}
		return;
	}
	if (ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, extra_flag | KSW_EZ_APPROX_MAX) <= 0) {
		mm_log_error("mm_align1_gpu_inplace: ksw_extd2_gpu_multialign_run() failed "
			     "(n_gaps=%d, qlen=%d) - GPU memory or kernel launch error. Aborting.",
		    n_gaps, qlen);
		exit(EXIT_FAILURE);
	}
	ksw_extd2_gpu_multialign_reset(gpu_align_ctx, tid);
	mm_align1_gpu_zdrop1_submit(st, tseq, mat);
	if (st->n_sp1 > 0) ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, extra_flag);
	mm_align1_gpu_zdrop2_submit(st, tseq);
	if (st->n_sp2 > 0) ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, extra_flag);
	ksw_extd2_gpu_multialign_reset(gpu_align_ctx, tid);
	mm_align1_gpu_finish(st);
	*re1 = st->re1;
	*qe1 = st->qe1;
	*dropped = st->dropped;
	kfree(km, st);
}

/* Cross-region batched alignment skeleton: same as mm_align_skeleton but
 * collects all regions' first-pass gaps before firing a single GPU run().
 * Splice double-strand path falls back to mm_align1 (2 runs per region).
 * Returns the same regs array (possibly reallocated).
 * Caller must call ksw_extd2_gpu_multialign_reset() if needed. */
extern "C" mm_reg1_t* mm_align_skeleton_batched(void* km, const mm_mapopt_t* opt,
    const mm_idx_t* mi, int qlen,
    const char* qstr, int* n_regs_,
    mm_reg1_t* regs, mm128_t* a, const mm_core_ctx_t* ctx,
    mm_gpu_align_ctx_t* gpu_align_ctx, int tid)
{
	MM_PROFILE_ALIGN("align_skeleton_batched");
	int32_t i, n_regs = *n_regs_, n_a;
	uint8_t* qseq0[2];
	ksw_extz_t ez;
	int do_batch = (opt->flag & MM_F_GPU_ALIGN) && !(opt->flag & MM_F_SR) &&
	    opt->q != opt->q2 &&
	    !((opt->flag & MM_F_SPLICE) &&
		(opt->flag & MM_F_SPLICE_FOR) && (opt->flag & MM_F_SPLICE_REV));

	qseq0[0] = (uint8_t*)kmalloc(km, qlen * 2);
	qseq0[1] = qseq0[0] + qlen;
	for (i = 0; i < qlen; ++i) {
		qseq0[0][i] = seq_nt4_table[(uint8_t)qstr[i]];
		qseq0[1][qlen - 1 - i] = qseq0[0][i] < 4 ? 3 - qseq0[0][i] : 4;
	}

	n_a = mm_squeeze_a(km, n_regs, regs, a);
	memset(&ez, 0, sizeof(ksw_extz_t));

	if (!do_batch) {
		/* Fall back to serial path */
		for (i = 0; i < n_regs; ++i) {
			mm_reg1_t r2;
			if ((opt->flag & MM_F_SPLICE) && (opt->flag & MM_F_SPLICE_FOR) && (opt->flag & MM_F_SPLICE_REV)) {
				mm_reg1_t s[2], s2[2];
				int which, trans_strand;
				s[0] = s[1] = regs[i];
				mm_align1(km, opt, mi, qlen, qseq0, &s[0], &s2[0], n_a, a, &ez, MM_F_SPLICE_FOR, ctx, gpu_align_ctx, tid);
				mm_align1(km, opt, mi, qlen, qseq0, &s[1], &s2[1], n_a, a, &ez, MM_F_SPLICE_REV, ctx, gpu_align_ctx, tid);
				if (s[0].p->dp_score > s[1].p->dp_score)
					which = 0, trans_strand = 1;
				else if (s[0].p->dp_score < s[1].p->dp_score)
					which = 1, trans_strand = 2;
				else
					trans_strand = 3, which = (qlen + s[0].p->dp_score) & 1;
				if (which == 0) {
					regs[i] = s[0];
					r2 = s2[0];
					free(s[1].p);
				} else {
					regs[i] = s[1];
					r2 = s2[1];
					free(s[0].p);
				}
				regs[i].p->trans_strand = trans_strand;
			} else {
				mm_align1(km, opt, mi, qlen, qseq0, &regs[i], &r2, n_a, a, &ez, opt->flag, ctx, gpu_align_ctx, tid);
				if (opt->flag & MM_F_SPLICE) regs[i].p->trans_strand = opt->flag & MM_F_SPLICE_FOR ? 1 : 2;
			}
			if (r2.cnt > 0) regs = mm_insert_reg(&r2, i, &n_regs, regs);
			if (i > 0 && regs[i].split_inv && !(opt->flag & MM_F_NO_INV)) {
				mm_reg1_t r_inv;
				if (mm_align1_inv(km, opt, mi, qlen, qseq0, &regs[i - 1], &regs[i], &r_inv, &ez, ctx)) {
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
		Mm1RegionState* states = (Mm1RegionState*)kcalloc(km, n_regs, sizeof(Mm1RegionState));
		/* setup_done[i]: mm_align1_setup ran (left ext done, states[i] valid) */
		int* setup_done = (int*)kcalloc(km, n_regs, sizeof(int));
		/* has_gpu[i]: GPU gaps were submitted for region i */
		int* has_gpu = (int*)kcalloc(km, n_regs, sizeof(int));
		int any_gpu = 0, total_p1 = 0;
		mm_reg1_t* r2s = (mm_reg1_t*)kcalloc(km, n_regs, sizeof(mm_reg1_t));

		/* Phase 1: setup + left extension + submit first-pass gaps for all regions.
		 * One init_batch before the loop so gaps accumulate across all regions.
		 * mat is deterministic from opt; compute once here rather than using
		 * states[i].mat (which isn't populated until after setup runs). */
		{
			int8_t mat0[25];
			ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
			ksw_extd2_gpu_multialign_init_batch(gpu_align_ctx, tid, opt->q, opt->e, opt->q2, opt->e2,
			    mat0, opt->zdrop, -1);
		}
		for (i = 0; i < n_regs; ++i) {
			int ret = mm_align1_setup(km, opt, mi, qlen, qseq0, &regs[i], &r2s[i],
			    n_a, a, &ez, opt->flag, &states[i], ctx, gpu_align_ctx);
			if (ret) {
				setup_done[i] = 1;
				GpuAlignState* gpu_st = NULL;
				int ng = mm_align1_gpu_submit(km, opt, mi, qlen, qseq0, &regs[i], &r2s[i], n_a, a,
				    states[i].extra_flag, states[i].rev, states[i].rid, states[i].as1,
				    states[i].cnt1, states[i].rs, states[i].qs,
				    NULL, /* tseq: allocated per-gap */
				    states[i].bw_long, &gpu_st, gpu_align_ctx, tid);
				if (ng > 0) {
					states[i].gpu = gpu_st;
					has_gpu[i] = 1;
					any_gpu = 1;
					total_p1 += ng;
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
		if (any_gpu && ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, KSW_EZ_APPROX_MAX) > 0) {
			ksw_extd2_gpu_multialign_reset(gpu_align_ctx, tid);
			int any_sp1 = 0, any_sp2 = 0;
			int combined_flag = 0;
			for (i = 0; i < n_regs; ++i)
				if (has_gpu[i]) combined_flag |= states[i].extra_flag;

			/* Phase 2: zdrop1 submit for all GPU regions */
			{
				int8_t mat0[25];
				ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
				ksw_extd2_gpu_multialign_init_batch(gpu_align_ctx, tid, opt->q, opt->e, opt->q2, opt->e2,
				    mat0, opt->zdrop, -1);
			}
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_zdrop1_submit(states[i].gpu, NULL, states[i].mat);
				if (states[i].gpu->n_sp1 > 0) any_sp1 = 1;
			}
			if (any_sp1) ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, combined_flag);

			/* Phase 3: zdrop2 submit for all GPU regions */
			{
				int8_t mat0[25];
				ksw_gen_simple_mat(5, mat0, opt->a, opt->b, opt->sc_ambi);
				ksw_extd2_gpu_multialign_init_batch(gpu_align_ctx, tid, opt->q, opt->e, opt->q2, opt->e2,
				    mat0, opt->zdrop_inv, -1);
			}
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_zdrop2_submit(states[i].gpu, NULL);
				if (states[i].gpu->n_sp2 > 0) any_sp2 = 1;
			}
			if (any_sp2) ksw_extd2_gpu_multialign_run(gpu_align_ctx, tid, combined_flag);

			ksw_extd2_gpu_multialign_reset(gpu_align_ctx, tid);

			/* Phase 4: finish (CIGAR accumulation) for all GPU regions */
			for (i = 0; i < n_regs; ++i) {
				if (!has_gpu[i] || !states[i].gpu) continue;
				mm_align1_gpu_finish(states[i].gpu);
				/* states[i].gpu still allocated; mm_align1_finalize will free it */
			}
		} else if (any_gpu) {
			/* run() returned 0 with gaps queued — unrecoverable GPU error
			 * (memory allocation or kernel launch failure).  Abort rather
			 * than silently producing alignments with missing CIGARs. */
			mm_log_error("mm_align_skeleton_batched: ksw_extd2_gpu_multialign_run() failed "
				     "(qlen=%d, n_regs=%d, total_p1=%d) - GPU memory or kernel launch "
				     "error. Aborting.",
			    qlen, n_regs, total_p1);
			exit(EXIT_FAILURE);
		}

		/* Finalize pass — right extension + coordinate finalization for all regions.
		 * Done before any mm_insert_reg so states[i].r == &regs[i] remains valid. */
		int orig_n_regs = n_regs;
		for (i = 0; i < orig_n_regs; ++i) {
			if (setup_done[i]) {
				/* mm_align1_finalize reads re1/qe1/dropped from states[i].gpu (if GPU) */
				mm_align1_finalize(&states[i], ctx, gpu_align_ctx);
			} else if (regs[i].cnt > 0) {
				/* mm_align1_setup returned 0 (r->cnt==0) — full CPU fallback */
				mm_reg1_t r2_cpu;
				mm_align1(km, opt, mi, qlen, qseq0, &regs[i], &r2_cpu, n_a, a, &ez, opt->flag, ctx, gpu_align_ctx, tid);
				/* Save r2_cpu in r2s slot for insertion below */
				if (r2_cpu.cnt > 0) r2s[i] = r2_cpu;
				if (opt->flag & MM_F_SPLICE) regs[i].p->trans_strand = opt->flag & MM_F_SPLICE_FOR ? 1 : 2;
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
					mm_align1(km, opt, mi, qlen, qseq0, &regs[j], &r2_of_r2, n_a, a, &ez, opt->flag, ctx, gpu_align_ctx, tid);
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
				if (mm_align1_inv(km, opt, mi, qlen, qseq0, &regs[i - 1], &regs[i], &r_inv, &ez, ctx)) {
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
	if (!(opt->flag & MM_F_SR) && !opt->split_prefix && qlen >= opt->rank_min_len) {
		mm_update_dp_max(qlen, *n_regs_, regs, opt->rank_frac, opt->a, opt->b);
		mm_filter_regs(opt, qlen, n_regs_, regs);
	}
	mm_hit_sort(km, n_regs_, regs, opt->alt_drop);
	MM_PROFILE_RANGE_POP();
	return regs;
}
