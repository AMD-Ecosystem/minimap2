/**
 * @file mm2_align.cpp
 * @brief Minimap2 Alignment Stage CLI
 * 
 * Performs the alignment stage of minimap2's mapping pipeline.
 * Takes reference, query files, and chains JSON as input.
 * Outputs JSON with seeds, chains, and alignments.
 * 
 * Usage:
 *   mm2_align [options] <reference.fa> <query.fa> -c <chains.json> -o <output.json>
 */

#include <getopt.h>
#include "cli_common.h"

static void print_usage(const char* prog) {
    fprintf(stderr, "Usage: %s [options] <reference.fa> <query.fa> -c <chains.json> -o <output.json>\n\n", prog);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -k INT    K-mer size (default: 15)\n");
    fprintf(stderr, "  -w INT    Minimizer window size (default: 10)\n");
    fprintf(stderr, "  -c FILE   Input chains JSON file (required)\n");
    fprintf(stderr, "  -o FILE   Output JSON file (required)\n");
    fprintf(stderr, "  -h        Show help\n");
}

int main(int argc, char* argv[]) {
    int k = 15, w = 10;
    const char* chains_path = NULL;
    const char* output_path = NULL;
    
    int c;
    while ((c = getopt(argc, argv, "k:w:c:o:h")) != -1) {
        switch (c) {
            case 'k': k = atoi(optarg); break;
            case 'w': w = atoi(optarg); break;
            case 'c': chains_path = optarg; break;
            case 'o': output_path = optarg; break;
            case 'h': print_usage(argv[0]); return 0;
            default:  print_usage(argv[0]); return 1;
        }
    }
    
    if (optind + 2 > argc || !chains_path || !output_path) {
        fprintf(stderr, "Error: Missing required arguments\n");
        print_usage(argv[0]);
        return 1;
    }
    
    const char* ref_path = argv[optind];
    const char* query_path = argv[optind + 1];
    
    // Initialize context
    mm2_context ctx;
    
    // Load chains JSON first to get params
    if (!ctx.load_input(chains_path)) return 1;
    get_params_from_json(ctx.input_json, &k, &w);
    
    if (!ctx.init(ref_path, query_path, k, w)) return 1;
    ctx.opt.flag |= MM_F_CIGAR;  // Enable CIGAR output
    
    // Create output JSON
    ctx.create_output("align_output", "Minimap2 alignment stage output",
                      ref_path, query_path, k, w);
    
    cJSON* queries_arr = cJSON_CreateArray();
    cJSON* input_queries = ctx.get_input_queries();
    
    // Process each query
    for (int i = 0; i < ctx.n_seqs; i++) {
        void* km = km_init();
        
        chain_read_t read;
        init_chain_read(&read, &ctx.seqs[i], km);
        
        // Load seeds and chains from input JSON
        cJSON* chain_query = json_find_query(input_queries, ctx.seqs[i].name);
        if (chain_query) {
            read.n = load_seeds_from_json(chain_query, &read.a, km);
            read.n_u = load_chains_from_json(chain_query, &read.u, km);
            read.frag_gap = 1000;
        }
        
        // Create query JSON with seeds and chains
        cJSON* query_item = cJSON_CreateObject();
        cJSON_AddStringToObject(query_item, "name", ctx.seqs[i].name);
        cJSON_AddNumberToObject(query_item, "length", ctx.seqs[i].l_seq);
        
        add_seeds_to_query(query_item, read.a, read.n);
        add_chains_to_query(query_item, &read);
        
        // Run alignment if we have chains
        cJSON* alignments_arr = cJSON_CreateArray();
        
        if (read.n > 0 && read.n_u > 0) {
            mm_reg1_t* regs = NULL;
            int n_regs = 0;
            
            mm_map_align(ctx.mi, &ctx.opt, &read, &regs, &n_regs, ctx.tbuf, km);
            
            for (int j = 0; j < n_regs; j++) {
                cJSON_AddItemToArray(alignments_arr, alignment_to_json(&regs[j]));
                if (regs[j].p) free(regs[j].p);
            }
            free(regs);
        }
        
        cJSON_AddItemToObject(query_item, "alignments", alignments_arr);
        cJSON_AddItemToArray(queries_arr, query_item);
        
        km_destroy(km);
    }
    
    cJSON_AddItemToObject(ctx.output_json, "queries", queries_arr);
    
    if (ctx.write_output(output_path) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        return 1;
    }
    
    fprintf(stderr, "Alignment complete. Processed %d queries.\n", ctx.n_seqs);
    return 0;
}
