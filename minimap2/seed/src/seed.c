#include "kalloc.h"
#include "ksort.h"
#include "misc.h"
#include "index.h"
#include "seed_priv.h"

/**
 * Filter minimizers that occur too frequently in the query sequence
 * Removes minimizers that appear more than q_occ_max times AND more than q_occ_frac of total minimizers
 * @param km           Thread-local memory pool; using NULL falls back to malloc()
 * @param mv           Vector of minimizers (mm128_t); filtered in place
 * @param q_occ_max    Maximum occurrences threshold (absolute count)
 * @param q_occ_frac   Maximum occurrences threshold (fraction of total minimizers)
 */
void mm_seed_mz_flt(void* km, mm128_v* mv, int32_t q_occ_max, float q_occ_frac)
{
	mm128_t* a;
	size_t i, j, st;
	if (mv->n <= q_occ_max || q_occ_frac <= 0.0f || q_occ_max <= 0) return;
	KMALLOC(km, a, mv->n);
	for (i = 0; i < mv->n; ++i)
		a[i].x = mv->a[i].x, a[i].y = i;
	radix_sort_128x(a, a + mv->n);
	for (st = 0, i = 1; i <= mv->n; ++i) {
		if (i == mv->n || a[i].x != a[st].x) {
			int32_t cnt = i - st;
			if (cnt > q_occ_max && cnt > mv->n * q_occ_frac)
				for (j = st; j < i; ++j)
					mv->a[a[j].y].x = 0;
			st = i;
		}
	}
	kfree(km, a);
	for (i = j = 0; i < mv->n; ++i)
		if (mv->a[i].x != 0)
			mv->a[j++] = mv->a[i];
	mv->n = j;
}

/**
 * Collect all seed matches from the index for each minimizer
 * For each minimizer in mv, look up its hits in the index and create a seed entry
 * @param km    Thread-local memory pool; using NULL falls back to malloc()
 * @param mi    Minimap2 index containing reference k-mer positions
 * @param mv    Vector of minimizers from the query sequence
 * @param n_m_  Output: number of seeds collected
 * @return      Array of mm_seed_t entries with index lookup results
 */
mm_seed_t* mm_seed_collect_all(void* km, const mm_idx_t* mi, const mm128_v* mv, int32_t* n_m_)
{
	mm_seed_t* m;
	size_t i;
	int32_t k;
	m = (mm_seed_t*)kmalloc(km, mv->n * sizeof(mm_seed_t));
	for (i = k = 0; i < mv->n; ++i) {
		const uint64_t* cr;
		mm_seed_t* q;
		mm128_t* p = &mv->a[i];
		uint32_t q_pos = (uint32_t)p->y, q_span = p->x & 0xff;
		int t;
		cr = mm_idx_get(mi, p->x >> 8, &t);
		if (t == 0) continue;
		q = &m[k++];
		q->q_pos = q_pos, q->q_span = q_span, q->cr = cr, q->n = t, q->seg_id = p->y >> 32;
		q->is_tandem = q->flt = 0;
		if (i > 0 && p->x >> 8 == mv->a[i - 1].x >> 8) q->is_tandem = 1;
		if (i < mv->n - 1 && p->x >> 8 == mv->a[i + 1].x >> 8) q->is_tandem = 1;
	}
	*n_m_ = k;
	return m;
}

#define MAX_MAX_HIGH_OCC 128

/**
 * Selectively mark high-occurrence seeds for filtering using a binomial heap
 * For each streak of high-occ minimizers, retain only the top max_high_occ seeds with lowest occurrence
 * @param n            Number of seeds in array
 * @param a            Array of seeds to filter; flt field is set for seeds to discard
 * @param len          Query sequence length
 * @param max_occ      Occurrence threshold; seeds with n > max_occ are considered high-occ
 * @param max_max_occ  Hard threshold; seeds with n > max_max_occ are always filtered
 * @param dist         Distance parameter to calculate max_high_occ = (pe - ps) / dist
 */
