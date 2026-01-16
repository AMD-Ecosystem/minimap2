/**
 * Common utilities for minimap2 stage CLI tools.
 * 
 * Provides shared functionality for:
 * - JSON input/output using cJSON
 * - Index loading
 * - Sequence reading
 * - Resource management
 */
#ifndef CLI_COMMON_H
#define CLI_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

extern "C" {
#include "minimap.h"
#include "mmpriv.h"
#include "map_priv.h"
#include "kalloc.h"
#include "bseq.h"
#include "cJSON.h"
}

// ============================================================================
// Anchor Data Extraction Helpers
// ============================================================================

static inline uint32_t get_anchor_qpos(uint64_t y) {
    return (uint32_t)(y & 0xFFFFFFFF);
}

static inline uint32_t get_anchor_qspan(uint64_t y) {
    return (uint32_t)(y >> 32);
}

static inline int32_t get_chain_score(uint64_t u) {
    return (int32_t)(u >> 32);
}

static inline int32_t get_chain_len(uint64_t u) {
    return (int32_t)(u & 0xFFFFFFFF);
}

// ============================================================================
// JSON Value Helpers
// ============================================================================

/** Get uint64_t from cJSON item (handles both string and number). */
static inline uint64_t json_get_uint64(cJSON* item) {
    if (!item) return 0;
    if (cJSON_IsString(item)) return strtoull(item->valuestring, NULL, 10);
    if (cJSON_IsNumber(item)) return (uint64_t)item->valuedouble;
    return 0;
}

/** Add uint64_t to JSON as string (preserves precision). */
static inline void json_add_uint64(cJSON* obj, const char* name, uint64_t value) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%" PRIu64, value);
    cJSON_AddStringToObject(obj, name, buf);
}

// ============================================================================
// JSON Output Helpers
// ============================================================================

/** Create JSON object for a single anchor. */
static inline cJSON* anchor_to_json(uint64_t x, uint64_t y) {
    cJSON* anchor = cJSON_CreateObject();
    json_add_uint64(anchor, "x", x);
    json_add_uint64(anchor, "y", y);
    return anchor;
}

/** Create JSON object for a single chain. */
static inline cJSON* chain_to_json(int32_t score, int32_t length,
                                   uint32_t first_qpos, uint32_t first_tpos,
                                   uint32_t last_qpos, uint32_t last_tpos) {
    cJSON* chain = cJSON_CreateObject();
    cJSON_AddNumberToObject(chain, "score", score);
    cJSON_AddNumberToObject(chain, "length", length);
    cJSON_AddNumberToObject(chain, "first_qpos", first_qpos);
    cJSON_AddNumberToObject(chain, "first_tpos", first_tpos);
    cJSON_AddNumberToObject(chain, "last_qpos", last_qpos);
    cJSON_AddNumberToObject(chain, "last_tpos", last_tpos);
    return chain;
}

