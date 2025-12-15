#include <stdlib.h>
#include <string.h>
#include <assert.h>
#include <errno.h>
#include "kthread.h"
#include "kvec.h"
#include "kalloc.h"
#include "sdust.h"
#include "mmpriv.h"
#include "map_priv.h"
#include "khash.h"

#ifdef ENABLE_GPU_CODE
#include "gpu/plutils.h"
#endif

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

// Free chain_read_t pointers except a, because it is freed separately.
static inline void free_read(chain_read_t *in, void *km) {
	if (in->qseqs) kfree(km, in->qseqs);
	if (in->qlens) kfree(km, in->qlens);

//DEBUG: for SCORE CHECK after chaining
#if defined(DEBUG_CHECK) && 0
	if (in->f) kfree(km, in->f);
	if (in->p) kfree(km, in->p);
	in->f = 0, in->p = 0;
#endif
	in->qseqs = 0, in->qlens = 0;
	in->a = 0, in->u = 0;
}

/**
 * mm_tbuf_init: Initialize a thread buffer with memory pool
 * @return: pointer to newly initialized mm_tbuf_t structure
 *
 * This function allocates and initializes a per-thread buffer used for memory management
 * during sequence mapping. Each thread gets its own memory pool (km) to minimize contention.
 * The debug flag can suppress km allocation for testing purposes.
 */
mm_tbuf_t *mm_tbuf_init(void)
{
	mm_tbuf_t *b;
	b = (mm_tbuf_t *)calloc(1, sizeof(mm_tbuf_t));
	if (!(mm_dbg_flag & 1))
		b->km = km_init();
	return b;
}

/**
 * mm_tbuf_destroy: Deallocate thread buffer and clean up memory pool
 * @b: pointer to mm_tbuf_t to destroy
 *
 * Releases all resources associated with a thread buffer including the memory pool.
 * Safe to call with NULL pointer.
 */
void mm_tbuf_destroy(mm_tbuf_t *b)
{
	if (b == 0)
		return;
	km_destroy(b->km);
	free(b);
}

/**
 * mm_tbuf_get_km: Get memory pool pointer from thread buffer
 * @b: pointer to mm_tbuf_t
 * @return: void* pointer to the memory pool (km) contained in the buffer
 *
 * Simple accessor function to retrieve the memory pool from a thread buffer.
 * This allows other functions to allocate memory from the thread-local pool.
 */
void *mm_tbuf_get_km(mm_tbuf_t *b)
{
	return b->km;
}

/**
 * mm_trbuf_batch_init: Initialize a batch of reads for pipelined processing
 * @batch_: pointer to mm_batch_trbuf_t to initialize
 * @batch_max_reads: maximum number of reads this batch can hold
 *
 * Prepares a read batch by allocating space for chain_read_t structures and
 * creating a dedicated memory pool. Batches accumulate reads for processing
 * (either CPU or GPU chaining depending on configuration).
 */
static void mm_trbuf_batch_init(mm_batch_trbuf_t* batch_, int batch_max_reads)
{
	batch_->count = 0;
	batch_->total_n = 0;
	batch_->reads = (chain_read_t*)malloc(sizeof(chain_read_t) * batch_max_reads);
	memset(batch_->reads, 0, sizeof(chain_read_t) * batch_max_reads);
	batch_->batchid = -1;
	batch_->km = km_init();
}

/**
 * mm_trbuf_batch_reset: Reset a batch after processing - free reads and manage memory
 * @batch_: pointer to mm_batch_trbuf_t to reset
 * @batch_max_reads: (unused) maximum number of reads in batch
 * @opt: mapping options (used for memory limit settings)
 * 
 * Clears all reads from a batch and validates memory pool consistency.
 * May destroy and reinitialize the memory pool if it has grown too large.
 * This is crucial for maintaining reasonable memory usage across many reads.
 */
static void mm_trbuf_batch_reset(mm_batch_trbuf_t* batch_, int batch_max_reads, const mm_mapopt_t* opt)
{
	// free all the reads in the batch
	for (int i = 0; i < batch_->count; i++) {
		free_read(&batch_->reads[i], batch_->km);
	}

	/* reset memory pool km */
	km_stat_t kmst;
	if (batch_->km) {
		chain_read_t* last_read = batch_->reads + batch_->count;
		km_stat(batch_->km, &kmst);
		if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
			fprintf(stderr, "QM\t%s\t%d\tBid=%d\tcap=%ld,avail=%ld,nCore=%ld,largest=%ld\n",
			    last_read->seq.name, last_read->seq.qlen_sum, batch_->batchid, kmst.capacity, kmst.available, kmst.n_cores, kmst.largest);
		assert(kmst.n_blocks == kmst.n_cores); // otherwise, there is a memory leak
		assert(kmst.capacity == kmst.meta_size + kmst.available);
		if (kmst.largest > 1U << 28 || (opt->cap_kalloc > 0 && kmst.capacity > opt->cap_kalloc)) {
			if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
				fprintf(stderr, "[W::%s] reset thread-local memory after read %s\n", __func__, last_read->seq.name);
			km_destroy(batch_->km);
			batch_->km = km_init();
		}
	}

	batch_->count = 0;
	batch_->total_n = 0;
	batch_->batchid = -1;
}

/**
 * mm_trbuf_batch_destroy: Complete cleanup of a batch - destroy reads and memory pool
 * @batch_: pointer to mm_batch_trbuf_t to destroy
 * 
 * Performs full cleanup of a read batch including all contained reads, associated data,
 * and the dedicated memory pool. Validates memory consistency before destroying.
 */
static void mm_trbuf_batch_destroy(mm_batch_trbuf_t* batch_)
{
	// free reads in the batch
	for (int i = 0; i < batch_->count; i++) {
		free_read(&batch_->reads[i], batch_->km);
	}
	batch_->batchid = -1;
	batch_->total_n = 0;
	batch_->count = 0;
	/* clean memory pool */
	km_stat_t kmst;
	if (batch_->km) {
		km_stat(batch_->km, &kmst);
		if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
			fprintf(stderr, "Destroy memory pool cap=%ld,avail=%ld,nCore=%ld,largest=%ld\n",
			    kmst.capacity, kmst.available, kmst.n_cores, kmst.largest);
		assert(kmst.n_blocks == kmst.n_cores); // otherwise, there is a memory leak
		assert(kmst.capacity == kmst.meta_size + kmst.available);
		km_destroy(batch_->km);
		batch_->km = 0;
	}
	free(batch_->reads);
	batch_->reads = 0;
}

/**
 * mm_trbuf_init: Initialize thread read batch buffer with 3-batch pipelining
 * @batch_max_reads: max reads per batch
 * @opt: mapping options
 * @return: pointer to initialized mm_trbuf_t structure
 *
 * Creates a pipelined buffering system with 3 batches:
 * - acc_batch: accumulates reads (CPU processes seeds)
 * - pending_batch: ready for chaining (CPU or GPU)
 * - launched_batch: chaining in progress (batch being processed)
 * This enables overlap of seeding, chaining, and alignment stages.
 */
static mm_trbuf_t* mm_trbuf_init(const int batch_max_reads, const mm_mapopt_t* opt)
{
	mm_trbuf_t* tr;
	tr = (mm_trbuf_t*)calloc(1, sizeof(mm_trbuf_t));
	tr->is_full = 0;
	tr->is_pending = 0;
	tr->has_launched = 0;
	mm_trbuf_batch_init(&tr->acc_batch, batch_max_reads);
	tr->acc_batch.batchid = 0;
	mm_trbuf_batch_init(&tr->pending_batch, batch_max_reads);
	tr->pending_batch.batchid = 1;
	mm_trbuf_batch_init(&tr->launched_batch, batch_max_reads);
	tr->launched_batch.batchid = 2;
	return tr;
}

/**
 * mm_trbuf_destroy: Destroy all 3 batches in thread read buffer
 * @tr: pointer to mm_trbuf_t to destroy
 * 
 * Cleans up the entire pipelined batch system by destroying each of the three
 * batches (accumulation, pending, and launched) and freeing the container.
 */
static void mm_trbuf_destroy(mm_trbuf_t* tr)
{
	if (tr == 0) return;
	mm_trbuf_batch_destroy(&tr->acc_batch);
	mm_trbuf_batch_destroy(&tr->pending_batch);
	mm_trbuf_batch_destroy(&tr->launched_batch);
	free(tr);
}

static step_t* init_step(pipeline_t* p)
{
	int with_qual = (!!(p->opt->flag & MM_F_OUT_SAM) && !(p->opt->flag & MM_F_NO_QUAL));
	int with_comment = !!(p->opt->flag & MM_F_COPY_COMMENT);
	int frag_mode = (p->n_fp > 1 || !!(p->opt->flag & MM_F_FRAG_MODE));
	step_t* s;
	s = (step_t*)calloc(1, sizeof(step_t));
	if (p->n_fp > 1)
		s->seq = mm_bseq_read_frag2(p->n_fp, p->fp, p->mini_batch_size, with_qual, with_comment, &s->n_seq);
	else
		s->seq = mm_bseq_read3(p->fp[0], p->mini_batch_size, with_qual, with_comment, frag_mode, &s->n_seq);
	if (s->seq) {
		s->p = p;
		for (int i = 0; i < s->n_seq; ++i)
			s->seq[i].rid = p->n_processed++;
		s->buf = (mm_tbuf_t**)calloc(p->n_threads, sizeof(mm_tbuf_t*));
		for (int i = 0; i < p->n_threads; ++i)
			s->buf[i] = mm_tbuf_init();

		s->n_reg = (int*)calloc(5 * s->n_seq, sizeof(int));
		s->seg_off = s->n_reg + s->n_seq; // seg_off, n_seg, rep_len and frag_gap are allocated together with n_reg
		s->n_seg = s->seg_off + s->n_seq;
		s->rep_len = s->n_seg + s->n_seq;
		s->frag_gap = s->rep_len + s->n_seq;
		s->reg = (mm_reg1_t**)calloc(s->n_seq, sizeof(mm_reg1_t*));
		for (int i = 1, j = 0; i <= s->n_seq; ++i)
			if (i == s->n_seq || !frag_mode || !mm_qname_same(s->seq[i - 1].name, s->seq[i].name)) {
				s->n_seg[s->n_frag] = i - j;
				s->seg_off[s->n_frag++] = j;
				j = i;
			}
		s->batch_max_anchors = SIZE_MAX;
		s->batch_max_reads = N_ACCUM;
		s->gpu_min_n = s->p->opt->gpu_chain_min_n;
		s->trbuf = (mm_trbuf_t**)calloc(s->p->n_threads, sizeof(mm_trbuf_t*));
		for (int i = 0; i < s->p->n_threads; ++i)
			s->trbuf[i] = mm_trbuf_init(s->batch_max_reads, s->p->opt);
		return s;
	} else
		free(s);
	return NULL;
}

static void free_step(step_t* s)
{
	for (int i = 0; i < s->p->n_threads; ++i)
		mm_trbuf_destroy(s->trbuf[i]);
	free(s->trbuf);
	for (int k = 0; k < s->n_frag; ++k) {
		int seg_st = s->seg_off[k], seg_en = s->seg_off[k] + s->n_seg[k];
		for (int i = seg_st; i < seg_en; ++i) {
			for (int j = 0; j < s->n_reg[i]; ++j)
				free(s->reg[i][j].p);
			free(s->reg[i]);
			free(s->seq[i].seq);
			free(s->seq[i].name);
			if (s->seq[i].qual)
				free(s->seq[i].qual);
			if (s->seq[i].comment)
				free(s->seq[i].comment);
		}
	}
	for (int i = 0; i < s->p->n_threads; ++i)
		mm_tbuf_destroy(s->buf[i]);
	free(s->buf);
	free(s->reg);
	free(s->n_reg);
	free(s->seq); // seg_off, n_seg, rep_len and frag_gap were allocated with reg; no memory leak here
	if (mm_verbose >= 3)
		fprintf(stderr, "[M::%s::%.3f*%.2f] mapped %d sequences\n", __func__, realtime() - mm_realtime0, cputime() / (realtime() - mm_realtime0), s->n_seq);
	free(s);
}

