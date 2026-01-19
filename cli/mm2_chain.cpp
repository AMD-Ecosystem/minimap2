/**
 * @file mm2_chain.cpp
 * @brief Minimap2 Chaining Stage CLI
 *
 * Performs the chaining stage of minimap2's mapping pipeline.
 * Uses mm_map_chain from the full pipeline for consistency.
 *
 * Input:  JSON file from mm2_seed (or compatible format) + reference index
 * Output: JSON file with chains for use by mm2_align
 *
 * Usage:
 *   mm2_chain [options] <reference.fa> -s <seeds.json> -o <output.json>
 *
 * Example:
 *   mm2_seed -k 15 -w 10 ref.fa query.fa -o seeds.json
 *   mm2_chain ref.fa -s seeds.json -o chains.json
 */

#include <getopt.h>
#include "cli_common.h"

extern "C" {
#include "map_priv.h"
#include "chain_read.h"
}

// ============================================================================
// chain_read_t helpers
// ============================================================================

/** Initialize a chain_read_t structure with basic info. */
static void init_chain_read_basic(chain_read_t* read) {
    memset(read, 0, sizeof(*read));
}

// ============================================================================
// Output JSON Creation
// ============================================================================

static cJSON* create_chain_output_json(cJSON* input_json, const mm_mapopt_t* opt, const mm_idx_t* mi) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", "chain_output");
    cJSON_AddStringToObject(root, "description", "Minimap2 chaining stage output");
    
    /* Copy reference and query info from input */
    cJSON* ref = cJSON_GetObjectItem(input_json, "reference");
    if (ref) cJSON_AddItemToObject(root, "reference", cJSON_Duplicate(ref, 1));
    
    cJSON* query = cJSON_GetObjectItem(input_json, "query");
    if (query) cJSON_AddItemToObject(root, "query", cJSON_Duplicate(query, 1));
    
    /* Add chaining parameters */
    cJSON* params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "k", mi->k);
    cJSON_AddNumberToObject(params, "max_gap", opt->max_gap);
    cJSON_AddNumberToObject(params, "bw", opt->bw);
    cJSON_AddNumberToObject(params, "min_cnt", opt->min_cnt);
    cJSON_AddNumberToObject(params, "min_chain_score", opt->min_chain_score);
    cJSON_AddStringToObject(params, "algorithm", 
        (opt->flag & MM_F_RMQ) ? "rmq" : "dp");
    cJSON_AddItemToObject(root, "chain_params", params);
    
    /* Copy index_params if present */
    cJSON* idx_params = cJSON_GetObjectItem(input_json, "index_params");
    if (idx_params) cJSON_AddItemToObject(root, "index_params", cJSON_Duplicate(idx_params, 1));
    
    return root;
}

/** Add chains to query item from chain_read_t. */
static void add_chains_to_query_from_read(cJSON* query_item, const chain_read_t* read) {
    cJSON* chains_arr = cJSON_CreateArray();
    int64_t anchor_offset = 0;
    
    for (int j = 0; j < read->n_u; j++) {
        int32_t score = (int32_t)(read->u[j] >> 32);
        int32_t len = (int32_t)(read->u[j] & 0xFFFFFFFF);
        
        if (len > 0) {
            uint32_t first_qpos = (uint32_t)(read->a[anchor_offset].y & 0xFFFFFFFF);
            uint32_t first_tpos = (uint32_t)(read->a[anchor_offset].x);
            int64_t last_idx = anchor_offset + len - 1;
            uint32_t last_qpos = (uint32_t)(read->a[last_idx].y & 0xFFFFFFFF);
            uint32_t last_tpos = (uint32_t)(read->a[last_idx].x);
            
            cJSON_AddItemToArray(chains_arr, json_chain(score, len, 
                first_qpos, first_tpos, last_qpos, last_tpos));
        }
        anchor_offset += len;
    }
    
    cJSON_AddItemToObject(query_item, "chains", chains_arr);
    cJSON_AddNumberToObject(query_item, "n_chains", read->n_u);
    cJSON_AddNumberToObject(query_item, "frag_gap", read->frag_gap);
    cJSON_AddNumberToObject(query_item, "rep_len", read->rep_len);
}

// ============================================================================
// Main
// ============================================================================