void mm_seed_select(int32_t n, mm_seed_t* a, int len, int max_occ, int max_max_occ, int dist)
{ // for high-occ minimizers, choose up to max_high_occ in each high-occ streak
	extern void ks_heapdown_uint64_t(size_t i, size_t n, uint64_t*);
	extern void ks_heapmake_uint64_t(size_t n, uint64_t*);
	int32_t i, last0, m;
	uint64_t b[MAX_MAX_HIGH_OCC]; // this is to avoid a heap allocation

	if (n == 0 || n == 1) return;
	for (i = m = 0; i < n; ++i)
		if (a[i].n > max_occ) ++m;
	if (m == 0) return; // no high-frequency k-mers; do nothing
	for (i = 0, last0 = -1; i <= n; ++i) {
		if (i == n || a[i].n <= max_occ) {
			if (i - last0 > 1) {
				int32_t ps = last0 < 0 ? 0 : (uint32_t)a[last0].q_pos >> 1;
				int32_t pe = i == n ? len : (uint32_t)a[i].q_pos >> 1;
				int32_t j, k, st = last0 + 1, en = i;
				int32_t max_high_occ = (int32_t)((double)(pe - ps) / dist + .499);
				if (max_high_occ > 0) {
					if (max_high_occ > MAX_MAX_HIGH_OCC)
						max_high_occ = MAX_MAX_HIGH_OCC;
					for (j = st, k = 0; j < en && k < max_high_occ; ++j, ++k)
						b[k] = (uint64_t)a[j].n << 32 | j;
					ks_heapmake_uint64_t(k, b); // initialize the binomial heap
					for (; j < en; ++j) { // if there are more, choose top max_high_occ
						if (a[j].n < (int32_t)(b[0] >> 32)) { // then update the heap
							b[0] = (uint64_t)a[j].n << 32 | j;
							ks_heapdown_uint64_t(0, k, b);
						}
					}
					for (j = 0; j < k; ++j) a[(uint32_t)b[j]].flt = 1;
				}
				for (j = st; j < en; ++j) a[j].flt ^= 1;
				for (j = st; j < en; ++j)
					if (a[j].n > max_max_occ)
						a[j].flt = 1;
			}
			last0 = i;
		}
	}
}

/**
 * Collect seed matches and filter high-occurrence seeds
 * Main function that collects all seeds, applies occurrence filtering, and tracks statistics
 * @param km            Thread-local memory pool; using NULL falls back to malloc()
 * @param _n_m          Output: number of seeds after filtering
 * @param qlen          Query sequence length
 * @param max_occ       Occurrence threshold for filtering
 * @param max_max_occ   Hard occurrence threshold (always filter if exceeded)
 * @param dist          Distance parameter for selective filtering
 * @param mi            Minimap2 index
 * @param mv            Vector of minimizers from query
 * @param n_a           Output: total number of anchors (sum of seed occurrences)
 * @param rep_len       Output: total length of repetitive regions (filtered seeds)
 * @param n_mini_pos    Output: number of minimizer positions retained
 * @param mini_pos      Output: array of minimizer positions encoded as (span<<32)|pos
 * @return              Array of filtered seeds
 */
mm_seed_t* mm_collect_matches(void* km, int* _n_m, int qlen, int max_occ, int max_max_occ, int dist, const mm_idx_t* mi, const mm128_v* mv, int64_t* n_a, int* rep_len, int* n_mini_pos, uint64_t** mini_pos)
{
	int rep_st = 0, rep_en = 0, n_m, n_m0;
	size_t i;
	mm_seed_t* m;
	*n_mini_pos = 0;
	*mini_pos = (uint64_t*)kmalloc(km, mv->n * sizeof(uint64_t));
	m = mm_seed_collect_all(km, mi, mv, &n_m0);
	if (dist > 0 && max_max_occ > max_occ) {
		mm_seed_select(n_m0, m, qlen, max_occ, max_max_occ, dist);
	} else {
		for (i = 0; i < n_m0; ++i)
			if (m[i].n > max_occ)
				m[i].flt = 1;
	}
	for (i = 0, n_m = 0, *rep_len = 0, *n_a = 0; i < n_m0; ++i) {
		mm_seed_t* q = &m[i];
		//fprintf(stderr, "X\t%d\t%d\t%d\n", q->q_pos>>1, q->n, q->flt);
		if (q->flt) {
			int en = (q->q_pos >> 1) + 1, st = en - q->q_span;
			if (st > rep_en) {
				*rep_len += rep_en - rep_st;
				rep_st = st, rep_en = en;
			} else
				rep_en = en;
		} else {
			*n_a += q->n;
			(*mini_pos)[(*n_mini_pos)++] = (uint64_t)q->q_span << 32 | q->q_pos >> 1;
			m[n_m++] = *q;
		}
	}
	*rep_len += rep_en - rep_st;
	*_n_m = n_m;
	return m;
}