/**
 * mm_dust_minier: Filter out minimizers that overlap with low-complexity regions (DUST)
 * @km: memory pool for allocation
 * @n: number of minimizers
 * @a: array of mm128_t minimizers
 * @l_seq: sequence length
 * @seq: sequence string
 * @sdust_thres: SDUST threshold (<=0 disables filtering)
 * @return: number of minimizers kept after filtering
 *
 * Uses SDUST algorithm to identify low-complexity regions and removes minimizers
 * that have >50% overlap with these regions. This prevents spurious matches in
 * repetitive or low-complexity sequence regions.
 */
static int mm_dust_minier(void *km, int n, mm128_t *a, int l_seq, const char *seq, int sdust_thres)
{
	int n_dreg, j, k, u = 0;
	const uint64_t *dreg;
	sdust_buf_t *sdb;
	if (sdust_thres <= 0)
		return n;
	sdb = sdust_buf_init(km);
	dreg = sdust_core((const uint8_t *)seq, l_seq, sdust_thres, 64, &n_dreg, sdb);
	for (j = k = 0; j < n; ++j)
	{ // squeeze out minimizers that significantly overlap with LCRs
		int32_t qpos = (uint32_t)a[j].y >> 1, span = a[j].x & 0xff;
		int32_t s = qpos - (span - 1), e = s + span;
		while (u < n_dreg && (int32_t)dreg[u] <= s)
			++u;
		if (u < n_dreg && (int32_t)(dreg[u] >> 32) < e)
		{
			int v, l = 0;
			for (v = u; v < n_dreg && (int32_t)(dreg[v] >> 32) < e; ++v)
			{ // iterate over LCRs overlapping this minimizer
				int ss = s > (int32_t)(dreg[v] >> 32) ? s : dreg[v] >> 32;
				int ee = e < (int32_t)dreg[v] ? e : (uint32_t)dreg[v];
				l += ee - ss;
			}
			if (l <= span >> 1)
				a[k++] = a[j]; // keep the minimizer if less than half of it falls in masked region
		}
		else
			a[k++] = a[j];
	}
	sdust_buf_destroy(sdb);
	return k; // the new size
}

/**
 * collect_minimizers: Collect all k-mer minimizers from query sequence(s)
 * @km: memory pool for allocation
 * @opt: mapping options
 * @mi: minimap2 index
 * @n_segs: number of segments (query sequences)
 * @qlens: array of query lengths
 * @seqs: array of query sequences
 * @mv: output vector of mm128_t minimizers
 *
 * Sketches each query segment to find canonical k-mer minimizers. Adjusts positions
 * for multi-segment queries and applies SDUST filtering to remove low-complexity minimizers.
 * This is the first stage of seed-based mapping.
 */
static void collect_minimizers(void *km, const mm_mapopt_t *opt, const mm_idx_t *mi, int n_segs, const int *qlens, const char **seqs, mm128_v *mv)
{
	int i, n, sum = 0;
	mv->n = 0;
	for (i = n = 0; i < n_segs; ++i)
	{
		size_t j;
		mm_sketch(km, seqs[i], qlens[i], mi->w, mi->k, i, mi->flag & MM_I_HPC, mv);
		for (j = n; j < mv->n; ++j)
			mv->a[j].y += sum << 1;
		if (opt->sdust_thres > 0) // mask low-complexity minimizers
			mv->n = n + mm_dust_minier(km, mv->n - n, mv->a + n, qlens[i], seqs[i], opt->sdust_thres);
		sum += qlens[i], n = mv->n;
	}
}

#include "ksort.h"
#define heap_lt(a, b) ((a).x > (b).x)
KSORT_INIT(heap, mm128_t, heap_lt)

/**
 * skip_seed: Decide whether to skip a seed match based on flags
 * @flag: mapping flags (NO_DIAG, NO_DUAL, FOR_ONLY, REV_ONLY)
 * @r: reference anchor position
 * @q: query seed information
 * @qname: query name
 * @qlen: query length
 * @mi: minimap2 index
 * @is_self: output flag indicating self-chain
 * @return: 1 if seed should be skipped, 0 if should be kept
 *
 * Implements various filtering rules:
 * - MM_F_NO_DIAG: skip self-diagonal matches (same sequence, same position)
 * - MM_F_NO_DUAL: skip one direction in all-vs-all mapping
 * - MM_F_FOR_ONLY/MM_F_REV_ONLY: restrict to specific strand
 * Sets is_self flag for self-chain matches to enable cautious extension.
 */
static inline int skip_seed(int flag, uint64_t r, const mm_seed_t *q, const char *qname, int qlen, const mm_idx_t *mi, int *is_self)
{
	*is_self = 0;
	if (qname && (flag & (MM_F_NO_DIAG | MM_F_NO_DUAL)))
	{
		const mm_idx_seq_t *s = &mi->seq[r >> 32];
		int cmp;
		cmp = strcmp(qname, s->name);
		if ((flag & MM_F_NO_DIAG) && cmp == 0 && (int)s->len == qlen)
		{
			if ((uint32_t)r >> 1 == (q->q_pos >> 1))
				return 1; // avoid the diagnonal anchors
			if ((r & 1) == (q->q_pos & 1))
				*is_self = 1; // this flag is used to avoid spurious extension on self chain
		}
		if ((flag & MM_F_NO_DUAL) && cmp > 0) // all-vs-all mode: map once
			return 1;
	}
	if (flag & (MM_F_FOR_ONLY | MM_F_REV_ONLY))
	{
		if ((r & 1) == (q->q_pos & 1))
		{ // forward strand
			if (flag & MM_F_REV_ONLY)
				return 1;
		}
		else
		{
			if (flag & MM_F_FOR_ONLY)
				return 1;
		}
	}
	return 0;
}

/**
 * collect_seed_hits_heap: Collect seed hits using heap-based sorting
 * @km: memory pool for allocation
 * @opt: mapping options
 * @max_occ: maximum seed occurrence threshold
 * @mi: minimap2 index
 * @qname: query name
 * @mv: minimizers vector
 * @qlen: query length
 * @n_a: output number of anchors collected
 * @rep_len: output repetitive length
 * @n_mini_pos: output number of minimizer positions
 * @mini_pos: output minimizer positions
 * @return: mm128_t array of seed anchors
 *
 * Collects seed hits using a min-heap for memory-constrained processing.
 * Processes seeds in priority order instead of loading all at once.
 * Handles both forward and reverse strand seeds appropriately.
 */
mm128_t *collect_seed_hits_heap(void *km, const mm_mapopt_t *opt, int max_occ, const mm_idx_t *mi, const char *qname, const mm128_v *mv, int qlen, int64_t *n_a, int *rep_len,
									   int *n_mini_pos, uint64_t **mini_pos)
{
	int i, n_m, heap_size = 0;
	int64_t j, n_for = 0, n_rev = 0;
	mm_seed_t *m;
	mm128_t *a, *heap;

	m = mm_collect_matches(km, &n_m, qlen, max_occ, opt->max_max_occ, opt->occ_dist, mi, mv, n_a, rep_len, n_mini_pos, mini_pos);

	heap = (mm128_t *)kmalloc(km, n_m * sizeof(mm128_t));
	a = (mm128_t *)kmalloc(km, *n_a * sizeof(mm128_t));

	for (i = 0, heap_size = 0; i < n_m; ++i)
	{
		if (m[i].n > 0)
		{
			heap[heap_size].x = m[i].cr[0];
			heap[heap_size].y = (uint64_t)i << 32;
			++heap_size;
		}
	}
	ks_heapmake_heap(heap_size, heap);
	while (heap_size > 0)
	{
		mm_seed_t *q = &m[heap->y >> 32];
		mm128_t *p;
		uint64_t r = heap->x;
		int32_t is_self, rpos = (uint32_t)r >> 1;
		if (!skip_seed(opt->flag, r, q, qname, qlen, mi, &is_self))
		{
			if ((r & 1) == (q->q_pos & 1))
			{ // forward strand
				p = &a[n_for++];
				p->x = (r & 0xffffffff00000000ULL) | rpos;
				p->y = (uint64_t)q->q_span << 32 | q->q_pos >> 1;
			}
			else
			{ // reverse strand
				p = &a[(*n_a) - (++n_rev)];
				p->x = 1ULL << 63 | (r & 0xffffffff00000000ULL) | rpos;
				p->y = (uint64_t)q->q_span << 32 | (qlen - ((q->q_pos >> 1) + 1 - q->q_span) - 1);
			}
			p->y |= (uint64_t)q->seg_id << MM_SEED_SEG_SHIFT;
			if (q->is_tandem)
				p->y |= MM_SEED_TANDEM;
			if (is_self)
				p->y |= MM_SEED_SELF;
		}
		// update the heap
		if ((uint32_t)heap->y < q->n - 1)
		{
			++heap[0].y;
			heap[0].x = m[heap[0].y >> 32].cr[(uint32_t)heap[0].y];
		}
		else
		{
			heap[0] = heap[heap_size - 1];
			--heap_size;
		}
		ks_heapdown_heap(0, heap_size, heap);
	}
	kfree(km, m);
	kfree(km, heap);

	// reverse anchors on the reverse strand, as they are in the descending order
	for (j = 0; j < n_rev >> 1; ++j)
	{
		mm128_t t = a[(*n_a) - 1 - j];
		a[(*n_a) - 1 - j] = a[(*n_a) - (n_rev - j)];
		a[(*n_a) - (n_rev - j)] = t;
	}
	if (*n_a > n_for + n_rev)
	{
		memmove(a + n_for, a + (*n_a) - n_rev, n_rev * sizeof(mm128_t));
		*n_a = n_for + n_rev;
	}
	return a;
}

/**
 * collect_seed_hits: Collect all seed hits and sort them using radix sort
 * @km: memory pool for allocation
 * @opt: mapping options
 * @max_occ: maximum seed occurrence threshold
 * @mi: minimap2 index
 * @qname: query name
 * @mv: minimizers vector
 * @qlen: query length
 * @n_a: output number of anchors collected
 * @rep_len: output repetitive length
 * @n_mini_pos: output number of minimizer positions
 * @mini_pos: output minimizer positions
 * @return: mm128_t array of sorted seed anchors
 *
 * Standard seed collection that loads all matches at once and sorts them
 * with radix_sort_128x. Preferred when memory is not a constraint.
 */
