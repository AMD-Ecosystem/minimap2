/**
 * @file cli_common.h
 * @brief Common utilities for minimap2 stage CLI tools
 *
 * Provides shared functionality for:
 * - JSON input/output using cJSON (via cli_json.h)
 * - Index loading and sequence reading
 * - Resource management (RAII wrappers)
 *
 * Note: This header requires minimap2 library. For standalone JSON utilities
 * without minimap2 dependency, use cli_json.h directly.
 */
#ifndef CLI_COMMON_H
#define CLI_COMMON_H

#include "cli_json.h"  /* JSON utilities (no minimap2 dependency) */

extern "C" {
#include "minimap.h"
#include "map_priv.h"
#include "kalloc.h"
#include "bseq.h"
}

/* ============================================================================
 * RAII Wrapper for kalloc Memory Pool (requires kalloc.h)
 * ============================================================================ */

/** RAII wrapper for kalloc memory pool. */
class KallocGuard {
    void* km_;
public:
    KallocGuard() : km_(km_init()) {}
    ~KallocGuard() { if (km_) km_destroy(km_); }
    
    // No copy or move (memory pool should not be transferred)
    KallocGuard(const KallocGuard&) = delete;
    KallocGuard& operator=(const KallocGuard&) = delete;
    KallocGuard(KallocGuard&&) = delete;
    KallocGuard& operator=(KallocGuard&&) = delete;
    
    void* get() const { return km_; }
    operator void*() const { return km_; }
};

/* ============================================================================
 * Index and Sequence Loading
 * ============================================================================ */

/** Load minimap2 index from reference file. */
static inline mm_idx_t* load_index(const char* ref_path, mm_idxopt_t* iopt) {
    mm_idx_reader_t* idx_rdr = mm_idx_reader_open(ref_path, iopt, NULL);
    if (!idx_rdr) {
        fprintf(stderr, "Error: Failed to open reference file: %s\n", ref_path);
        return NULL;
    }
    mm_idx_t* mi = mm_idx_reader_read(idx_rdr, 1);
    mm_idx_reader_close(idx_rdr);
    if (!mi) fprintf(stderr, "Error: Failed to build index from: %s\n", ref_path);
    return mi;
}

/** Load query sequences from FASTA/FASTQ file. */
static inline mm_bseq1_t* load_queries(const char* query_path, int* n_seqs) {
    mm_bseq_file_t* fp = mm_bseq_open(query_path);
    if (!fp) {
        fprintf(stderr, "Error: Failed to open query file: %s\n", query_path);
        return NULL;
    }
    mm_bseq1_t* seqs = mm_bseq_read(fp, 1024 * 1024, 0, n_seqs);
    mm_bseq_close(fp);
    return seqs;
}

/** Free query sequences. */
static inline void free_queries(mm_bseq1_t* seqs, int n_seqs) {
    if (!seqs) return;
    for (int i = 0; i < n_seqs; i++) {
        free(seqs[i].seq);
        free(seqs[i].qual);
        free(seqs[i].name);
        free(seqs[i].comment);
    }
    free(seqs);
}

/* ============================================================================
 * JSON Input Helpers
 * ============================================================================ */

/** Load seeds from JSON query object into kalloc memory. Returns number of seeds. */
static inline int64_t load_seeds_from_json(cJSON* query_json, mm128_t** anchors, void* km) {
    if (!query_json) { *anchors = NULL; return 0; }
    
    cJSON* seeds = cJSON_GetObjectItem(query_json, "seeds");
    if (!seeds || !cJSON_IsArray(seeds)) { *anchors = NULL; return 0; }
    
    int n_seeds = cJSON_GetArraySize(seeds);
    if (n_seeds == 0) { *anchors = NULL; return 0; }
    
    *anchors = (mm128_t*)kmalloc(km, n_seeds * sizeof(mm128_t));
    if (!*anchors) {
        fprintf(stderr, "Error: Memory allocation failed for seeds\n");
        return 0;
    }
    
    int idx = 0;
    cJSON* seed;
    cJSON_ArrayForEach(seed, seeds) {
        (*anchors)[idx].x = json_get_uint64(cJSON_GetObjectItem(seed, "x"));
        (*anchors)[idx].y = json_get_uint64(cJSON_GetObjectItem(seed, "y"));
        idx++;
    }
    return idx;
}