static void print_usage(const char* prog) {
    fprintf(stderr, "\nUsage: %s [options] <reference.fa> -s <seeds.json> -o <output.json>\n", prog);
    fprintf(stderr, "\nChains seed anchors from mm2_seed output using mm_map_chain.\n");
    fprintf(stderr, "\nRequired arguments:\n");
    fprintf(stderr, "  <reference.fa>  Reference FASTA file (for index parameters)\n");
    fprintf(stderr, "  -s FILE         Input seeds JSON file (from mm2_seed)\n");
    fprintf(stderr, "  -o FILE         Output chains JSON file\n");
    fprintf(stderr, "\nChaining options:\n");
    fprintf(stderr, "  -k INT    K-mer size [from input or 15]\n");
    fprintf(stderr, "  -w INT    Minimizer window size [from input or 10]\n");
    fprintf(stderr, "  -g INT    Maximum gap in reference/query [5000]\n");
    fprintf(stderr, "  -G INT    Maximum gap on reference (overrides -g) [0=use -g]\n");
    fprintf(stderr, "  -b INT    Bandwidth for DP chaining [500]\n");
    fprintf(stderr, "  -B INT    Long-join bandwidth (for ultra-long reads) [0=disabled]\n");
    fprintf(stderr, "  -n INT    Minimum anchor count per chain [3]\n");
    fprintf(stderr, "  -c INT    Minimum chain score [40]\n");
    fprintf(stderr, "  -r        Use RMQ algorithm (faster for ultra-long reads)\n");
    fprintf(stderr, "\nOther options:\n");
    fprintf(stderr, "  -h        Show this help message\n");
    fprintf(stderr, "\nExample:\n");
    fprintf(stderr, "  mm2_seed -k 15 -w 10 ref.fa query.fa -o seeds.json\n");
    fprintf(stderr, "  %s ref.fa -s seeds.json -o chains.json\n\n", prog);
}