mm128_t *collect_seed_hits(void *km, const mm_mapopt_t *opt, int max_occ, const mm_idx_t *mi, const char *qname, const mm128_v *mv, int qlen, int64_t *n_a, int *rep_len,
								  int *n_mini_pos, uint64_t **mini_pos)
{
	int i, n_m;
	mm_seed_t *m;
	mm128_t *a;
	m = mm_collect_matches(km, &n_m, qlen, max_occ, opt->max_max_occ, opt->occ_dist, mi, mv, n_a, rep_len, n_mini_pos, mini_pos);
	a = (mm128_t *)kmalloc(km, *n_a * sizeof(mm128_t));
	for (i = 0, *n_a = 0; i < n_m; ++i)
	{
		mm_seed_t *q = &m[i];
		const uint64_t *r = q->cr;
		uint32_t k;
		for (k = 0; k < q->n; ++k)
		{
			int32_t is_self, rpos = (uint32_t)r[k] >> 1;
			mm128_t *p;
			if (skip_seed(opt->flag, r[k], q, qname, qlen, mi, &is_self))
				continue;
			p = &a[(*n_a)++];
			if ((r[k] & 1) == (q->q_pos & 1))
			{ // forward strand
				p->x = (r[k] & 0xffffffff00000000ULL) | rpos;
				p->y = (uint64_t)q->q_span << 32 | q->q_pos >> 1;
			}
			else if (!(opt->flag & MM_F_QSTRAND))
			{ // reverse strand and not in the query-strand mode
				p->x = 1ULL << 63 | (r[k] & 0xffffffff00000000ULL) | rpos;
				p->y = (uint64_t)q->q_span << 32 | (qlen - ((q->q_pos >> 1) + 1 - q->q_span) - 1);
			}
			else
			{ // reverse strand; query-strand
				int32_t len = mi->seq[r[k] >> 32].len;
				p->x = 1ULL << 63 | (r[k] & 0xffffffff00000000ULL) | (len - (rpos + 1 - q->q_span) - 1); // coordinate only accurate for non-HPC seeds
				p->y = (uint64_t)q->q_span << 32 | q->q_pos >> 1;
			}
			p->y |= (uint64_t)q->seg_id << MM_SEED_SEG_SHIFT;
			if (q->is_tandem)
				p->y |= MM_SEED_TANDEM;
			if (is_self)
				p->y |= MM_SEED_SELF;
		}
	}
	kfree(km, m);
	radix_sort_128x(a, a + (*n_a));
	return a;
}

/**
 * chain_post: Post-process chains - set parent relationships and select suboptimal chains
 * @opt: mapping options
 * @max_chain_gap_ref: maximum gap on reference sequence
 * @mi: minimap2 index
 * @km: memory pool for allocation
 * @qlen: query length
 * @n_segs: number of query segments
 * @qlens: array of segment lengths
 * @n_regs: number of chains/regions
 * @regs: array of mapping regions
 * @a: array of anchors
 *
 * Performs post-chaining filtering: identifies primary/secondary chains using
 * mm_set_parent() and optionally selects subset of chains with mm_select_sub().
 * This reduces output complexity and identifies conflicting mappings.
 */
static void chain_post(const mm_mapopt_t *opt, int max_chain_gap_ref, const mm_idx_t *mi, void *km, int qlen, int n_segs, const int *qlens, int *n_regs, mm_reg1_t *regs, mm128_t *a)
{
	if (!(opt->flag & MM_F_ALL_CHAINS))
	{ // don't choose primary mapping(s)
		mm_set_parent(km, opt->mask_level, opt->mask_len, *n_regs, regs, opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop);
		if (n_segs <= 1)
			mm_select_sub(km, opt->pri_ratio, mi->k * 2, opt->best_n, 1, opt->max_gap * 0.8, n_regs, regs);
		else
			mm_select_sub_multi(km, opt->pri_ratio, 0.2f, 0.7f, max_chain_gap_ref, mi->k * 2, opt->best_n, n_segs, qlens, n_regs, regs);
	}
}

/**
 * align_regs: Perform sequence alignment on regions to generate CIGAR strings
 * @opt: mapping options
 * @mi: minimap2 index
 * @km: memory pool for allocation
 * @qlen: query length
 * @seq: query sequence
 * @n_regs: pointer to number of regions
 * @regs: array of mapping regions
 * @a: array of anchors
 * @return: aligned regions with CIGAR strings (if MM_F_CIGAR flag set)
 *
 * Performs fine-grained dynamic programming alignment on chain regions if
 * CIGAR strings are requested. Also applies post-chain filtering and selects
 * primary mappings based on score and quality metrics.
 */
static mm_reg1_t *align_regs(const mm_mapopt_t *opt, const mm_idx_t *mi, void *km, int qlen, const char *seq, int *n_regs, mm_reg1_t *regs, mm128_t *a)
{
	if (!(opt->flag & MM_F_CIGAR))
		return regs;
	regs = mm_align_skeleton(km, opt, mi, qlen, seq, n_regs, regs, a); // this calls mm_filter_regs()
	if (!(opt->flag & MM_F_ALL_CHAINS))
	{ // don't choose primary mapping(s)
		mm_set_parent(km, opt->mask_level, opt->mask_len, *n_regs, regs, opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop);
		mm_select_sub(km, opt->pri_ratio, mi->k * 2, opt->best_n, 0, opt->max_gap * 0.8, n_regs, regs);
		mm_set_sam_pri(*n_regs, regs);
	}
	return regs;
}

/**
 * mm_map_seed: STAGE 1 - Find k-mer matches between query and index
 * @mi: minimap2 index
 * @opt: mapping options
 * @read_: query read structure (containing sequences)
 * @b: thread buffer for memory management
 * @km: memory pool for allocation
 * 
 * First stage of the mapping pipeline:
 * 1. Collect k-mer minimizers from query using mm_sketch()
 * 2. Filter minimizers by seed quality/occupancy
 * 3. Look up minimizers in the index to find candidate hits
 * 4. Collect and return matched anchors (seed hits)
 * 
 * Output stored in read_->a (anchors) and read_->n (count).
 * This stage is CPU-bound and done before chaining/alignment.
 */
void mm_map_seed(const mm_idx_t* mi, const mm_mapopt_t* opt,
    chain_read_t* read_, mm_tbuf_t* b, void* km)
{
	int n_segs = read_->n_seg;
	const int* qlens = read_->qlens;
	const char** seqs = read_->qseqs;
	const char* qname = read_->seq.name;
	int* rep_len = &read_->rep_len;
	int* qlen_sum = &read_->seq.qlen_sum;
	int* n_mini_pos = &read_->n_mini_pos;
	uint64_t** mini_pos = &read_->mini_pos;
	int64_t* n_a = &read_->n;
	mm128_t** a = &read_->a;

	int i;
	mm128_v mv = {0, 0, 0};
	double* timers = b->timers;
	double t1 = realtime();

#ifdef MM_DEBUG_SEED_VERBOSE
	// DEBUG: Print input values
	fprintf(stderr, "\n=== mm_map_seed INPUT ===\n");
	fprintf(stderr, "qname: %s\n", qname);
	fprintf(stderr, "n_segs: %d\n", n_segs);
	for (i = 0; i < n_segs && i < 3; ++i) {
		fprintf(stderr, "qlens[%d]: %d\n", i, qlens[i]);
		if (seqs[i]) {
			fprintf(stderr, "seq[%d] (first 50bp): %.50s...\n", i, seqs[i]);
		}
	}
	fprintf(stderr, "Initial n_a: %lld\n", (long long)*n_a);
	fprintf(stderr, "Initial rep_len: %d\n", *rep_len);
#endif

	for (i = 0, *qlen_sum = 0; i < n_segs; ++i) *qlen_sum += qlens[i];

	if (*qlen_sum == 0 || n_segs <= 0 || n_segs > MM_MAX_SEG) return;
	if (opt->max_qlen > 0 && *qlen_sum > opt->max_qlen) return;

	collect_minimizers(km, opt, mi, n_segs, qlens, seqs, &mv);
	if (opt->q_occ_frac > 0.0f) mm_seed_mz_flt(km, &mv, opt->mid_occ, opt->q_occ_frac);
	if (opt->flag & MM_F_HEAP_SORT)
		*a = collect_seed_hits_heap(km, opt, opt->mid_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);
	else
		*a = collect_seed_hits(km, opt, opt->mid_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);

	if (mm_dbg_flag & MM_DBG_PRINT_SEED) {
		fprintf(stderr, "RS\t%d\n", *rep_len);
		for (i = 0; i < *n_a; ++i)
			fprintf(stderr, "SD\t%s\t%d\t%c\t%d\t%d\t%d\n", mi->seq[(*a)[i].x << 1 >> 33].name, (int32_t)(*a)[i].x, "+-"[(*a)[i].x >> 63], (int32_t)(*a)[i].y, (int32_t)((*a)[i].y >> 32 & 0xff),
			    i == 0 ? 0 : ((int32_t)(*a)[i].y - (int32_t)(*a)[i - 1].y) - ((int32_t)(*a)[i].x - (int32_t)(*a)[i - 1].x));
	}

#ifdef MM_DEBUG_SEED_VERBOSE
	// DEBUG: Print output values
	fprintf(stderr, "\n=== mm_map_seed OUTPUT ===\n");
	fprintf(stderr, "qlen_sum: %d\n", *qlen_sum);
	fprintf(stderr, "n_a (number of anchors): %lld\n", (long long)*n_a);
	fprintf(stderr, "rep_len: %d\n", *rep_len);
	fprintf(stderr, "n_mini_pos: %d\n", *n_mini_pos);
	fprintf(stderr, "mv.n (minimizers): %lld\n", (long long)mv.n);
	if (*n_a > 0) {
		fprintf(stderr, "All %lld anchors:\n", (long long)*n_a);
		for (i = 0; i < *n_a; ++i) {
			fprintf(stderr, "  a[%d]: x=%llu, y=%u\n",
			    i, (unsigned long long)(*a)[i].x, (uint32_t)(*a)[i].y);
		}
	}
	fprintf(stderr, "=========================\n\n");
#endif

	kfree(km, mv.a);
	timers[MM_TIME_SEED] += realtime() - t1;
}

/**
 * mm_map_chain: STAGE 2 - Link seed hits into chains
 * @mi: minimap2 index
 * @opt: mapping options
 * @read_: query read structure (containing seed anchors from Stage 1)
 * @b: thread buffer for memory management
 * @km: memory pool for allocation
 * 
 * Second stage of the mapping pipeline:
 * 1. Calculates chaining gap parameters based on query/reference spans
 * 2. Calls chaining algorithm (mg_lchain_dp or mg_lchain_rmq)
 * 3. May perform re-chaining with higher thresholds if chains incomplete
 * 4. Handles long-range chaining if bw_long mode is enabled
 * 
 * Links individual seed anchors into chains that represent colinear matches.
 * Output stored in read_->u (chain info) and chains point back into read_->a.
 */
