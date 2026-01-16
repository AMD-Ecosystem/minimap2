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
#include "cli_common.h"

static void print_usage(const char* prog) {
    fprintf(stderr, "Usage: %s [options] <reference.fa> <query.fa> -o <output.json>\n\n", prog);
    fprintf(stderr, "Options:\n");
    fprintf(stderr, "  -k INT    K-mer size (default: 15)\n");
    fprintf(stderr, "  -w INT    Minimizer window size (default: 10)\n");
    fprintf(stderr, "  -o FILE   Output JSON file (required)\n");
    fprintf(stderr, "  -h        Show help\n");
}

int main(int argc, char* argv[]) {
    int k = 15, w = 10;
    const char* output_path = NULL;
    
    int c;
    while ((c = getopt(argc, argv, "k:w:o:h")) != -1) {
        switch (c) {
            case 'k': k = atoi(optarg); break;
            case 'w': w = atoi(optarg); break;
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
    
    // Initialize context (handles cleanup automatically)
    mm2_context ctx;
    if (!ctx.init(ref_path, query_path, k, w)) return 1;
    
    // Create output JSON
    ctx.create_output("seed_output", "Minimap2 seeding stage output",
                      ref_path, query_path, k, w);
    
    cJSON* queries_arr = cJSON_CreateArray();
    
    // Process each query
    for (int i = 0; i < ctx.n_seqs; i++) {
        void* km = km_init();
        
        chain_read_t read;
        init_chain_read(&read, &ctx.seqs[i], km);
        
        // Run seeding
        mm_map_seed(ctx.mi, &ctx.opt, &read, ctx.tbuf, km);
        
        // Create query JSON
        cJSON* query_item = create_query_item(ctx.seqs[i].name, ctx.seqs[i].l_seq);
        add_seeds_to_query(query_item, read.a, read.n);
        cJSON_AddItemToArray(queries_arr, query_item);
        
        km_destroy(km);
    }
    
    cJSON_AddItemToObject(ctx.output_json, "queries", queries_arr);
    
    if (ctx.write_output(output_path) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        return 1;
    }
    
    fprintf(stderr, "Seeding complete. Processed %d queries.\n", ctx.n_seqs);
    return 0;
}