/** Create JSON object for a single alignment. */
static inline cJSON* alignment_to_json(const mm_reg1_t* r) {
    if (!r) return cJSON_CreateObject();
    
    cJSON* align = cJSON_CreateObject();
    cJSON_AddNumberToObject(align, "rid", r->rid);  // reference sequence id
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

// ============================================================================
// JSON File I/O
// ============================================================================

/** Read JSON from file. Caller must call cJSON_Delete on result. */
static inline cJSON* read_json_file(const char* path) {
    FILE* fp = fopen(path, "r");
    if (!fp) {
        fprintf(stderr, "Error: Cannot open JSON file: %s\n", path);
        return NULL;
    }
    
    fseek(fp, 0, SEEK_END);
    long size = ftell(fp);
    if (size < 0) {
        fprintf(stderr, "Error: Cannot determine file size: %s\n", path);
        fclose(fp);
        return NULL;
    }
    fseek(fp, 0, SEEK_SET);
    
    char* content = (char*)malloc(size + 1);
    if (!content) {
        fprintf(stderr, "Error: Memory allocation failed for file: %s\n", path);
        fclose(fp);
        return NULL;
    }
    
    size_t read_size = fread(content, 1, size, fp);
    content[read_size] = '\0';
    fclose(fp);
    
    if (read_size == 0 && size > 0) {
        fprintf(stderr, "Error: Failed to read file: %s\n", path);
        free(content);
        return NULL;
    }
    
    cJSON* json = cJSON_Parse(content);
    free(content);
    
    if (!json) fprintf(stderr, "Error: Failed to parse JSON file: %s\n", path);
    return json;
}

/** Write JSON to file. */
static inline int write_json_file(const char* path, cJSON* json) {
    char* str = cJSON_Print(json);
    if (!str) return -1;
    
    FILE* fp = fopen(path, "w");
    if (!fp) {
        fprintf(stderr, "Error: Cannot write to file: %s\n", path);
        free(str);
        return -1;
    }
    
    fputs(str, fp);
    fclose(fp);
    free(str);
    return 0;
}

// ============================================================================
// Index and Sequence Loading
// ============================================================================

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

// ============================================================================
// JSON Input Helpers
// ============================================================================

/** Load seeds from JSON query object. Returns number of seeds. */
static inline int64_t load_seeds_from_json(cJSON* query_json, mm128_t** anchors, void* km) {
    if (!query_json) {
        *anchors = NULL;
        return 0;
    }
    
    cJSON* seeds = cJSON_GetObjectItem(query_json, "seeds");
    if (!seeds || !cJSON_IsArray(seeds)) {
        *anchors = NULL;
        return 0;
    }
    
    int n_seeds = cJSON_GetArraySize(seeds);
    if (n_seeds == 0) {
        *anchors = NULL;
        return 0;
    }
    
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
    if (!query_json) {
        *u = NULL;
        return 0;
    }
    
    cJSON* chains = cJSON_GetObjectItem(query_json, "chains");
    if (!chains || !cJSON_IsArray(chains)) {
        *u = NULL;
        return 0;
    }
    
    int n_chains = cJSON_GetArraySize(chains);
    if (n_chains == 0) {
        *u = NULL;
        return 0;
    }
    
    *u = (uint64_t*)kmalloc(km, n_chains * sizeof(uint64_t));
    if (!*u) {
        fprintf(stderr, "Error: Memory allocation failed for chains\n");
        return 0;
    }
    
    int idx = 0;
    cJSON* chain;
    cJSON_ArrayForEach(chain, chains) {
        cJSON* score_item = cJSON_GetObjectItem(chain, "score");
        cJSON* length_item = cJSON_GetObjectItem(chain, "length");
        int32_t score = score_item ? score_item->valueint : 0;
        int32_t length = length_item ? length_item->valueint : 0;
        (*u)[idx++] = ((uint64_t)score << 32) | (uint32_t)length;
    }
    return n_chains;
}

/** Find query by name in JSON queries array. */
static inline cJSON* find_query_in_json(cJSON* queries_arr, const char* name) {
    if (!queries_arr || !name) return NULL;
    
    cJSON* q;
    cJSON_ArrayForEach(q, queries_arr) {
        cJSON* name_item = cJSON_GetObjectItem(q, "name");
        if (name_item && cJSON_IsString(name_item) && 
            strcmp(name_item->valuestring, name) == 0) {
            return q;
        }
    }
    return NULL;
}

/** Get index params (k, w) from JSON. */
static inline void get_params_from_json(cJSON* json, int* k, int* w) {
    cJSON* params = cJSON_GetObjectItem(json, "index_params");
    if (!params) return;
    
    cJSON* k_item = cJSON_GetObjectItem(params, "k");
    cJSON* w_item = cJSON_GetObjectItem(params, "w");
    if (k_item && cJSON_IsNumber(k_item)) *k = k_item->valueint;
    if (w_item && cJSON_IsNumber(w_item)) *w = w_item->valueint;
}

// ============================================================================
// chain_read_t Helpers
// ============================================================================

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

// ============================================================================
// Output JSON Structure Helpers
// ============================================================================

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

/** Create query item JSON with name and length. */
static inline cJSON* create_query_item(const char* name, int length) {
    cJSON* item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "name", name);
    cJSON_AddNumberToObject(item, "length", length);
    return item;
}

/** Add seeds array to query item from anchors. */
static inline void add_seeds_to_query(cJSON* query_item, mm128_t* anchors, int64_t n) {
    cJSON* seeds_arr = cJSON_CreateArray();
    for (int64_t j = 0; j < n; j++) {
        cJSON_AddItemToArray(seeds_arr, anchor_to_json(anchors[j].x, anchors[j].y));
    }
    cJSON_AddItemToObject(query_item, "seeds", seeds_arr);
    cJSON_AddNumberToObject(query_item, "n_seeds", (int)n);
}

/** Add chains array to query item from chain read. */
static inline void add_chains_to_query(cJSON* query_item, chain_read_t* read) {
    cJSON* chains_arr = cJSON_CreateArray();
    int64_t anchor_offset = 0;
    
    for (int j = 0; j < read->n_u; j++) {
        int32_t score = get_chain_score(read->u[j]);
        int32_t len = get_chain_len(read->u[j]);
        
        if (len > 0 && anchor_offset + len <= read->n) {
            uint32_t first_qpos = get_anchor_qpos(read->a[anchor_offset].y);
            uint32_t first_tpos = (uint32_t)(read->a[anchor_offset].x);
            uint32_t last_qpos = get_anchor_qpos(read->a[anchor_offset + len - 1].y);
            uint32_t last_tpos = (uint32_t)(read->a[anchor_offset + len - 1].x);
            
            cJSON_AddItemToArray(chains_arr, chain_to_json(score, len, 
                first_qpos, first_tpos, last_qpos, last_tpos));
        }
        anchor_offset += len;
    }
    
    cJSON_AddItemToObject(query_item, "chains", chains_arr);
    cJSON_AddNumberToObject(query_item, "n_chains", read->n_u);
}

// ============================================================================
// Resource Management Context (RAII)
// ============================================================================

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
        input_json = read_json_file(path);
        return input_json != NULL;
    }
    
    void create_output(const char* name, const char* desc, 
                       const char* ref_path, const char* query_path, int k, int w) {
        output_json = create_output_json(name, desc, ref_path, query_path, k, w);
    }
    
    int write_output(const char* path) {
        return write_json_file(path, output_json);
    }
    
    cJSON* get_input_queries() {
        return input_json ? cJSON_GetObjectItem(input_json, "queries") : NULL;
    }
};

#endif // CLI_COMMON_H
