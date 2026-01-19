/**
 * @file mm2_chain.cpp
 * @brief Minimap2 Chaining Stage CLI (Standalone)
 *
 * Performs the chaining stage of minimap2's mapping pipeline.
 * Uses only the mm2_chain library - no full minimap2 dependency.
 *
 * Input:  JSON file from mm2_seed (or compatible format)
 * Output: JSON file with chains for use by mm2_align
 *
 * Usage:
 *   mm2_chain [options] -s <seeds.json> -o <output.json>
 *
 * Example:
 *   mm2_seed -k 15 -w 10 ref.fa query.fa -o seeds.json
 *   mm2_chain -s seeds.json -o chains.json
 */

#include <getopt.h>

extern "C" {
#include "mm2_chain.h"
#include "kalloc.h"
}

#include "cli_json.h"

/* RAII wrapper for kalloc memory pool (standalone version for mm2_chain) */
class KallocGuard {
    void* km_;
public:
    KallocGuard() : km_(km_init()) {}
    ~KallocGuard() { if (km_) km_destroy(km_); }
    KallocGuard(const KallocGuard&) = delete;
    KallocGuard& operator=(const KallocGuard&) = delete;
    void* get() const { return km_; }
    operator void*() const { return km_; }
};

// ============================================================================
// Seed Loading
// ============================================================================

/** Load seeds from JSON query object. Returns number of seeds. */
static int64_t load_seeds_from_json(cJSON* query_json, mm128_t** anchors, void* km) {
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

// ============================================================================
// Output JSON Creation
// ============================================================================

static cJSON* create_output_json(cJSON* input_json, const mm_chain_opt_t* opt) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", "chain_output");
    cJSON_AddStringToObject(root, "description", "Minimap2 chaining stage output (standalone)");
    
    /* Copy reference and query info from input */
    cJSON* ref = cJSON_GetObjectItem(input_json, "reference");
    if (ref) cJSON_AddItemToObject(root, "reference", cJSON_Duplicate(ref, 1));
    
    cJSON* query = cJSON_GetObjectItem(input_json, "query");
    if (query) cJSON_AddItemToObject(root, "query", cJSON_Duplicate(query, 1));
    
    /* Add chaining parameters */
    cJSON* params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "k", opt->k);
    cJSON_AddNumberToObject(params, "max_gap", opt->max_gap);
    cJSON_AddNumberToObject(params, "bw", opt->bw);
    cJSON_AddNumberToObject(params, "min_cnt", opt->min_cnt);
    cJSON_AddNumberToObject(params, "min_chain_score", opt->min_chain_score);
    cJSON_AddStringToObject(params, "algorithm", 
        opt->algorithm == MM_CHAIN_ALG_RMQ ? "rmq" : "dp");
    cJSON_AddItemToObject(root, "chain_params", params);
    
    /* Copy index_params if present */
    cJSON* idx_params = cJSON_GetObjectItem(input_json, "index_params");
    if (idx_params) cJSON_AddItemToObject(root, "index_params", cJSON_Duplicate(idx_params, 1));
    
    return root;
}

static void add_seeds_to_query(cJSON* query_item, mm128_t* anchors, int64_t n) {
    cJSON* seeds_arr = cJSON_CreateArray();
    for (int64_t j = 0; j < n; j++) {
        cJSON_AddItemToArray(seeds_arr, json_anchor(anchors[j].x, anchors[j].y));
    }
    cJSON_AddItemToObject(query_item, "seeds", seeds_arr);
    cJSON_AddNumberToObject(query_item, "n_seeds", (int)n);
}

static void add_chains_to_query(cJSON* query_item, const mm_chain_result_t* result) {
    cJSON* chains_arr = cJSON_CreateArray();
    int64_t anchor_offset = 0;
    
    for (int j = 0; j < result->n_chains; j++) {
        int32_t score = MM_CHAIN_SCORE(result->u[j]);
        int32_t len = MM_CHAIN_COUNT(result->u[j]);
        
        if (len > 0 && anchor_offset + len <= result->n_anchors) {
            uint32_t first_qpos = (uint32_t)(result->a[anchor_offset].y & 0xFFFFFFFF);
            uint32_t first_tpos = (uint32_t)(result->a[anchor_offset].x);
            int64_t last_idx = anchor_offset + len - 1;
            uint32_t last_qpos = (uint32_t)(result->a[last_idx].y & 0xFFFFFFFF);
            uint32_t last_tpos = (uint32_t)(result->a[last_idx].x);
            
            cJSON_AddItemToArray(chains_arr, json_chain(score, len, 
                first_qpos, first_tpos, last_qpos, last_tpos));
        }
        anchor_offset += len;
    }
    
    cJSON_AddItemToObject(query_item, "chains", chains_arr);
    cJSON_AddNumberToObject(query_item, "n_chains", result->n_chains);
}

// ============================================================================
// Main
// ============================================================================