/** Load chains from JSON query object. Returns number of chains. */
static inline int load_chains_from_json(cJSON* query_json, uint64_t** u, void* km) {
    if (!query_json) { *u = NULL; return 0; }
    
    cJSON* chains = cJSON_GetObjectItem(query_json, "chains");
    if (!chains || !cJSON_IsArray(chains)) { *u = NULL; return 0; }
    
    int n_chains = cJSON_GetArraySize(chains);
    if (n_chains == 0) { *u = NULL; return 0; }
    
    *u = (uint64_t*)kmalloc(km, n_chains * sizeof(uint64_t));
    if (!*u) {
        fprintf(stderr, "Error: Memory allocation failed for chains\n");
        return 0;
    }
    
    int idx = 0;
    cJSON* chain;
    cJSON_ArrayForEach(chain, chains) {
        int32_t score = json_get_int(cJSON_GetObjectItem(chain, "score"), 0);
        int32_t length = json_get_int(cJSON_GetObjectItem(chain, "length"), 0);
        (*u)[idx++] = ((uint64_t)score << 32) | (uint32_t)length;
    }
    return n_chains;
}

/** Get index params (k, w) from JSON. */
static inline void get_params_from_json(cJSON* json, int* k, int* w) {
    cJSON* params = cJSON_GetObjectItem(json, "index_params");
    if (!params) return;
    *k = json_get_int(cJSON_GetObjectItem(params, "k"), *k);
    *w = json_get_int(cJSON_GetObjectItem(params, "w"), *w);
}

/* ============================================================================
 * chain_read_t Helper
 * ============================================================================ */

/** Initialize chain_read_t from sequence. */
static inline void init_chain_read(chain_read_t* read, const mm_bseq1_t* seq, void* km) {
    memset(read, 0, sizeof(chain_read_t));
    
    read->n_seg = 1;
    read->qlens = (int*)kmalloc(km, sizeof(int));
    read->qlens[0] = seq->l_seq;
    read->qseqs = (const char**)kmalloc(km, sizeof(char*));
    read->qseqs[0] = seq->seq;
    
    if (seq->name) {
        strncpy(read->seq.name, seq->name, 199);
        read->seq.name[199] = '\0';
    }
    read->seq.qlen_sum = seq->l_seq;
}

/* ============================================================================
 * JSON Output Helpers
 * ============================================================================ */

/** Create base output JSON with common fields. */
static inline cJSON* create_output_json(const char* name, const char* description,
                                        const char* ref_path, const char* query_path,
                                        int k, int w) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name);
    cJSON_AddStringToObject(root, "description", description);
    
    cJSON* ref_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(ref_obj, "file", ref_path);
    cJSON_AddItemToObject(root, "reference", ref_obj);
    
    cJSON* query_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(query_obj, "file", query_path);
    cJSON_AddItemToObject(root, "query", query_obj);
    
    cJSON* params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "k", k);
    cJSON_AddNumberToObject(params, "w", w);
    cJSON_AddItemToObject(root, "index_params", params);
    
    return root;
}

/** Add seeds array to query item from anchors. */
static inline void add_seeds_to_query(cJSON* query_item, mm128_t* anchors, int64_t n) {
    cJSON* seeds_arr = cJSON_CreateArray();
    for (int64_t j = 0; j < n; j++) {
        cJSON_AddItemToArray(seeds_arr, json_anchor(anchors[j].x, anchors[j].y));
    }
    cJSON_AddItemToObject(query_item, "seeds", seeds_arr);
    cJSON_AddNumberToObject(query_item, "n_seeds", (int)n);
}

/** Add chains array to query item from chain read. */
static inline void add_chains_to_query(cJSON* query_item, chain_read_t* read) {
    cJSON* chains_arr = cJSON_CreateArray();
    int64_t anchor_offset = 0;
    
    for (int j = 0; j < read->n_u; j++) {
        int32_t score = (int32_t)(read->u[j] >> 32);
        int32_t len = (int32_t)(read->u[j] & 0xFFFFFFFF);
        
        if (len > 0 && anchor_offset + len <= read->n) {
            uint32_t first_qpos = (uint32_t)(read->a[anchor_offset].y & 0xFFFFFFFF);
            uint32_t first_tpos = (uint32_t)(read->a[anchor_offset].x);
            uint32_t last_qpos = (uint32_t)(read->a[anchor_offset + len - 1].y & 0xFFFFFFFF);
            uint32_t last_tpos = (uint32_t)(read->a[anchor_offset + len - 1].x);
            
            cJSON_AddItemToArray(chains_arr, json_chain(score, len, 
                first_qpos, first_tpos, last_qpos, last_tpos));
        }
        anchor_offset += len;
    }
    
    cJSON_AddItemToObject(query_item, "chains", chains_arr);
    cJSON_AddNumberToObject(query_item, "n_chains", read->n_u);
}

