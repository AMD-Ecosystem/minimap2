/**
 * @file chain_query.c
 * @brief Implementation of the high-level chaining API
 *
 * Provides mm_chain_query() as the main entry point for the chaining stage.
 * This is a standalone implementation that doesn't depend on full minimap2.
 */

#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "mm2_chain.h"
#include "chain_priv.h"  /* For mg_lchain_dp, mg_lchain_rmq */
#include "kalloc.h"

/* Default option values matching minimap2's mm_mapopt_init() */
#define DEFAULT_MAX_GAP       5000
#define DEFAULT_BW            500
#define DEFAULT_MAX_CHAIN_SKIP 25
#define DEFAULT_MAX_CHAIN_ITER 5000
#define DEFAULT_MIN_CNT       3
#define DEFAULT_MIN_CHAIN_SCORE 40
#define DEFAULT_RMQ_INNER_DIST 1000
#define DEFAULT_RMQ_SIZE_CAP  100000
#define DEFAULT_CHAIN_GAP_SCALE 0.8f
#define DEFAULT_CHAIN_SKIP_SCALE 0.0f
#define DEFAULT_K             15

void mm_chain_opt_init(mm_chain_opt_t *opt)
{
    assert(opt != NULL);
    memset(opt, 0, sizeof(*opt));
    
    /* Gap limits */
    opt->max_gap = DEFAULT_MAX_GAP;
    opt->max_gap_ref = 0;  /* 0 = use max_gap */
    opt->bw = DEFAULT_BW;
    opt->bw_long = 0;
    
    /* Chaining limits */
    opt->max_chain_skip = DEFAULT_MAX_CHAIN_SKIP;
    opt->max_chain_iter = DEFAULT_MAX_CHAIN_ITER;
    opt->min_cnt = DEFAULT_MIN_CNT;
    opt->min_chain_score = DEFAULT_MIN_CHAIN_SCORE;
    
    /* RMQ parameters */
    opt->rmq_inner_dist = DEFAULT_RMQ_INNER_DIST;
    opt->rmq_size_cap = DEFAULT_RMQ_SIZE_CAP;
    opt->rmq_rescue_size = 1000.0f;
    opt->rmq_rescue_ratio = 0.5f;
    
    /* Scoring */
    opt->chain_gap_scale = DEFAULT_CHAIN_GAP_SCALE;
    opt->chain_skip_scale = DEFAULT_CHAIN_SKIP_SCALE;
    
    /* Algorithm */
    opt->algorithm = MM_CHAIN_ALG_DP;
    
    /* Mode flags */
    opt->is_splice = 0;
    opt->is_sr = 0;
    opt->n_segs = 1;
    
    /* Index params */
    opt->k = DEFAULT_K;
}

void mm_chain_opt_update(mm_chain_opt_t *opt, int k)
{
    assert(opt != NULL);
    assert(k > 0 && k <= 28);  /* Reasonable k-mer size range */
    opt->k = k;
}

mm_chain_result_t mm_chain_query(const mm_chain_opt_t *opt,
                                  int64_t n_anchors, mm128_t *anchors,
                                  int qlen, void *km)
{
    mm_chain_result_t result = {0};  /* Zero-initialize */
    
    /* Validate inputs */
    if (!opt) return result;
    if (n_anchors <= 0 || !anchors) return result;
    
    /* Compute chaining parameters */
    int max_gap_qry, max_gap_ref;
    float pen_gap, pen_skip;
    
    /* Set max chaining gap on query: for short reads, allow gaps up to read length */
    max_gap_qry = (opt->is_sr && qlen > opt->max_gap) ? qlen : opt->max_gap;
    
    /* Set max chaining gap on reference */
    max_gap_ref = (opt->max_gap_ref > 0) ? opt->max_gap_ref : opt->max_gap;
    
    /* Compute gap penalties based on k-mer size
     * Penalty = scale * 0.01 * k
     * With default scale=0.8 and k=15: penalty = 0.12
     */
    pen_gap = opt->chain_gap_scale * 0.01f * (float)opt->k;
    pen_skip = opt->chain_skip_scale * 0.01f * (float)opt->k;
    
    /* Run chaining algorithm */
    int n_chains = 0;
    uint64_t *u = NULL;
    mm128_t *a_out = NULL;
    
    if (opt->algorithm == MM_CHAIN_ALG_RMQ) {
        a_out = mg_lchain_rmq(
            opt->max_gap, opt->rmq_inner_dist, opt->bw,
            opt->max_chain_skip, opt->rmq_size_cap,
            opt->min_cnt, opt->min_chain_score,
            pen_gap, pen_skip,
            n_anchors, anchors, &n_chains, &u, km);
    } else {
        a_out = mg_lchain_dp(
            max_gap_ref, max_gap_qry, opt->bw,
            opt->max_chain_skip, opt->max_chain_iter,
            opt->min_cnt, opt->min_chain_score,
            pen_gap, pen_skip,
            opt->is_splice, opt->n_segs,
            n_anchors, anchors, &n_chains, &u, km);
    }
    
    /* Package results */
    result.n_chains = n_chains;
    result.u = u;
    result.a = a_out;
    result.frag_gap = max_gap_ref;
    
    /* Calculate total anchor count from chains */
    result.n_anchors = 0;
    for (int i = 0; i < n_chains; i++) {
        result.n_anchors += MM_CHAIN_COUNT(u[i]);
    }
    
    return result;
}

void mm_chain_result_free(mm_chain_result_t *result, void *km)
{
    if (!result) return;
    if (!result->u && !result->a) return;  /* Already freed or empty */
    
    if (km) {
        kfree(km, result->u);
        kfree(km, result->a);
    } else {
        free(result->u);
        free(result->a);
    }
    
    result->u = NULL;
    result->a = NULL;
    result->n_chains = 0;
    result->n_anchors = 0;
}