void mm_map_chain(const mm_idx_t* mi, const mm_mapopt_t* opt,
    chain_read_t* read_, mm_tbuf_t* b, void* km)
{
	int n_segs = read_->n_seg;
	const char* qname = read_->seq.name;
	int* rep_len = &read_->rep_len;
	int* frag_gap = &read_->frag_gap;
	int* qlen_sum = &read_->seq.qlen_sum;
	int* n_regs0 = &read_->n_u;
	int* n_mini_pos = &read_->n_mini_pos;
	uint64_t** mini_pos = &read_->mini_pos;
	int64_t* n_a = &read_->n;
	uint64_t** u = &read_->u;
	mm128_t** a = &read_->a;

#ifdef MM_DEBUG_CHAIN_VERBOSE
	// Debug: print input anchors before chaining
	fprintf(stderr, "DEBUG_CHAIN_INPUT: qname=%s n_seg=%d qlen_sum=%d n_anchors=%lld rep_len=%d n_mini_pos=%d\n",
	    qname ? qname : "(null)", n_segs, *qlen_sum, (long long)*n_a, *rep_len, *n_mini_pos);
	for (int64_t di = 0; di < *n_a; di++) {
		fprintf(stderr, "DEBUG_CHAIN_ANCHOR_IN: %lld x=0x%llx y=0x%llx\n",
		    (long long)di, (unsigned long long)(*a)[di].x, (unsigned long long)(*a)[di].y);
	}
#endif

	int i;
	int max_chain_gap_qry, max_chain_gap_ref, is_splice = !!(opt->flag & MM_F_SPLICE), is_sr = !!(opt->flag & MM_F_SR);
	mm128_v mv = {0, 0, 0};
	float chn_pen_gap, chn_pen_skip;
	double* timers = b->timers;

	// set max chaining gap on the query and the reference sequence
	if (is_sr)
		max_chain_gap_qry = *qlen_sum > opt->max_gap ? *qlen_sum : opt->max_gap;
	else
		max_chain_gap_qry = opt->max_gap;
	if (opt->max_gap_ref > 0) {
		max_chain_gap_ref = opt->max_gap_ref; // always honor mm_mapopt_t::max_gap_ref if set
	} else if (opt->max_frag_len > 0) {
		max_chain_gap_ref = opt->max_frag_len - *qlen_sum;
		if (max_chain_gap_ref < opt->max_gap) max_chain_gap_ref = opt->max_gap;
	} else
		max_chain_gap_ref = opt->max_gap;

	chn_pen_gap = opt->chain_gap_scale * 0.01 * mi->k;
	chn_pen_skip = opt->chain_skip_scale * 0.01 * mi->k;
	if (opt->flag & MM_F_RMQ) {
		*a = mg_lchain_rmq(opt->max_gap, opt->rmq_inner_dist, opt->bw, opt->max_chain_skip, opt->rmq_size_cap, opt->min_cnt, opt->min_chain_score,
		    chn_pen_gap, chn_pen_skip, *n_a, *a, n_regs0, u, km);
	} else {
		*a = mg_lchain_dp(max_chain_gap_ref, max_chain_gap_qry, opt->bw, opt->max_chain_skip, opt->max_chain_iter, opt->min_cnt, opt->min_chain_score,
		    chn_pen_gap, chn_pen_skip, is_splice, n_segs, *n_a, *a, n_regs0, u, km);
	}

	if (opt->bw_long > opt->bw && (opt->flag & (MM_F_SPLICE | MM_F_SR | MM_F_NO_LJOIN)) == 0 && n_segs == 1 && *n_regs0 > 1) { // re-chain/long-join for long sequences
		int32_t st = (int32_t)(*a)[0].y, en = (int32_t)(*a)[(int32_t)(*u)[0] - 1].y;
		if (*qlen_sum - (en - st) > opt->rmq_rescue_size || en - st > *qlen_sum * opt->rmq_rescue_ratio) {
			int32_t i;
			for (i = 0, *n_a = 0; i < *n_regs0; ++i) *n_a += (int32_t)(*u)[i];
			kfree(km, *u);
			radix_sort_128x(*a, (*a) + *n_a);
			*a = mg_lchain_rmq(opt->max_gap, opt->rmq_inner_dist, opt->bw_long, opt->max_chain_skip, opt->rmq_size_cap, opt->min_cnt, opt->min_chain_score,
			    chn_pen_gap, chn_pen_skip, *n_a, *a, n_regs0, u, km);
		}
	} else if (opt->max_occ > opt->mid_occ && *rep_len > 0 && !(opt->flag & MM_F_RMQ)) { // re-chain, mostly for short reads
		int rechain = 0;
		if (*n_regs0 > 0) { // test if the best chain has all the segments
			int n_chained_segs = 1, max = 0, max_i = -1, max_off = -1, off = 0;
			for (i = 0; i < *n_regs0; ++i) { // find the best chain
				if (max < (int)((*u)[i] >> 32)) max = (*u)[i] >> 32, max_i = i, max_off = off;
				off += (uint32_t)(*u)[i];
			}
			for (i = 1; i < (int32_t)(*u)[max_i]; ++i) // count the number of segments in the best chain
				if (((*a)[max_off + i].y & MM_SEED_SEG_MASK) != ((*a)[max_off + i - 1].y & MM_SEED_SEG_MASK))
					++n_chained_segs;
			if (n_chained_segs < n_segs)
				rechain = 1;
		} else
			rechain = 1;
		if (rechain) { // redo chaining with a higher max_occ threshold
			kfree(km, *a);
			kfree(km, *u);
			kfree(km, *mini_pos);
			if (opt->flag & MM_F_HEAP_SORT)
				*a = collect_seed_hits_heap(km, opt, opt->max_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);
			else
				*a = collect_seed_hits(km, opt, opt->max_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);
			*a = mg_lchain_dp(max_chain_gap_ref, max_chain_gap_qry, opt->bw, opt->max_chain_skip, opt->max_chain_iter, opt->min_cnt, opt->min_chain_score,
			    chn_pen_gap, chn_pen_skip, is_splice, n_segs, *n_a, *a, n_regs0, u, km);
			kfree(km, mv.a);
		}
	}
	*frag_gap = max_chain_gap_ref;

#ifdef MM_DEBUG_CHAIN_VERBOSE
	// Debug: print chains after chaining
	fprintf(stderr, "\n=== mm_map_chain Results ===\n");
	fprintf(stderr, "Query: %s (length: %d)\n", qname ? qname : "(null)", *qlen_sum);
	fprintf(stderr, "Number of chains: %d\n", *n_regs0);
	fprintf(stderr, "Fragment gap: %d\n", *frag_gap);

	int64_t anchor_offset = 0;
	for (i = 0; i < *n_regs0; i++) {
		int32_t chain_len = (int32_t)((*u)[i]);
		int32_t chain_score = (int32_t)((*u)[i] >> 32);
		fprintf(stderr, "\nChain %d: score=%d, anchors=%d\n", i, chain_score, chain_len);

		if (chain_len > 0) {
			uint32_t first_qpos = (uint32_t)((*a)[anchor_offset].y & 0xFFFFFFFF);
			uint32_t first_tpos = (uint32_t)((*a)[anchor_offset].x);
			uint32_t last_qpos = (uint32_t)((*a)[anchor_offset + chain_len - 1].y & 0xFFFFFFFF);
			uint32_t last_tpos = (uint32_t)((*a)[anchor_offset + chain_len - 1].x);
			fprintf(stderr, "  First anchor: qpos=%u, tpos=%u\n", first_qpos, first_tpos);
			fprintf(stderr, "  Last anchor:  qpos=%u, tpos=%u\n", last_qpos, last_tpos);
			fprintf(stderr, "  Span: query=%u, target=%u\n", last_qpos - first_qpos, last_tpos - first_tpos);
		}
		anchor_offset += chain_len;
	}
	fprintf(stderr, "============================\n\n");
#endif
}

/**
 * mm_map_align: STAGE 3 - Align chains and generate final mappings
 * @mi: minimap2 index
 * @opt: mapping options
 * @read_: query read structure (containing chains from Stage 2)
 * @regs: output array of mapping regions (one per segment)
 * @n_regs: output number of mappings per segment
 * @b: thread buffer for memory management
 * @km: memory pool for allocation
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
    chain_read_t* read_, mm_reg1_t** regs, int* n_regs, mm_tbuf_t* b, void* km)
{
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
	fprintf(stderr, "DEBUG_ALIGN_INPUT: qname=%s n_seg=%d qlen_sum=%d n_chains=%d rep_len=%d frag_gap=%d n_mini_pos=%d\n",
	    qname, n_segs, qlen_sum, *n_regs0, rep_len, frag_gap, n_mini_pos);
	// Print chain info (u array)
	int64_t anchor_offset = 0;
	for (int ci = 0; ci < *n_regs0; ci++) {
		int32_t chain_len = (int32_t)(u[ci] & 0xFFFFFFFF);
		int32_t chain_score = (int32_t)(u[ci] >> 32);
		fprintf(stderr, "DEBUG_ALIGN_CHAIN_IN: %d score=%d len=%d\n", ci, chain_score, chain_len);
		// Print first and last anchor of each chain
		if (chain_len > 0) {
			uint32_t first_qpos = (uint32_t)(a[anchor_offset].y & 0xFFFFFFFF);
			uint32_t first_tpos = (uint32_t)(a[anchor_offset].x);
			uint32_t last_qpos = (uint32_t)(a[anchor_offset + chain_len - 1].y & 0xFFFFFFFF);
			uint32_t last_tpos = (uint32_t)(a[anchor_offset + chain_len - 1].x);
			fprintf(stderr, "  First anchor: qpos=%u, tpos=%u; Last anchor: qpos=%u, tpos=%u\n",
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
	double* timers = b->timers;
	double t1 = realtime();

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
				fprintf(stderr, "CN\t%d\t%s\t%d\t%c\t%d\t%d\t%d\n", j, mi->seq[a[i].x << 1 >> 33].name, (int32_t)a[i].x, "+-"[a[i].x >> 63], (int32_t)a[i].y, (int32_t)(a[i].y >> 32 & 0xff),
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
	timers[MM_TIME_ALIGN] += realtime() - t1;

#ifdef MM_DEBUG_ALIGN_VERBOSE
	fprintf(stderr, "\n=== mm_map_align Results ===\n");
	fprintf(stderr, "Query: %s (length: %d, n_segs: %d)\n", qname, qlen_sum, n_segs);
	for (i = 0; i < n_segs; ++i) {
		fprintf(stderr, "Segment %d: n_regs=%d\n", i, n_regs[i]);
		for (j = 0; j < n_regs[i]; ++j) {
			mm_reg1_t* r = &regs[i][j];
			fprintf(stderr, "  Reg %d: rid=%d, score=%d, qs=%d, qe=%d, rs=%d, re=%d, mapq=%d, rev=%d\n",
			    j, r->rid, r->score, r->qs, r->qe, r->rs, r->re, r->mapq, r->rev);
			if (r->p) {
				fprintf(stderr, "    CIGAR: dp_score=%d, n_cigar=%d\n", r->p->dp_score, r->p->n_cigar);
			}
		}
	}
	fprintf(stderr, "============================\n\n");
#endif

	kfree(km, a);
	kfree(km, u);
	kfree(km, *mini_pos);
}


/**
 * mm_map_frag: Orchestrate all three mapping stages - seed, chain, align
 * @mi: minimap2 index
 * @n_segs: number of query segments
 * @qlens: array of segment lengths
 * @seqs: array of segment sequences
 * @n_regs: output number of mappings per segment
 * @regs: output mapping regions
 * @b: thread buffer for memory management
 * @opt: mapping options
 * @qname: query name
 * 
 * High-level wrapper that coordinates the entire three-stage mapping pipeline:
 * 1. Stage 1 (Seed): Finds candidate matches
 * 2. Stage 2 (Chain): Groups matches into colinear chains
 * 3. Stage 3 (Align): Aligns chains and produces final mappings
 * 
 * This is the main entry point for mapping a sequence with optional paired-end support.
 * Handles memory management and error checking across all stages.
 */