static void print_usage(const char* prog) {
    fprintf(stderr, "\nUsage: %s [options] -s <seeds.json> -o <output.json>\n", prog);
    fprintf(stderr, "\nChains seed anchors from mm2_seed output.\n");
    fprintf(stderr, "\nRequired arguments:\n");
    fprintf(stderr, "  -s FILE   Input seeds JSON file (from mm2_seed)\n");
    fprintf(stderr, "  -o FILE   Output chains JSON file\n");
    fprintf(stderr, "\nChaining options:\n");
    fprintf(stderr, "  -k INT    K-mer size for penalty calc [from input or 15]\n");
    fprintf(stderr, "  -g INT    Maximum gap in reference/query [5000]\n");
    fprintf(stderr, "  -b INT    Bandwidth for DP chaining [500]\n");
    fprintf(stderr, "  -n INT    Minimum anchor count per chain [3]\n");
    fprintf(stderr, "  -c INT    Minimum chain score [40]\n");
    fprintf(stderr, "  -r        Use RMQ algorithm (faster for ultra-long reads)\n");
    fprintf(stderr, "\nOther options:\n");
    fprintf(stderr, "  -h        Show this help message\n");
    fprintf(stderr, "\nExample:\n");
    fprintf(stderr, "  mm2_seed -k 15 -w 10 ref.fa query.fa -o seeds.json\n");
    fprintf(stderr, "  %s -s seeds.json -o chains.json\n\n", prog);
}

int main(int argc, char* argv[]) {
    mm_chain_opt_t opt;
    mm_chain_opt_init(&opt);
    
    const char* seeds_path = NULL;
    const char* output_path = NULL;
    int k_override = -1;
    
    int c;
    while ((c = getopt(argc, argv, "k:g:b:n:c:rs:o:h")) != -1) {
        switch (c) {
            case 'k':
                k_override = atoi(optarg);
                if (k_override <= 0 || k_override > 28) {
                    fprintf(stderr, "Error: k must be between 1 and 28\n");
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
            case 'b':
                opt.bw = atoi(optarg);
                if (opt.bw <= 0) {
                    fprintf(stderr, "Error: bandwidth must be positive\n");
                    return 1;
                }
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
            case 'r': opt.algorithm = MM_CHAIN_ALG_RMQ; break;
            case 's': seeds_path = optarg; break;
            case 'o': output_path = optarg; break;
            case 'h': print_usage(argv[0]); return 0;
            default:  print_usage(argv[0]); return 1;
        }
    }
    
    if (!seeds_path || !output_path) {
        fprintf(stderr, "Error: Missing required arguments (-s and -o)\n");
        print_usage(argv[0]);
        return 1;
    }
    
    /* Load input JSON */
    JsonGuard input_json(json_read_file(seeds_path));
    if (!input_json) return 1;
    
    /* Get k from input JSON if not overridden */
    if (k_override > 0) {
        opt.k = k_override;
    } else {
        cJSON* params = cJSON_GetObjectItem(input_json, "index_params");
        if (params) {
            cJSON* k_item = cJSON_GetObjectItem(params, "k");
            if (k_item && cJSON_IsNumber(k_item)) {
                opt.k = k_item->valueint;
            }
        }
    }
    mm_chain_opt_update(&opt, opt.k);
    
    /* Create output JSON */
    JsonGuard output_json(create_output_json(input_json, &opt));
    cJSON* queries_arr = cJSON_CreateArray();
    
    cJSON* input_queries = cJSON_GetObjectItem(input_json, "queries");
    if (!input_queries) {
        fprintf(stderr, "Error: No queries found in input JSON\n");
        return 1;
    }
    
    int n_queries = 0;
    int n_chains_total = 0;
    
    cJSON* query_in;
    cJSON_ArrayForEach(query_in, input_queries) {
        KallocGuard km;
        
        /* Get query info */
        cJSON* name_item = cJSON_GetObjectItem(query_in, "name");
        cJSON* length_item = cJSON_GetObjectItem(query_in, "length");
        const char* qname = name_item ? name_item->valuestring : "unknown";
        int qlen = length_item ? length_item->valueint : 0;
        
        /* Load seeds */
        mm128_t* anchors = NULL;
        int64_t n_seeds = load_seeds_from_json(query_in, &anchors, km);
        
        /* Create query output item */
        cJSON* query_out = cJSON_CreateObject();
        cJSON_AddStringToObject(query_out, "name", qname);
        cJSON_AddNumberToObject(query_out, "length", qlen);
        
        /* Add seeds to output */
        if (n_seeds > 0) {
            add_seeds_to_query(query_out, anchors, n_seeds);
        }
        
        /* Run chaining */
        mm_chain_result_t result = {0};
        if (n_seeds > 0) {
            result = mm_chain_query(&opt, n_seeds, anchors, qlen, km);
            n_chains_total += result.n_chains;
        }
        
        /* Add chains to output */
        add_chains_to_query(query_out, &result);
        
        cJSON_AddItemToArray(queries_arr, query_out);
        n_queries++;
        
        /* km memory freed automatically by KallocGuard destructor */
    }
    
    cJSON_AddItemToObject(output_json, "queries", queries_arr);
    
    /* Write output */
    if (json_write_file(output_path, output_json) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        return 1;
    }
    
    fprintf(stderr, "Chaining complete. Processed %d queries, found %d chains.\n", 
            n_queries, n_chains_total);
    
    /* input_json and output_json freed automatically by JsonGuard destructors */
    return 0;
}