int main(int argc, char* argv[]) {
    mm_mapopt_t opt;
    mm_mapopt_init(&opt);
    
    const char* seeds_path = NULL;
    const char* output_path = NULL;
    int k_override = -1;
    int w_override = -1;
    
    int c;
    while ((c = getopt(argc, argv, "k:w:g:G:b:B:n:c:rs:o:h")) != -1) {
        switch (c) {
            case 'k':
                k_override = atoi(optarg);
                if (k_override <= 0 || k_override > 28) {
                    fprintf(stderr, "Error: k must be between 1 and 28\n");
                    return 1;
                }
                break;
            case 'w':
                w_override = atoi(optarg);
                if (w_override <= 0) {
                    fprintf(stderr, "Error: w must be positive\n");
                    return 1;
                }
                break;
            case 'g':
                opt.max_gap = atoi(optarg);
                if (opt.max_gap <= 0) {
                    fprintf(stderr, "Error: max_gap must be positive\n");
                    return 1;
                }
                break;
            case 'G':
                opt.max_gap_ref = atoi(optarg);
                break;
            case 'b':
                opt.bw = atoi(optarg);
                if (opt.bw <= 0) {
                    fprintf(stderr, "Error: bandwidth must be positive\n");
                    return 1;
                }
                break;
            case 'B':
                opt.bw_long = atoi(optarg);
                break;
            case 'n':
                opt.min_cnt = atoi(optarg);
                if (opt.min_cnt < 1) {
                    fprintf(stderr, "Error: min_cnt must be at least 1\n");
                    return 1;
                }
                break;
            case 'c':
                opt.min_chain_score = atoi(optarg);
                break;
            case 'r': opt.flag |= MM_F_RMQ; break;
            case 's': seeds_path = optarg; break;
            case 'o': output_path = optarg; break;
            case 'h': print_usage(argv[0]); return 0;
            default:  print_usage(argv[0]); return 1;
        }
    }
    
    if (optind >= argc) {
        fprintf(stderr, "Error: Missing reference file\n");
        print_usage(argv[0]);
        return 1;
    }
    
    if (!seeds_path || !output_path) {
        fprintf(stderr, "Error: Missing required arguments (-s and -o)\n");
        print_usage(argv[0]);
        return 1;
    }
    
    const char* ref_path = argv[optind];
    
    /* Load input JSON first to get index params */
    JsonGuard input_json(json_read_file(seeds_path));
    if (!input_json) return 1;
    
    /* Get k, w from input JSON if not overridden */
    int k = 15, w = 10;
    cJSON* idx_params = cJSON_GetObjectItem(input_json, "index_params");
    if (idx_params) {
        cJSON* k_item = cJSON_GetObjectItem(idx_params, "k");
        cJSON* w_item = cJSON_GetObjectItem(idx_params, "w");
        if (k_item && cJSON_IsNumber(k_item)) k = k_item->valueint;
        if (w_item && cJSON_IsNumber(w_item)) w = w_item->valueint;
    }
    if (k_override > 0) k = k_override;
    if (w_override > 0) w = w_override;
    
    /* Load index */
    mm_idxopt_t iopt;
    mm_idxopt_init(&iopt);
    iopt.k = k;
    iopt.w = w;
    
    mm_idx_t* mi = load_index(ref_path, &iopt);
    if (!mi) {
        fprintf(stderr, "Error: Failed to load index from %s\n", ref_path);
        return 1;
    }
    
    /* Create thread buffer for mm_map_chain */
    mm_tbuf_t* tbuf = mm_tbuf_init();
    if (!tbuf) {
        fprintf(stderr, "Error: Failed to create thread buffer\n");
        mm_idx_destroy(mi);
        return 1;
    }
    
    /* Create output JSON */
    JsonGuard output_json(create_chain_output_json(input_json, &opt, mi));
    cJSON* queries_arr = cJSON_CreateArray();
    
    cJSON* input_queries = cJSON_GetObjectItem(input_json, "queries");
    if (!input_queries) {
        fprintf(stderr, "Error: No queries found in input JSON\n");
        mm_tbuf_destroy(tbuf);
        mm_idx_destroy(mi);
        return 1;
    }
    
    int n_queries = 0;
    int n_chains_total = 0;
    
    cJSON* query_in;
    cJSON_ArrayForEach(query_in, input_queries) {
        void* km = mm_tbuf_get_km(tbuf);
        
        /* Get query info */
        cJSON* name_item = cJSON_GetObjectItem(query_in, "name");
        cJSON* length_item = cJSON_GetObjectItem(query_in, "length");
        const char* qname = name_item ? name_item->valuestring : "unknown";
        int qlen = length_item ? length_item->valueint : 0;
        
        /* Initialize chain_read_t */
        chain_read_t read;
        init_chain_read_basic(&read);
        read.n_seg = 1;
        read.seq.qlen_sum = qlen;
        strncpy(read.seq.name, qname, sizeof(read.seq.name) - 1);
        read.seq.name[sizeof(read.seq.name) - 1] = '\0';
        
        /* Load seeds into chain_read_t */
        read.n = load_seeds_from_json(query_in, &read.a, km);
        
        /* Create query output item */
        cJSON* query_out = cJSON_CreateObject();
        cJSON_AddStringToObject(query_out, "name", qname);
        cJSON_AddNumberToObject(query_out, "length", qlen);
        
        /* Add seeds to output */
        if (read.n > 0) {
            add_seeds_to_query(query_out, read.a, read.n);
            
            /* Run chaining using mm_map_chain */
            mm_map_chain(mi, &opt, &read, &tbuf->timers[MM_TIME_CHAIN], km);
            n_chains_total += read.n_u;
        }
        
        /* Add chains to output */
        add_chains_to_query_from_read(query_out, &read);
        
        cJSON_AddItemToArray(queries_arr, query_out);
        n_queries++;
        
        /* Free chain_read memory (allocated with km) */
        if (read.a) kfree(km, read.a);
        if (read.u) kfree(km, read.u);
        if (read.mini_pos) kfree(km, read.mini_pos);
    }
    
    cJSON_AddItemToObject(output_json, "queries", queries_arr);
    
    /* Write output */
    if (json_write_file(output_path, output_json) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        mm_tbuf_destroy(tbuf);
        mm_idx_destroy(mi);
        return 1;
    }
    
    fprintf(stderr, "Chaining complete. Processed %d queries, found %d chains.\n", 
            n_queries, n_chains_total);
    
    mm_tbuf_destroy(tbuf);
    mm_idx_destroy(mi);
    return 0;
}