void mm_map_frag(const mm_idx_t* mi, int n_segs, const int* qlens, const char** seqs, int* n_regs, mm_reg1_t** regs, mm_tbuf_t* b, const mm_mapopt_t* opt, const char* qname)
{
	int i, j, rep_len, qlen_sum, n_regs0, n_mini_pos;
	int max_chain_gap_qry, max_chain_gap_ref, is_splice = !!(opt->flag & MM_F_SPLICE), is_sr = !!(opt->flag & MM_F_SR);
	uint32_t hash;
	int64_t n_a;
	uint64_t *u, *mini_pos;
	mm128_t* a;
	mm128_v mv = {0, 0, 0};
	mm_reg1_t* regs0;
	km_stat_t kmst;
	float chn_pen_gap, chn_pen_skip;
	double* timers = b->timers;
	double t1 = realtime();

	for (i = 0, qlen_sum = 0; i < n_segs; ++i)
		qlen_sum += qlens[i], n_regs[i] = 0, regs[i] = 0;

	if (qlen_sum == 0 || n_segs <= 0 || n_segs > MM_MAX_SEG) return;
	if (opt->max_qlen > 0 && qlen_sum > opt->max_qlen) return;

	hash = qname && !(opt->flag & MM_F_NO_HASH_NAME) ? __ac_X31_hash_string(qname) : 0;
	hash ^= __ac_Wang_hash(qlen_sum) + __ac_Wang_hash(opt->seed);
	hash = __ac_Wang_hash(hash);

	collect_minimizers(b->km, opt, mi, n_segs, qlens, seqs, &mv);
	if (opt->q_occ_frac > 0.0f) mm_seed_mz_flt(b->km, &mv, opt->mid_occ, opt->q_occ_frac);
	if (opt->flag & MM_F_HEAP_SORT)
		a = collect_seed_hits_heap(b->km, opt, opt->mid_occ, mi, qname, &mv, qlen_sum, &n_a, &rep_len, &n_mini_pos, &mini_pos);
	else
		a = collect_seed_hits(b->km, opt, opt->mid_occ, mi, qname, &mv, qlen_sum, &n_a, &rep_len, &n_mini_pos, &mini_pos);

	if (mm_dbg_flag & MM_DBG_PRINT_SEED) {
		fprintf(stderr, "RS\t%d\n", rep_len);
		for (i = 0; i < n_a; ++i)
			fprintf(stderr, "SD\t%s\t%d\t%c\t%d\t%d\t%d\n", mi->seq[a[i].x << 1 >> 33].name, (int32_t)a[i].x, "+-"[a[i].x >> 63], (int32_t)a[i].y, (int32_t)(a[i].y >> 32 & 0xff),
			    i == 0 ? 0 : ((int32_t)a[i].y - (int32_t)a[i - 1].y) - ((int32_t)a[i].x - (int32_t)a[i - 1].x));
	}
	timers[MM_TIME_SEED] += realtime() - t1;

	t1 = realtime();
	// set max chaining gap on the query and the reference sequence
	if (is_sr)
		max_chain_gap_qry = qlen_sum > opt->max_gap ? qlen_sum : opt->max_gap;
	else
		max_chain_gap_qry = opt->max_gap;
	if (opt->max_gap_ref > 0) {
		max_chain_gap_ref = opt->max_gap_ref; // always honor mm_mapopt_t::max_gap_ref if set
	} else if (opt->max_frag_len > 0) {
		max_chain_gap_ref = opt->max_frag_len - qlen_sum;
		if (max_chain_gap_ref < opt->max_gap) max_chain_gap_ref = opt->max_gap;
	} else
		max_chain_gap_ref = opt->max_gap;

	chn_pen_gap = opt->chain_gap_scale * 0.01 * mi->k;
	chn_pen_skip = opt->chain_skip_scale * 0.01 * mi->k;
	if (opt->flag & MM_F_RMQ) {
		a = mg_lchain_rmq(opt->max_gap, opt->rmq_inner_dist, opt->bw, opt->max_chain_skip, opt->rmq_size_cap, opt->min_cnt, opt->min_chain_score,
		    chn_pen_gap, chn_pen_skip, n_a, a, &n_regs0, &u, b->km);
	} else {
		a = mg_lchain_dp(max_chain_gap_ref, max_chain_gap_qry, opt->bw, opt->max_chain_skip, opt->max_chain_iter, opt->min_cnt, opt->min_chain_score,
		    chn_pen_gap, chn_pen_skip, is_splice, n_segs, n_a, a, &n_regs0, &u, b->km);
	}

	if (opt->bw_long > opt->bw && (opt->flag & (MM_F_SPLICE | MM_F_SR | MM_F_NO_LJOIN)) == 0 && n_segs == 1 && n_regs0 > 1) { // re-chain/long-join for long sequences
		int32_t st = (int32_t)a[0].y, en = (int32_t)a[(int32_t)u[0] - 1].y;
		if (qlen_sum - (en - st) > opt->rmq_rescue_size || en - st > qlen_sum * opt->rmq_rescue_ratio) {
			int32_t i;
			for (i = 0, n_a = 0; i < n_regs0; ++i) n_a += (int32_t)u[i];
			kfree(b->km, u);
			radix_sort_128x(a, a + n_a);
			a = mg_lchain_rmq(opt->max_gap, opt->rmq_inner_dist, opt->bw_long, opt->max_chain_skip, opt->rmq_size_cap, opt->min_cnt, opt->min_chain_score,
			    chn_pen_gap, chn_pen_skip, n_a, a, &n_regs0, &u, b->km);
		}
	} else if (opt->max_occ > opt->mid_occ && rep_len > 0 && !(opt->flag & MM_F_RMQ)) { // re-chain, mostly for short reads
		int rechain = 0;
		if (n_regs0 > 0) { // test if the best chain has all the segments
			int n_chained_segs = 1, max = 0, max_i = -1, max_off = -1, off = 0;
			for (i = 0; i < n_regs0; ++i) { // find the best chain
				if (max < (int)(u[i] >> 32)) max = u[i] >> 32, max_i = i, max_off = off;
				off += (uint32_t)u[i];
			}
			for (i = 1; i < (int32_t)u[max_i]; ++i) // count the number of segments in the best chain
				if ((a[max_off + i].y & MM_SEED_SEG_MASK) != (a[max_off + i - 1].y & MM_SEED_SEG_MASK))
					++n_chained_segs;
			if (n_chained_segs < n_segs)
				rechain = 1;
		} else
			rechain = 1;
		if (rechain) { // redo chaining with a higher max_occ threshold
			kfree(b->km, a);
			kfree(b->km, u);
			kfree(b->km, mini_pos);
			if (opt->flag & MM_F_HEAP_SORT)
				a = collect_seed_hits_heap(b->km, opt, opt->max_occ, mi, qname, &mv, qlen_sum, &n_a, &rep_len, &n_mini_pos, &mini_pos);
			else
				a = collect_seed_hits(b->km, opt, opt->max_occ, mi, qname, &mv, qlen_sum, &n_a, &rep_len, &n_mini_pos, &mini_pos);
			a = mg_lchain_dp(max_chain_gap_ref, max_chain_gap_qry, opt->bw, opt->max_chain_skip, opt->max_chain_iter, opt->min_cnt, opt->min_chain_score,
			    chn_pen_gap, chn_pen_skip, is_splice, n_segs, n_a, a, &n_regs0, &u, b->km);
		}
	}
	b->frag_gap = max_chain_gap_ref;
	b->rep_len = rep_len;
	timers[MM_TIME_CHAIN] += realtime() - t1;

	t1 = realtime();
	regs0 = mm_gen_regs(b->km, hash, qlen_sum, n_regs0, u, a, !!(opt->flag & MM_F_QSTRAND));
	if (mi->n_alt) {
		mm_mark_alt(mi, n_regs0, regs0);
		mm_hit_sort(b->km, &n_regs0, regs0, opt->alt_drop); // this step can be merged into mm_gen_regs(); will do if this shows up in profile
	}

	if (mm_dbg_flag & (MM_DBG_PRINT_SEED | MM_DBG_PRINT_CHAIN))
		for (j = 0; j < n_regs0; ++j)
			for (i = regs0[j].as; i < regs0[j].as + regs0[j].cnt; ++i)
				fprintf(stderr, "CN\t%d\t%s\t%d\t%c\t%d\t%d\t%d\n", j, mi->seq[a[i].x << 1 >> 33].name, (int32_t)a[i].x, "+-"[a[i].x >> 63], (int32_t)a[i].y, (int32_t)(a[i].y >> 32 & 0xff),
				    i == regs0[j].as ? 0 : ((int32_t)a[i].y - (int32_t)a[i - 1].y) - ((int32_t)a[i].x - (int32_t)a[i - 1].x));

	chain_post(opt, max_chain_gap_ref, mi, b->km, qlen_sum, n_segs, qlens, &n_regs0, regs0, a);
	if (!is_sr && !(opt->flag & MM_F_QSTRAND)) {
		mm_est_err(mi, qlen_sum, n_regs0, regs0, a, n_mini_pos, mini_pos);
		n_regs0 = mm_filter_strand_retained(n_regs0, regs0);
	}

	if (n_segs == 1) { // uni-segment
		regs0 = align_regs(opt, mi, b->km, qlens[0], seqs[0], &n_regs0, regs0, a);
		regs0 = (mm_reg1_t*)realloc(regs0, sizeof(*regs0) * n_regs0);
		mm_set_mapq(b->km, n_regs0, regs0, opt->min_chain_score, opt->a, rep_len, is_sr);
		n_regs[0] = n_regs0, regs[0] = regs0;
	} else { // multi-segment
		mm_seg_t* seg;
		seg = mm_seg_gen(b->km, hash, n_segs, qlens, n_regs0, regs0, n_regs, regs, a); // split fragment chain to separate segment chains
		free(regs0);
		for (i = 0; i < n_segs; ++i) {
			mm_set_parent(b->km, opt->mask_level, opt->mask_len, n_regs[i], regs[i], opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop); // update mm_reg1_t::parent
			regs[i] = align_regs(opt, mi, b->km, qlens[i], seqs[i], &n_regs[i], regs[i], seg[i].a);
			mm_set_mapq(b->km, n_regs[i], regs[i], opt->min_chain_score, opt->a, rep_len, is_sr);
		}
		mm_seg_free(b->km, n_segs, seg);
		if (n_segs == 2 && opt->pe_ori >= 0 && (opt->flag & MM_F_CIGAR))
			mm_pair(b->km, max_chain_gap_ref, opt->pe_bonus, opt->a * 2 + opt->b, opt->a, qlens, n_regs, regs); // pairing
	}
	timers[MM_TIME_ALIGN] += realtime() - t1;

	kfree(b->km, mv.a);
	kfree(b->km, a);
	kfree(b->km, u);
	kfree(b->km, mini_pos);

	if (b->km) {
		km_stat(b->km, &kmst);
		if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
			fprintf(stderr, "QM\t%s\t%d\tcap=%ld,nCore=%ld,largest=%ld\n", qname, qlen_sum, kmst.capacity, kmst.n_cores, kmst.largest);
		assert(kmst.n_blocks == kmst.n_cores); // otherwise, there is a memory leak
		if (kmst.largest > 1U << 28 || (opt->cap_kalloc > 0 && kmst.capacity > opt->cap_kalloc)) {
			if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
				fprintf(stderr, "[W::%s] reset thread-local memory after read %s\n", __func__, qname);
			km_destroy(b->km);
			b->km = km_init();
		}
	}
}

/**
 * mm_map: Convenience wrapper for single-sequence mapping
 * @mi: minimap2 index
 * @qlen: query length
 * @seq: query sequence
 * @n_regs: output number of mappings
 * @b: thread buffer
 * @opt: mapping options
 * @qname: query name
 * @return: array of mapping regions
 *
 * Simplified entry point for mapping a single sequence.
 * Simply calls mm_map_frag() with n_segs=1.
 */
