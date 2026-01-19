/**
 * mm2_seed - Minimap2 Seeding Stage CLI
 * 
 * Performs only the seeding stage of minimap2's mapping pipeline.
 * Takes reference and query files as input, outputs JSON with seed matches.
 * 
 * Usage:
 *   mm2_seed [options] <reference.fa> <query.fa> -o <output.json>
 */

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

extern "C" {
#include "minimap.h"
#include "mm2_seed.h"
#include "index.h"
#include "kalloc.h"
#include "bseq.h"
#include "cJSON.h"
}

// Default seeding parameters from mm_mapopt_init() in options.c
// Note: mid_occ is normally computed dynamically by mm_mapopt_update()
// based on the index, but we use a reasonable default here
#define DEFAULT_SDUST_THRES 0        // opt->sdust_thres = 0 (no SDUST masking)
#define DEFAULT_MAX_MAX_OCC 4095     // opt->max_max_occ = 4095
#define DEFAULT_OCC_DIST 500         // opt->occ_dist = 500
#define DEFAULT_Q_OCC_FRAC 0.01f     // opt->q_occ_frac = 0.01f

// JSON helpers
static inline void json_add_uint64(cJSON* obj, const char* name, uint64_t value) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%" PRIu64, value);
    cJSON_AddStringToObject(obj, name, buf);
}

static inline cJSON* anchor_to_json(uint64_t x, uint64_t y) {
    cJSON* anchor = cJSON_CreateObject();
    json_add_uint64(anchor, "x", x);
    json_add_uint64(anchor, "y", y);
    return anchor;
}

// File I/O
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

// Index and sequence loading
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

static void print_usage(const char* prog) {
    fprintf(stderr, "Usage: %s [options] <reference.fa> <query.fa> -o <output.json>\n\n", prog);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -k INT    K-mer size (default: 15)\n");
    fprintf(stderr, "  -w INT    Minimizer window size (default: 10)\n");
    fprintf(stderr, "  -d INT    SDUST threshold for masking low-complexity (default: 0, disabled)\n");
    fprintf(stderr, "  -m INT    Max occurrence threshold (default: auto-computed from index)\n");
    fprintf(stderr, "  -M INT    Hard max occurrence limit (default: 4095)\n");
    fprintf(stderr, "  -D INT    Occurrence distance for selective filtering (default: 500)\n");
    fprintf(stderr, "  -o FILE   Output JSON file (required)\n");
    fprintf(stderr, "  -h        Show help\n");
}