/** Create JSON object for a single alignment. */
static inline cJSON* alignment_to_json(const mm_reg1_t* r) {
    cJSON* align = cJSON_CreateObject();
    if (!r) return align;
    
    cJSON_AddNumberToObject(align, "rid", r->rid);
    cJSON_AddNumberToObject(align, "score", r->score);
    cJSON_AddNumberToObject(align, "dp_score", r->p ? r->p->dp_score : 0);
    cJSON_AddNumberToObject(align, "qs", r->qs);
    cJSON_AddNumberToObject(align, "qe", r->qe);
    cJSON_AddNumberToObject(align, "rs", r->rs);
    cJSON_AddNumberToObject(align, "re", r->re);
    cJSON_AddNumberToObject(align, "mapq", r->mapq);
    cJSON_AddNumberToObject(align, "rev", r->rev);
    cJSON_AddNumberToObject(align, "n_cigar_ops", r->p ? r->p->n_cigar : 0);
    
    if (r->p && r->p->n_cigar > 0) {
        size_t cigar_size = r->p->n_cigar * 16;
        char* cigar_str = (char*)malloc(cigar_size);
        cigar_str[0] = '\0';
        
        static const char ops[] = "MIDNSHP=X";
        size_t pos = 0;
        for (uint32_t i = 0; i < r->p->n_cigar; i++) {
            int op = r->p->cigar[i] & 0xf;
            int len = r->p->cigar[i] >> 4;
            pos += snprintf(cigar_str + pos, cigar_size - pos, "%d%c", len, ops[op]);
        }
        cJSON_AddStringToObject(align, "cigar", cigar_str);
        free(cigar_str);
    }
    return align;
}

/* ============================================================================
 * Resource Management Context (RAII)
 * ============================================================================ */

/** Context for managing minimap2 resources with automatic cleanup. */
struct mm2_context {
    mm_idx_t* mi;
    mm_bseq1_t* seqs;
    int n_seqs;
    mm_tbuf_t* tbuf;
    mm_mapopt_t opt;
    cJSON* input_json;
    cJSON* output_json;
    
    mm2_context() : mi(NULL), seqs(NULL), n_seqs(0), tbuf(NULL), 
                    input_json(NULL), output_json(NULL) {
        mm_mapopt_init(&opt);
    }
    
    ~mm2_context() { cleanup(); }
    
    // No copy
    mm2_context(const mm2_context&) = delete;
    mm2_context& operator=(const mm2_context&) = delete;
    
    void cleanup() {
        if (tbuf) { mm_tbuf_destroy(tbuf); tbuf = NULL; }
        if (seqs) { free_queries(seqs, n_seqs); seqs = NULL; n_seqs = 0; }
        if (mi) { mm_idx_destroy(mi); mi = NULL; }
        if (input_json) { cJSON_Delete(input_json); input_json = NULL; }
        if (output_json) { cJSON_Delete(output_json); output_json = NULL; }
    }
    
    bool init(const char* ref_path, const char* query_path, int k, int w) {
        mm_idxopt_t iopt;
        mm_idxopt_init(&iopt);
        iopt.k = k;
        iopt.w = w;
        
        mi = load_index(ref_path, &iopt);
        if (!mi) return false;
        
        mm_mapopt_update(&opt, mi);
        mm_idx_index_name(mi);
        
        seqs = load_queries(query_path, &n_seqs);
        if (!seqs) return false;
        
        tbuf = mm_tbuf_init();
        return true;
    }
    
    bool load_input(const char* path) {
        input_json = json_read_file(path);
        return input_json != NULL;
    }
    
    void create_output(const char* name, const char* desc, 
                       const char* ref_path, const char* query_path, int k, int w) {
        output_json = create_output_json(name, desc, ref_path, query_path, k, w);
    }
    
    int write_output(const char* path) {
        return json_write_file(path, output_json);
    }
    
    cJSON* get_input_queries() {
        return input_json ? cJSON_GetObjectItem(input_json, "queries") : NULL;
    }
};

#endif /* CLI_COMMON_H */