mm_reg1_t *mm_map(const mm_idx_t *mi, int qlen, const char *seq, int *n_regs, mm_tbuf_t *b, const mm_mapopt_t *opt, const char *qname)
{
	mm_reg1_t *regs;
	mm_map_frag(mi, 1, &qlen, &seq, n_regs, &regs, b, opt, qname);
	return regs;
}

// consolidate timers from worker threads
/**
 * mm_consolidate_timers: Consolidate timing statistics from all worker threads
 * @s: step data with worker thread buffers
 * @p: pipeline data
 *
 * Collects and aggregates timing information from each thread's buffer.
 * Calculates min/max/avg times for seed, chain, and align stages.
 * Useful for performance profiling and load balancing analysis.
 * Currently disabled - returns early without processing.
 */
static void mm_consolidate_timers(step_t *s, pipeline_t *p)
{
	// TODO: disabled for sysbio submission
	return;
	mm_time_seed_min = 0;
	mm_time_chain_min = 0;
	mm_time_align_min = 0;
	mm_time_seed_max = 0;
	mm_time_chain_max = 0;
	mm_time_align_max = 0;
	mm_time_seed_avg = 0;
	mm_time_chain_avg = 0;
	mm_time_align_avg = 0;
	for (int i = 0; i < p->n_threads; ++i)
	{
		mm_time_seed_min = MIN(mm_time_seed_min, s->buf[i]->timers[MM_TIME_SEED]);
		mm_time_chain_min = MIN(mm_time_chain_min, s->buf[i]->timers[MM_TIME_CHAIN]);
		mm_time_align_min = MIN(mm_time_align_min, s->buf[i]->timers[MM_TIME_ALIGN]);
		mm_time_seed_max = MAX(mm_time_seed_max, s->buf[i]->timers[MM_TIME_SEED]);
		mm_time_chain_max = MAX(mm_time_chain_max, s->buf[i]->timers[MM_TIME_CHAIN]);
		mm_time_align_max = MAX(mm_time_align_max, s->buf[i]->timers[MM_TIME_ALIGN]);
		mm_time_seed_avg += s->buf[i]->timers[MM_TIME_SEED];
		mm_time_chain_avg += s->buf[i]->timers[MM_TIME_CHAIN];
		mm_time_align_avg += s->buf[i]->timers[MM_TIME_ALIGN];
		mm_time_seed_sum += s->buf[i]->timers[MM_TIME_SEED];
		mm_time_chain_sum += s->buf[i]->timers[MM_TIME_CHAIN];
		mm_time_align_sum += s->buf[i]->timers[MM_TIME_ALIGN];
	}
	mm_time_seed_avg /= p->n_threads;
	mm_time_chain_avg /= p->n_threads;
	mm_time_align_avg /= p->n_threads;

	fprintf(stderr, "----------------------------------------------------\n");
	fprintf(stderr, "              Min (sec)  Max (sec)  Avg (sec)  \n");
	fprintf(stderr, "----------------------------------------------------\n");
	fprintf(stderr, "Seed    = %11.3f %11.3f %11.3f\n",
			mm_time_seed_min, mm_time_seed_max, mm_time_seed_avg);
	fprintf(stderr, "Chain   = %11.3f %11.3f %11.3f\n",
			mm_time_chain_min, mm_time_chain_max, mm_time_chain_avg);
	fprintf(stderr, "Align   = %11.3f %11.3f %11.3f\n",
			mm_time_align_min, mm_time_align_max, mm_time_align_avg);
	fprintf(stderr, "----------------------------------------------------\n");
	fprintf(stderr, "Avg (seed + chain + align) per thread = %.3f secs\n", (mm_time_seed_avg + mm_time_chain_avg + mm_time_align_avg));
	fprintf(stderr, "Total (seed + chain + align) (all batches) for %d thread(s) = %.3f secs\n", p->n_threads, (mm_time_seed_sum + mm_time_chain_sum + mm_time_align_sum));
}

/**
 * mm_trbuf_is_full: Check if accumulation batch is full and manage pipelining
 * @tr: thread read buffer with 3-batch pipeline
 * @s: step data with batch configuration
 * 
 * Monitors accumulation batch size and moves reads to pending batch when
 * accumulation exceeds the anchor limit. This implements the pipelined batching
 * strategy that allows chaining (CPU or GPU) to process pending batch while new
 * seeds are collected into the accumulation batch.
 */
static void mm_trbuf_is_full(mm_trbuf_t* tr, step_t* s)
{
	while (tr->acc_batch.total_n > s->batch_max_anchors) { // if the batch is full
		tr->is_full = 1;
		tr->is_pending = 1;
		// move last read from acc_batch to pending batch (another memory poll)
		chain_read_t* read_ptr_acc_batch = &tr->acc_batch.reads[tr->acc_batch.count - 1];
		chain_read_t* read_ptr_pending_batch = &tr->pending_batch.reads[tr->pending_batch.count];
		/* deep copy, with memory pool transaction*/
		*read_ptr_pending_batch = *read_ptr_acc_batch;
		if (s->p->opt->flag & MM_F_INDEPEND_SEG) {
			read_ptr_pending_batch->qlens = (int*)kmalloc(tr->pending_batch.km, sizeof(int));
			read_ptr_pending_batch->qseqs = (const char**)kmalloc(tr->pending_batch.km, sizeof(const char*));
			read_ptr_pending_batch->qlens[0] = read_ptr_acc_batch->qlens[0];
			read_ptr_pending_batch->qseqs[0] = read_ptr_acc_batch->qseqs[0];
		} else {
			read_ptr_pending_batch->qlens = (int*)kmalloc(tr->pending_batch.km, sizeof(int) * read_ptr_acc_batch->n_seg);
			read_ptr_pending_batch->qseqs = (const char**)kmalloc(tr->pending_batch.km, sizeof(const char*) * read_ptr_acc_batch->n_seg);
			memcpy(read_ptr_pending_batch->qlens, read_ptr_acc_batch->qlens, sizeof(int) * read_ptr_acc_batch->n_seg);
			memcpy(read_ptr_pending_batch->qseqs, read_ptr_acc_batch->qseqs, sizeof(const char*) * read_ptr_acc_batch->n_seg);
		}
		read_ptr_pending_batch->mini_pos = (uint64_t*)kmalloc(tr->pending_batch.km, read_ptr_acc_batch->n_mini_pos * sizeof(uint64_t));
		read_ptr_pending_batch->a = (mm128_t*)kmalloc(tr->pending_batch.km, read_ptr_acc_batch->n * sizeof(mm128_t));
		memcpy(read_ptr_pending_batch->mini_pos, read_ptr_acc_batch->mini_pos, read_ptr_acc_batch->n_mini_pos * sizeof(uint64_t));
		memcpy(read_ptr_pending_batch->a, read_ptr_acc_batch->a, read_ptr_acc_batch->n * sizeof(mm128_t));
		strcpy(read_ptr_pending_batch->seq.name, read_ptr_acc_batch->seq.name);
		tr->pending_batch.count++;
		tr->pending_batch.total_n += read_ptr_acc_batch->n;

		// remove read from acc_batch
		tr->acc_batch.count--;
		tr->acc_batch.total_n -= read_ptr_acc_batch->n;
		kfree(tr->acc_batch.km, read_ptr_acc_batch->mini_pos);
		kfree(tr->acc_batch.km, read_ptr_acc_batch->a);
		kfree(tr->acc_batch.km, read_ptr_acc_batch->qlens);
		kfree(tr->acc_batch.km, read_ptr_acc_batch->qseqs);
	}
}

/**
 * worker_for: Worker thread callback for kt_for() parallelization
 * @_data: step_t structure passed to worker
 * @i_in: read index being processed (-1 signals end)
 * @tid: thread ID (used for per-thread buffers)
 * 
 * Main worker function for multi-threaded mapping. Processes one read through
 * all three stages (seed->chain->align). When GPU support is enabled, uses
 * pipelined batching to accumulate reads for GPU-accelerated chaining.
 * Manages:
 * - Seed finding (always CPU)
 * - Chaining (GPU batched or CPU direct)
 * - Alignment (CPU)
 * - Coordinate conversion for paired-end reads
 * i_in=-1 signals final flush of pending work
 */
