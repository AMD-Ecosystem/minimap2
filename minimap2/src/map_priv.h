/**
 * @file map_priv.h
 * @brief Private data structures and functions for the mapping pipeline
 *
 * This header contains internal structures and functions used by map.c
 * for the three-stage mapping pipeline (seed -> chain -> align).
 * These definitions are not part of the public API.
 */

#ifndef MAP_PRIV_H
#define MAP_PRIV_H

#include <assert.h>
#include "minimap.h"
#include "bseq.h"
#include "kseq.h"

/* Core headers */
#include "misc.h"
#include "index.h"
#include "format.h"
#include "splitidx.h"

/* Stage-specific private headers */
#include "seed_priv.h"
#include "chain_priv.h"
#include "hit_priv.h"
#include "align_priv.h"

/* Debug flags */
#define MM_DBG_NO_KALLOC     0x1
#define MM_DBG_PRINT_QNAME   0x2
#define MM_DBG_PRINT_SEED    0x4
#define MM_DBG_PRINT_CHAIN   0x10

#define N_ACCUM 64

struct mm_tbuf_s {
	void* km;
	int rep_len, frag_gap; // updated per read.
	double timers[MM_N_THR_TIMERS];
}; // per thread

// Forward declarations
typedef struct pipeline_s pipeline_t;
typedef struct step_s step_t;

// Sequence metadata
typedef struct {
	long i; // read id
	int seg_id; // segment id
	char name[200]; // name of the sequence
	uint32_t len; // length of the sequence

	// index metadata
	int n_alt; // number of alternate mappings
	int is_alt; // reference sequences only

	// sequence info
	int qlen_sum; // sum of query lengths
} mm_seq_meta_t;

// Chain read structure - holds data for one read through the mapping pipeline
typedef struct chain_read_s {
	mm_seq_meta_t seq;

	// minimap2 input data for reads
	const char** qseqs; // sequences for each segment (allocated in worker_for, freed after seeding)
	int* qlens; // query length for each segment (allocated in worker_for, freed after seeding)
	int n_seg; // number of segments

	// DEBUG: for SCORE CHECK after chaining
#if defined(DEBUG_CHECK) && 0
	int32_t* f;
	int64_t* p;
#endif
	int rep_len; // repetitive length
	int frag_gap; // fragment gap

	// seeding outputs
	uint64_t* mini_pos; // minimizer positions
	int n_mini_pos; // number of minimizer positions

	// seeding output, updated in chaining
	mm128_t* a; // array of anchors
	int64_t n; // number of anchors (n_a)

	// chaining outputs
	uint64_t* u; // chain scores and lengths
	int n_u; // number of chains (n_regs0)
} chain_read_t;

// Pipeline structure - global state for multi-threaded mapping
typedef struct pipeline_s {
	int n_processed; // number of sequences processed
	int n_threads; // number of worker threads
	int n_fp; // number of input files
	int64_t mini_batch_size; // sequences per mini-batch
	const mm_mapopt_t* opt; // mapping options
	mm_bseq_file_t** fp; // input file handles
	const mm_idx_t* mi; // minimap2 index
	kstring_t str; // output buffer

	// split index support
	int n_parts; // number of index parts
	uint32_t* rid_shift; // reference ID offsets per part
	FILE* fp_split; // split output file
	FILE** fp_parts; // part input files
} pipeline_t;


// Batch buffer - holds multiple reads for GPU/CPU processing
typedef struct {
	int batchid; // batch identifier
	void* km; // memory pool for this batch
	int count; // number of reads in the batch
	size_t total_n; // total number of anchors in the batch
	chain_read_t* reads; // array of reads
} mm_batch_trbuf_t;

// Thread read buffer - 3-batch pipeline for overlapping seed/chain/align stages
typedef struct {
	mm_batch_trbuf_t acc_batch; // accumulation batch (collecting seeds)
	int is_full; // accumulation batch is full

	mm_batch_trbuf_t launched_batch; // launched batch (chaining in progress)
	int has_launched; // has launched batch

	mm_batch_trbuf_t pending_batch; // pending batch (ready for chaining)
	int is_pending; // has pending batch
} mm_trbuf_t;

// Pipeline step structure - data for one batch of sequences
typedef struct step_s {
	const pipeline_t* p; // parent pipeline
	int n_seq; // number of sequences
	int n_frag; // number of fragments
	mm_bseq1_t* seq; // sequence data
	int* n_reg; // number of regions per sequence
	int* seg_off; // segment offsets
	int* n_seg; // number of segments per fragment
	int* rep_len; // repetitive length per sequence
	int* frag_gap; // fragment gap per sequence
	mm_reg1_t** reg; // mapping regions
	mm_tbuf_t** buf; // thread buffers
	int batch_max_reads; // maximum reads per batch
	size_t batch_max_anchors; // maximum anchors per batch
	mm_trbuf_t** trbuf; // thread read buffers
	int gpu_min_n; // minimum anchors for GPU chaining
} step_t;

#ifdef __cplusplus
extern "C" {
#endif

// Mapping pipeline functions
void mm_map_seed(const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t *read_, mm_tbuf_t *b, void *km);
void mm_map_chain(const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t *read_, mm_tbuf_t *b, void *km);
void mm_map_align(const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t *read_, mm_reg1_t **regs, int *n_regs, mm_tbuf_t *b, void *km);

// Error estimation
void mm_est_err(const mm_idx_t *mi, int qlen, int n_regs, mm_reg1_t *regs,
                const mm128_t *a, int32_t n, const uint64_t *mini_pos);

// Seed collection functions - exposed for GPU code usage
mm128_t* collect_seed_hits_heap(void* km, const mm_mapopt_t* opt, int max_occ, const mm_idx_t* mi, const char* qname, const mm128_v* mv, int qlen, int64_t* n_a, int* rep_len, int* n_mini_pos, uint64_t** mini_pos);
mm128_t* collect_seed_hits(void* km, const mm_mapopt_t* opt, int max_occ, const mm_idx_t* mi, const char* qname, const mm128_v* mv, int qlen, int64_t* n_a, int* rep_len, int* n_mini_pos, uint64_t** mini_pos);

#ifdef __cplusplus
}
#endif

#endif // MAP_PRIV_H