int main(int argc, char* argv[]) {
    int k = 15, w = 10;
    int sdust_thres = DEFAULT_SDUST_THRES;
    int max_occ_override = -1;  // -1 means auto-compute from index
    int max_max_occ = DEFAULT_MAX_MAX_OCC;
    int occ_dist = DEFAULT_OCC_DIST;
    const char* output_path = NULL;
    
    int c;
    while ((c = getopt(argc, argv, "k:w:d:m:M:D:o:h")) != -1) {
        switch (c) {
            case 'k': k = atoi(optarg); break;
            case 'w': w = atoi(optarg); break;
            case 'd': sdust_thres = atoi(optarg); break;
            case 'm': max_occ_override = atoi(optarg); break;
            case 'M': max_max_occ = atoi(optarg); break;
            case 'D': occ_dist = atoi(optarg); break;
            case 'o': output_path = optarg; break;
            case 'h': print_usage(argv[0]); return 0;
            default:  print_usage(argv[0]); return 1;
        }
    }
    
    if (optind + 2 > argc || !output_path) {
        fprintf(stderr, "Error: Missing required arguments\n");
        print_usage(argv[0]);
        return 1;
    }
    
    const char* ref_path = argv[optind];
    const char* query_path = argv[optind + 1];
    
    // Load index
    mm_idxopt_t iopt;
    mm_idxopt_init(&iopt);
    iopt.k = k;
    iopt.w = w;
    
    mm_idx_t* mi = load_index(ref_path, &iopt);
    if (!mi) return 1;
    
    // Compute mid_occ dynamically like mm_mapopt_update() does, unless overridden
    int mid_occ;
    if (max_occ_override > 0) {
        mid_occ = max_occ_override;  // User-specified value
    } else {
        // mid_occ = max(10, min(1000000, mm_idx_cal_max_occ(mi, 2e-4f)))
        mid_occ = mm_idx_cal_max_occ(mi, 2e-4f);  // mid_occ_frac = 2e-4
        if (mid_occ < 10) mid_occ = 10;               // min_mid_occ = 10
        if (mid_occ > 1000000) mid_occ = 1000000;     // max_mid_occ = 1000000
    }
    
    // Load queries
    int n_seqs = 0;
    mm_bseq1_t* seqs = load_queries(query_path, &n_seqs);
    if (!seqs) {
        mm_idx_destroy(mi);
        return 1;
    }
    
    // Create output JSON
    cJSON* output_json = cJSON_CreateObject();
    cJSON_AddStringToObject(output_json, "name", "seed_output");
    cJSON_AddStringToObject(output_json, "description", "Minimap2 seeding stage output");
    
    cJSON* ref_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(ref_obj, "file", ref_path);
    cJSON_AddItemToObject(output_json, "reference", ref_obj);
    
    cJSON* query_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(query_obj, "file", query_path);
    cJSON_AddItemToObject(output_json, "query", query_obj);
    
    cJSON* params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "k", k);
    cJSON_AddNumberToObject(params, "w", w);
    cJSON_AddNumberToObject(params, "sdust_thres", sdust_thres);
    cJSON_AddNumberToObject(params, "mid_occ", mid_occ);
    cJSON_AddNumberToObject(params, "max_max_occ", max_max_occ);
    cJSON_AddNumberToObject(params, "occ_dist", occ_dist);
    cJSON_AddItemToObject(output_json, "index_params", params);
    
    cJSON* queries_arr = cJSON_CreateArray();
    
    // Process each query using seed library directly
    for (int i = 0; i < n_seqs; i++) {
        void* km = km_init();
        
        // Setup query parameters
        int qlens[1] = { seqs[i].l_seq };
        const char* qseqs[1] = { seqs[i].seq };
        
        // Call seed library directly using parameters matching mm_mapopt_init()
        int64_t n_a = 0;
        int rep_len = 0;
        int n_mini_pos = 0;
        uint64_t* mini_pos = NULL;
        
        mm128_t* anchors = mm_seed_query(km, mi, 1, qlens, qseqs,
                                         seqs[i].name, 
                                         0,  // flag: no special flags
                                         sdust_thres,
                                         mid_occ,
                                         max_max_occ,
                                         occ_dist,
                                         DEFAULT_Q_OCC_FRAC,
                                         &n_a, &rep_len,
                                         &n_mini_pos, &mini_pos);
        
        // Create query JSON
        cJSON* query_item = cJSON_CreateObject();
        cJSON_AddStringToObject(query_item, "name", seqs[i].name);
        cJSON_AddNumberToObject(query_item, "length", seqs[i].l_seq);
        
        // Add seeds array
        cJSON* seeds_arr = cJSON_CreateArray();
        for (int64_t j = 0; j < n_a; j++) {
            cJSON_AddItemToArray(seeds_arr, anchor_to_json(anchors[j].x, anchors[j].y));
        }
        cJSON_AddItemToObject(query_item, "seeds", seeds_arr);
        cJSON_AddNumberToObject(query_item, "n_seeds", (int)n_a);
        
        cJSON_AddItemToArray(queries_arr, query_item);
        
        // Cleanup
        if (anchors) kfree(km, anchors);
        if (mini_pos) kfree(km, mini_pos);
        km_destroy(km);
    }
    
    cJSON_AddItemToObject(output_json, "queries", queries_arr);
    
    if (write_json_file(output_path, output_json) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        cJSON_Delete(output_json);
        free_queries(seqs, n_seqs);
        mm_idx_destroy(mi);
        return 1;
    }
    
    fprintf(stderr, "Seeding complete. Processed %d queries.\n", n_seqs);
    
    // Cleanup
    cJSON_Delete(output_json);
    free_queries(seqs, n_seqs);
    mm_idx_destroy(mi);
    
    return 0;
}