static void worker_for(void* _data, long i_in, int tid) // kt_for() callback
{
	step_t* s = (step_t*)_data;
	long i = i_in;
	int j, iread, off, pe_ori = s->p->opt->pe_ori;
	double t = 0.0;
	mm_tbuf_t* b = s->buf[tid];
	mm_trbuf_t* tr = s->trbuf[tid];

	// Check if this is a valid read
	if (i != -1) {
		off = s->seg_off[i];

		assert(s->n_seg[i] <= MM_MAX_SEG);
		if (mm_dbg_flag & MM_DBG_PRINT_QNAME) {
			fprintf(stderr, "QR\t%s\t%d\t%d\n", s->seq[off].name, tid, s->seq[off].l_seq);
			t = realtime();
		}

		int n_indep_reads = (s->p->opt->flag & MM_F_INDEPEND_SEG) ? s->n_seg[i] : 1;
		void* km;
		chain_read_t* read_ptr = 0;
		if (n_indep_reads + tr->acc_batch.count <= s->batch_max_reads) {
			read_ptr = tr->acc_batch.reads + tr->acc_batch.count;
			tr->acc_batch.count += n_indep_reads;
			km = tr->acc_batch.km;
		} else {
			read_ptr = tr->pending_batch.reads + tr->pending_batch.count;
			tr->pending_batch.count += n_indep_reads;
			tr->is_full = 1;
			tr->is_pending = 1;
			km = tr->pending_batch.km;
		}

		if (s->p->opt->flag & MM_F_INDEPEND_SEG) { // assign to different chain_read_t if segments are indepent
			for (j = 0; j < s->n_seg[i]; ++j) {
				read_ptr->qlens = (int*)kmalloc(km, sizeof(int));
				read_ptr->qseqs = (const char**)kmalloc(km, sizeof(const char*));
				if (s->n_seg[i] == 2 && ((j == 0 && (pe_ori >> 1 & 1)) || (j == 1 && (pe_ori & 1))))
					mm_revcomp_bseq(&s->seq[off + j]);
				read_ptr->qlens[0] = s->seq[off + j].l_seq;
				read_ptr->qseqs[0] = s->seq[off + j].seq;
				read_ptr->n_seg = 1;

				read_ptr->seq.i = i;
				read_ptr->seq.seg_id = j;
				strcpy(read_ptr->seq.name, s->seq[off + j].name);
				read_ptr->seq.n_alt = s->p->mi->n_alt;
				read_ptr->seq.is_alt = 0;

				read_ptr++;
			}

		} else {
			read_ptr->qlens = (int*)kmalloc(km, s->n_seg[i] * sizeof(int));
			read_ptr->qseqs = (const char**)kmalloc(km, s->n_seg[i] * sizeof(const char*));
			read_ptr->n_seg = s->n_seg[i];
			for (j = 0; j < s->n_seg[i]; ++j) {
				if (s->n_seg[i] == 2 && ((j == 0 && (pe_ori >> 1 & 1)) || (j == 1 && (pe_ori & 1))))
					mm_revcomp_bseq(&s->seq[off + j]);
				read_ptr->qlens[j] = s->seq[off + j].l_seq;
				read_ptr->qseqs[j] = s->seq[off + j].seq;
			}

			read_ptr->seq.i = i;
			read_ptr->seq.seg_id = 0;
			strcpy(read_ptr->seq.name, s->seq[off].name);
			read_ptr->seq.n_alt = s->p->mi->n_alt;
			read_ptr->seq.is_alt = 0;

			read_ptr++;
		}


		// Seed
		for (j = 0; j < n_indep_reads; j++) {
			read_ptr--;
			mm_map_seed(s->p->mi, s->p->opt, read_ptr, b, km);
			if (tr->is_pending)
				tr->pending_batch.total_n += read_ptr->n;
			else
				tr->acc_batch.total_n += read_ptr->n;
			assert(read_ptr->n_mini_pos >= 0);
		}


		// move reads from acc_batch to pending_batch if neccessary
		mm_trbuf_is_full(tr, s);
	} else {
		tr->is_full = 1; // set acc_batch to ready to launch if this is the last read
	}

	// Did we accumulate enough reads or get to the last batch of reads?
	while (tr->is_full || (i_in == -1 && tr->has_launched)) {
		// Chain
		double t1 = realtime();
		/* perform chaining on acc_batch and move to launched_batch. move current pending batch to acc_batch. Store results in pending batch. */
		if (tr->is_full) {
#ifdef ENABLE_GPU_CODE
			if (s->p->opt->flag & MM_F_GPU_CHAIN) {
				// chaining on GPU
				mm_batch_trbuf_t kernel_batch = tr->acc_batch;
				chain_stream_gpu(s->p->mi, s->p->opt, &kernel_batch.reads, &kernel_batch.count, tid, tr->launched_batch.km);
				// check if the returned batch exits, and/or is the launched_batch.
				if (kernel_batch.reads) { // if chain_stream_gpu return non NULL reads
					assert(tr->has_launched);
					// FIXME: temporary solution for reads fail to fit in microbatch
					// cpu kernel
					for (kernel_batch.count; kernel_batch.count < tr->launched_batch.count; kernel_batch.count++) {
						fprintf(stderr, "[WARNING] Run CPU kernel for read %d\n", kernel_batch.count);
						mm_map_chain(s->p->mi, s->p->opt, &kernel_batch.reads[kernel_batch.count], b, tr->launched_batch.km);
					}
					assert(kernel_batch.count == tr->launched_batch.count);
					kernel_batch = tr->launched_batch;
					tr->launched_batch = tr->acc_batch;
					tr->acc_batch = tr->pending_batch;
					tr->pending_batch = kernel_batch;
					tr->is_pending = 1;
				} else {
					assert(!tr->has_launched); // no launched batch
					kernel_batch = tr->launched_batch;
					tr->launched_batch = tr->acc_batch;
					tr->acc_batch = tr->pending_batch;
					tr->pending_batch = kernel_batch;
					tr->is_pending = 0;
				}
				tr->is_full = 0;
				tr->has_launched = 1;
			} else {
#endif
				// cpu kernel
				for (iread = 0; iread < tr->acc_batch.count; iread++) {
					mm_map_chain(s->p->mi, s->p->opt, &tr->acc_batch.reads[iread], b, tr->acc_batch.km);
				}
				mm_batch_trbuf_t kernel_batch = tr->acc_batch;
				tr->acc_batch = tr->pending_batch;
				tr->pending_batch = kernel_batch;
				tr->has_launched = 0;
				tr->is_full = 0;
				tr->is_pending = 1;
				// end of cpu kernel
#ifdef ENABLE_GPU_CODE
			}
		} else if (s->p->opt->flag & MM_F_GPU_CHAIN) { // clean up if all the pending kernels have been launched
			assert(i_in == -1 && tr->has_launched);
			mm_batch_trbuf_t kernel_batch;
			finish_stream_gpu(s->p->mi, s->p->opt, &kernel_batch.reads, &kernel_batch.count, tid, tr->launched_batch.km);
			// FIXME: temporary solution for reads fail to fit in microbatch
			// cpu kernel
			for (kernel_batch.count; kernel_batch.count < tr->launched_batch.count; kernel_batch.count++) {
				fprintf(stderr, "[WARNING] Run CPU kernel for read %d\n", iread);
				mm_map_chain(s->p->mi, s->p->opt, &kernel_batch.reads[kernel_batch.count], b, kernel_batch.km);
			}
			assert(kernel_batch.count == tr->launched_batch.count);
			kernel_batch = tr->launched_batch;
			tr->is_full = 0;
			tr->is_pending = 1;
			tr->has_launched = 0;
			tr->launched_batch = tr->acc_batch;
			tr->acc_batch = tr->pending_batch;
			tr->pending_batch = kernel_batch;
#endif
		}

		// NOTE: Because it just submit the GPU task, this timer doesn't make sense for GPU
		b->timers[MM_TIME_CHAIN] += realtime() - t1;

		mm_batch_trbuf_t* batch = &tr->pending_batch;

		if (tr->is_pending) {

			/* Copy rep_len & frag_gap to step_t */
			for (iread = 0; iread < batch->count; iread++) {
				i = batch->reads[iread].seq.i;
				j = batch->reads[iread].seq.seg_id;
				off = s->seg_off[i] + j;
				for (int k = 0; k < batch->reads[iread].n_seg; k++) {
					s->rep_len[off + k] = batch->reads[iread].rep_len;
					s->frag_gap[off + k] = batch->reads[iread].frag_gap;
				}
			}
			// Align
			for (iread = 0; iread < batch->count; iread++) {
				i = batch->reads[iread].seq.i;
				off = s->seg_off[i];
				j = batch->reads[iread].seq.seg_id;
				mm_map_align(s->p->mi, s->p->opt, &batch->reads[iread], &s->reg[off + j], &s->n_reg[off + j], b, batch->km);
				if (s->p->opt->flag & MM_F_INDEPEND_SEG) {
					if (s->n_seg[i] == 2 && ((j == 0 && (pe_ori >> 1 & 1)) || (j == 1 && (pe_ori & 1)))) {
						int k, t;
						mm_revcomp_bseq(&s->seq[off + j]);
						for (k = 0; k < s->n_reg[off + j]; ++k) {
							mm_reg1_t* r = &s->reg[off + j][k];
							t = r->qs;
							r->qs = batch->reads[iread].qlens[j] - r->qe;
							r->qe = batch->reads[iread].qlens[j] - t;
							r->rev = !r->rev;
						}
					}
				} else {
					for (j = 0; j < batch->reads[iread].n_seg;
					    ++j) { // flip the query strand and coordinate to the
						// original read strand
						if (s->n_seg[i] == 2 &&
						    ((j == 0 && (pe_ori >> 1 & 1)) ||
							(j == 1 && (pe_ori & 1)))) {
							int k, t;
							mm_revcomp_bseq(&s->seq[off + j]);
							for (k = 0; k < s->n_reg[off + j]; ++k) {
								mm_reg1_t* r = &s->reg[off + j][k];
								t = r->qs;
								r->qs = batch->reads[iread].qlens[j] - r->qe;
								r->qe = batch->reads[iread].qlens[j] - t;
								r->rev = !r->rev;
							}
						}
					}
				}
				if (mm_dbg_flag & MM_DBG_PRINT_QNAME)
					fprintf(stderr, "QT\t%s\t%d\t%.6f\n", s->seq[off].name, tid, realtime() - t);
			}

			// reset pending batch
			mm_trbuf_batch_reset(batch, s->batch_max_reads, s->p->opt);
			tr->pending_batch = *batch;
			tr->is_pending = 0;
			tr->pending_batch.batchid = tr->acc_batch.batchid + 1;

		} // if tr->is_pending;
	}
}

/**
 * merge_hits: Merge mapping results from split indices
 * @s: step_t structure containing sequences and output arrays
 *
 * When minimap2 splits the reference into multiple indices for parallel
 * mapping, this function merges the partial results back together:
 * 1. Reads partial results from multiple temporary files
 * 2. Combines regions from each index partition
 * 3. Restores proper reference IDs by applying offsets
 * 4. Applies post-processing (error estimation, MAPQ calculation)
 *
 * This enables efficient split-index mapping and reduction of peak memory.
 */
static void merge_hits(step_t *s)
{
	int f, i, k0, k, max_seg = 0, *n_reg_part, *rep_len_part, *frag_gap_part, *qlens;
	void *km;
	FILE **fp = s->p->fp_parts;
	const mm_mapopt_t *opt = s->p->opt;

	km = km_init();
	for (f = 0; f < s->n_frag; ++f)
		max_seg = max_seg > s->n_seg[f] ? max_seg : s->n_seg[f];
	qlens = CALLOC(int, max_seg + s->p->n_parts * 3);
	n_reg_part = qlens + max_seg;
	rep_len_part = n_reg_part + s->p->n_parts;
	frag_gap_part = rep_len_part + s->p->n_parts;
	for (f = 0, k = k0 = 0; f < s->n_frag; ++f)
	{
		k0 = k;
		for (i = 0; i < s->n_seg[f]; ++i, ++k)
		{
			int j, l, t, rep_len = 0;
			qlens[i] = s->seq[k].l_seq;
			for (j = 0, s->n_reg[k] = 0; j < s->p->n_parts; ++j)
			{
				mm_err_fread(&n_reg_part[j], sizeof(int), 1, fp[j]);
				mm_err_fread(&rep_len_part[j], sizeof(int), 1, fp[j]);
				mm_err_fread(&frag_gap_part[j], sizeof(int), 1, fp[j]);
				s->n_reg[k] += n_reg_part[j];
				if (rep_len < rep_len_part[j])
					rep_len = rep_len_part[j];
			}
			s->reg[k] = CALLOC(mm_reg1_t, s->n_reg[k]);
			for (j = 0, l = 0; j < s->p->n_parts; ++j)
			{
				for (t = 0; t < n_reg_part[j]; ++t, ++l)
				{
					mm_reg1_t *r = &s->reg[k][l];
					uint32_t capacity;
					mm_err_fread(r, sizeof(mm_reg1_t), 1, fp[j]);
					r->rid += s->p->rid_shift[j];
					if (opt->flag & MM_F_CIGAR)
					{
						mm_err_fread(&capacity, 4, 1, fp[j]);
						r->p = (mm_extra_t *)calloc(capacity, 4);
						r->p->capacity = capacity;
						mm_err_fread(r->p, r->p->capacity, 4, fp[j]);
					}
				}
			}
			if (!(opt->flag & MM_F_SR) && s->seq[k].l_seq >= opt->rank_min_len)
				mm_update_dp_max(s->seq[k].l_seq, s->n_reg[k], s->reg[k], opt->rank_frac, opt->a, opt->b);
			for (j = 0; j < s->n_reg[k]; ++j)
			{
				mm_reg1_t *r = &s->reg[k][j];
				if (r->p)
					r->p->dp_max2 = 0; // reset ->dp_max2 as mm_set_parent() doesn't clear it; necessary with mm_update_dp_max()
				r->subsc = 0;		   // this may not be necessary
				r->n_sub = 0;		   // n_sub will be an underestimate as we don't see all the chains now, but it can't be accurate anyway
			}
			mm_hit_sort(km, &s->n_reg[k], s->reg[k], opt->alt_drop);
			mm_set_parent(km, opt->mask_level, opt->mask_len, s->n_reg[k], s->reg[k], opt->a * 2 + opt->b, opt->flag & MM_F_HARD_MLEVEL, opt->alt_drop);
			if (!(opt->flag & MM_F_ALL_CHAINS))
			{
				mm_select_sub(km, opt->pri_ratio, s->p->mi->k * 2, opt->best_n, 0, opt->max_gap * 0.8, &s->n_reg[k], s->reg[k]);
				mm_set_sam_pri(s->n_reg[k], s->reg[k]);
			}
			mm_set_mapq(km, s->n_reg[k], s->reg[k], opt->min_chain_score, opt->a, rep_len, !!(opt->flag & MM_F_SR));
		}
		if (s->n_seg[f] == 2 && opt->pe_ori >= 0 && (opt->flag & MM_F_CIGAR))
			mm_pair(km, frag_gap_part[0], opt->pe_bonus, opt->a * 2 + opt->b, opt->a, qlens, &s->n_reg[k0], &s->reg[k0]);
	}
	free(qlens);
	km_destroy(km);
}

