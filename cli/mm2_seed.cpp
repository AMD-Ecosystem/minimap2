/**
 * @file mm2_seed.cpp
 * @brief Minimap2 Seeding Stage CLI
 * 
 * Performs only the seeding stage of minimap2's mapping pipeline.
 * Takes reference and query files as input, outputs JSON with seed matches.
 * 
 * Usage:
 *   mm2_seed [options] <reference.fa> <query.fa> -o <output.json>
 */

#include <getopt.h>
#include "cli_common.h"

extern "C" {
#include "mm2_seed.h"
#include "index.h"
}

/* Default seeding parameters from mm_mapopt_init() in options.c */
#define DEFAULT_SDUST_THRES 0        /* opt->sdust_thres = 0 (no SDUST masking) */
#define DEFAULT_MAX_MAX_OCC 4095     /* opt->max_max_occ = 4095 */
#define DEFAULT_OCC_DIST 500         /* opt->occ_dist = 500 */
#define DEFAULT_Q_OCC_FRAC 0.01f     /* opt->q_occ_frac = 0.01f */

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
        mid_occ = max_occ_override;
    } else {
        mid_occ = mm_idx_cal_max_occ(mi, 2e-4f);
        if (mid_occ < 10) mid_occ = 10;
        if (mid_occ > 1000000) mid_occ = 1000000;
    }
    
    // Load queries
    int n_seqs = 0;
    mm_bseq1_t* seqs = load_queries(query_path, &n_seqs);
    if (!seqs) {
        mm_idx_destroy(mi);
        return 1;
    }
    
    // Create output JSON using helper
    cJSON* output_json = create_output_json("seed_output", "Minimap2 seeding stage output",
                                            ref_path, query_path, k, w);
    
    // Add additional seeding params
    cJSON* params = cJSON_GetObjectItem(output_json, "index_params");
    cJSON_AddNumberToObject(params, "sdust_thres", sdust_thres);
    cJSON_AddNumberToObject(params, "mid_occ", mid_occ);
    cJSON_AddNumberToObject(params, "max_max_occ", max_max_occ);
    cJSON_AddNumberToObject(params, "occ_dist", occ_dist);
    
    cJSON* queries_arr = cJSON_CreateArray();
    
    // Process each query using seed library directly
    for (int i = 0; i < n_seqs; i++) {
        KallocGuard km;
        
        // Setup query parameters
        int qlens[1] = { seqs[i].l_seq };
        const char* qseqs[1] = { seqs[i].seq };
        
        // Call seed library directly using parameters matching mm_mapopt_init()
        int64_t n_a = 0;
        int rep_len = 0;
        int n_mini_pos = 0;
        uint64_t* mini_pos = NULL;
        
        mm128_t* anchors = mm_seed_query(km.get(), mi, 1, qlens, qseqs,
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
            cJSON_AddItemToArray(seeds_arr, json_anchor(anchors[j].x, anchors[j].y));
        }
        cJSON_AddItemToObject(query_item, "seeds", seeds_arr);
        cJSON_AddNumberToObject(query_item, "n_seeds", (int)n_a);
        
        cJSON_AddItemToArray(queries_arr, query_item);
        
        // kfree before km goes out of scope (kalloc memory freed with km)
        if (anchors) kfree(km.get(), anchors);
        if (mini_pos) kfree(km.get(), mini_pos);
        // km automatically destroyed at end of loop iteration
    }
    
    cJSON_AddItemToObject(output_json, "queries", queries_arr);
    
    if (json_write_file(output_path, output_json) != 0) {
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