/**
 * worker_pipeline: Three-stage pipeline worker - coordinates read I/O, mapping, and output
 * @shared: pipeline_t structure with global settings
 * @step: pipeline stage (0=read, 1=map, 2=output)
 * @in: input data from previous stage (or NULL for stage 0)
 * @return: output to next stage (NULL for stage 2)
 *
 * Implements kt_pipeline() callback for three-stage processing:
 * - STAGE 0: Reads sequences from input file(s) into batches
 * - STAGE 1: Maps each batch by calling worker_for() on multiple threads
 * - STAGE 2: Outputs results and performs merge_hits() if using split indices
 *
 * Enables I/O parallelization: reading while mapping, outputting while reading.
 */
static void *worker_pipeline(void *shared, int step, void *in)
{
	int i, j, k;
	pipeline_t *p = (pipeline_t *)shared;
	if (step == 0)
	{ // step 0: read sequences
		return init_step(p);
	}
	else if (step == 1)
	{ // step 1: map
		step_t *s = (step_t *)in;
		if (p->n_parts > 0)
			merge_hits((step_t *)in);
		else
			kt_for(p->n_threads, worker_for, in, ((step_t *)in)->n_frag);

		// Flush any remaining reads in per-thread buffers so partial batches are processed
		for (int tid = 0; tid < p->n_threads; ++tid)
			worker_for(in, -1, tid);
		return in;
	}
	else if (step == 2)
	{ // step 2: output
		void *km = 0;
		step_t *s = (step_t *)in;
		const mm_idx_t *mi = p->mi;
		// consolidate timers from threads
		mm_consolidate_timers(s, p);

		if ((p->opt->flag & MM_F_OUT_CS) && !(mm_dbg_flag & MM_DBG_NO_KALLOC))
			km = km_init();
		for (k = 0; k < s->n_frag; ++k)
		{
			int seg_st = s->seg_off[k], seg_en = s->seg_off[k] + s->n_seg[k];
			for (i = seg_st; i < seg_en; ++i)
			{
				mm_bseq1_t *t = &s->seq[i];
				if (p->opt->split_prefix && p->n_parts == 0)
				{ // then write to temporary files
					mm_err_fwrite(&s->n_reg[i], sizeof(int), 1, p->fp_split);
					mm_err_fwrite(&s->rep_len[i], sizeof(int), 1, p->fp_split);
					mm_err_fwrite(&s->frag_gap[i], sizeof(int), 1, p->fp_split);
					for (j = 0; j < s->n_reg[i]; ++j)
					{
						mm_reg1_t *r = &s->reg[i][j];
						mm_err_fwrite(r, sizeof(mm_reg1_t), 1, p->fp_split);
						if (p->opt->flag & MM_F_CIGAR)
						{
							mm_err_fwrite(&r->p->capacity, 4, 1, p->fp_split);
							mm_err_fwrite(r->p, r->p->capacity, 4, p->fp_split);
						}
					}
				}
				else if (s->n_reg[i] > 0)
				{ // the query has at least one hit
					for (j = 0; j < s->n_reg[i]; ++j)
					{
						mm_reg1_t *r = &s->reg[i][j];
						assert(!r->sam_pri || r->id == r->parent);
						if ((p->opt->flag & MM_F_NO_PRINT_2ND) && r->id != r->parent)
							continue;
						if (p->opt->flag & MM_F_OUT_SAM)
							mm_write_sam3(&p->str, mi, t, i - seg_st, j, s->n_seg[k], &s->n_reg[seg_st], (const mm_reg1_t *const *)&s->reg[seg_st], km, p->opt->flag, s->rep_len[i]);
						else
							mm_write_paf3(&p->str, mi, t, r, km, p->opt->flag, s->rep_len[i]);
						mm_err_puts(p->str.s);
					}
				}
				else if ((p->opt->flag & MM_F_PAF_NO_HIT) || ((p->opt->flag & MM_F_OUT_SAM) && !(p->opt->flag & MM_F_SAM_HIT_ONLY)))
				{ // output an empty hit, if requested
					if (p->opt->flag & MM_F_OUT_SAM)
						mm_write_sam3(&p->str, mi, t, i - seg_st, -1, s->n_seg[k], &s->n_reg[seg_st], (const mm_reg1_t *const *)&s->reg[seg_st], km, p->opt->flag, s->rep_len[i]);
					else
						mm_write_paf3(&p->str, mi, t, 0, 0, p->opt->flag, s->rep_len[i]);
					mm_err_puts(p->str.s);
				}
			}
		}
		km_destroy(km);
		if (mm_verbose >= 3)
			fprintf(stderr, "[M::%s::%.3f*%.2f] mapped %d sequences\n", __func__, realtime() - mm_realtime0, cputime() / (realtime() - mm_realtime0), s->n_seq);
		free_step(s);
	}
	return 0;
}

/**
 * open_bseqs: Open sequence input file handles
 * @n: number of files to open
 * @fn: array of filenames
 * @return: array of mm_bseq_file_t pointers (opened file handles)
 *
 * Opens multiple sequence input files and returns file handles for batch reading.
 * Handles errors gracefully by closing any successfully opened files if any fail.
 */
static mm_bseq_file_t **open_bseqs(int n, const char **fn)
{
	mm_bseq_file_t **fp;
	int i, j;
	fp = (mm_bseq_file_t **)calloc(n, sizeof(mm_bseq_file_t *));
	for (i = 0; i < n; ++i)
	{
		if ((fp[i] = mm_bseq_open(fn[i])) == 0)
		{
			if (mm_verbose >= 1)
				fprintf(stderr, "ERROR: failed to open file '%s': %s\n", fn[i], strerror(errno));
			for (j = 0; j < i; ++j)
				mm_bseq_close(fp[j]);
			free(fp);
			return 0;
		}
	}
	return fp;
}

/**
 * mm_map_file_frag: Main entry point - map sequence files with multi-threading
 * @idx: minimap2 index
 * @n_segs: number of input file segments (1=single file, 2+=paired-end/fragment files)
 * @fn: array of filenames
 * @opt: mapping options
 * @n_threads: number of worker threads to use
 * @return: 0 on success, -1 on error
 *
 * High-level API function that:
 * 1. Opens input files
 * 2. Initializes the three-stage kt_pipeline
 * 3. Orchestrates parallel mapping across multiple threads
 * 4. Handles optional output splitting for large datasets
 *
 * This is typically the main entry point for end-users or applications.
 */
int mm_map_file_frag(const mm_idx_t *idx, int n_segs, const char **fn, const mm_mapopt_t *opt, int n_threads)
{
	int i, pl_threads;
	pipeline_t pl;
	if (n_segs < 1)
		return -1;
	memset(&pl, 0, sizeof(pipeline_t));
	pl.n_fp = n_segs;
	pl.fp = open_bseqs(pl.n_fp, fn);
	if (pl.fp == 0)
		return -1;
	pl.opt = opt, pl.mi = idx;
	pl.n_threads = n_threads > 1 ? n_threads : 1;
	pl.mini_batch_size = opt->mini_batch_size;
	if (opt->split_prefix)
		pl.fp_split = mm_split_init(opt->split_prefix, idx);
	pl_threads = n_threads == 1 ? 1 : (opt->flag & MM_F_2_IO_THREADS) ? 3
																	  : 2;
	kt_pipeline(pl_threads, worker_pipeline, &pl, 3);

	free(pl.str.s);
	if (pl.fp_split)
		fclose(pl.fp_split);
	for (i = 0; i < pl.n_fp; ++i)
		mm_bseq_close(pl.fp[i]);
	free(pl.fp);
	return 0;
}

/**
 * mm_map_file: Convenience wrapper for mapping a single sequence file
 * @idx: minimap2 index
 * @fn: filename
 * @opt: mapping options
 * @n_threads: number of worker threads
 * @return: 0 on success, -1 on error
 *
 * Simplified entry point for single-file mapping.
 * Simply calls mm_map_file_frag() with n_segs=1.
 */
int mm_map_file(const mm_idx_t *idx, const char *fn, const mm_mapopt_t *opt, int n_threads)
{
	return mm_map_file_frag(idx, 1, &fn, opt, n_threads);
}

/**
 * mm_split_merge: Map sequences using split index files and merge results
 * @n_segs: number of input query sequence files
 * @fn: array of query filenames
 * @opt: mapping options
 * @n_split_idx: number of split index files (parts)
 * @return: 0 on success, -1 on error
 *
 * Handles mapping for large reference sequences split into multiple index files.
 * Reconstructs reference ID space by reading from split parts via separate FILE handles.
 *
 * Process:
 * - Open query sequence files and split index files
 * - Compute cumulative rid_shift offsets for stitching reference ID space
 * - Output SAM headers for all reference sequences across all parts
 * - Execute worker_pipeline with 2 threads to read and process queries
 * - Each query is mapped against all index parts simultaneously
 * - Results are merged back to original reference coordinates via rid_shift
 * - Cleanup: close files, destroy index, remove temporary split files
 *
 * Used for reference sequences that exceed single index file capacity.
 */
int mm_split_merge(int n_segs, const char **fn, const mm_mapopt_t *opt, int n_split_idx)
{
	if (n_segs < 1 || n_split_idx < 1)
		return -1;

	int i;
	pipeline_t pl;
	mm_idx_t *mi;
	memset(&pl, 0, sizeof(pipeline_t));
	pl.n_fp = n_segs;
	pl.fp = open_bseqs(pl.n_fp, fn);
	if (pl.fp == 0)
		return -1;
	pl.opt = opt;
	pl.mini_batch_size = opt->mini_batch_size;

	pl.n_parts = n_split_idx;
	pl.fp_parts = CALLOC(FILE *, pl.n_parts);
	pl.rid_shift = CALLOC(uint32_t, pl.n_parts);
	pl.mi = mi = mm_split_merge_prep(opt->split_prefix, n_split_idx, pl.fp_parts, pl.rid_shift);
	if (pl.mi == 0)
	{
		free(pl.fp_parts);
		free(pl.rid_shift);
		return -1;
	}
	for (i = n_split_idx - 1; i > 0; --i)
		pl.rid_shift[i] = pl.rid_shift[i - 1];
	for (pl.rid_shift[0] = 0, i = 1; i < n_split_idx; ++i)
		pl.rid_shift[i] += pl.rid_shift[i - 1];
	if (opt->flag & MM_F_OUT_SAM)
		for (i = 0; i < (int32_t)pl.mi->n_seq; ++i)
			printf("@SQ\tSN:%s\tLN:%d\n", pl.mi->seq[i].name, pl.mi->seq[i].len);

	kt_pipeline(2, worker_pipeline, &pl, 3);

	free(pl.str.s);
	mm_idx_destroy(mi);
	free(pl.rid_shift);
	for (i = 0; i < n_split_idx; ++i)
		fclose(pl.fp_parts[i]);
	free(pl.fp_parts);
	for (i = 0; i < pl.n_fp; ++i)
		mm_bseq_close(pl.fp[i]);
	free(pl.fp);
	mm_split_rm_tmp(opt->split_prefix, n_split_idx);
	return 0;
}
