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

extern "C" {
#include "chain_read.h"
#include "align_priv.h"
}

// ============================================================================
// chain_read_t helpers (from chain_priv.h)
// ============================================================================

/** Initialize a chain_read_t structure from a mm_bseq1_t sequence. */
static void init_chain_read(chain_read_t* read, const mm_bseq1_t* seq, void* km) {
    memset(read, 0, sizeof(*read));
    if (seq) {
        strncpy(read->seq.name, seq->name ? seq->name : "", sizeof(read->seq.name) - 1);
        read->seq.len = seq->l_seq;
        read->n_seg = 1;
        read->qlens = (int*)malloc(sizeof(int));
        read->qseqs = (const char**)malloc(sizeof(char*));
        if (read->qlens && read->qseqs) {
            read->qlens[0] = seq->l_seq;
            read->qseqs[0] = seq->seq;
        }
    }
}

/** Free resources in a chain_read_t (but not the struct itself). */
static void free_chain_read(chain_read_t* read) {
    if (read) {
        free(read->qlens);
        free((void*)read->qseqs);
        read->qlens = NULL;
        read->qseqs = NULL;
    }
}

/** Add chains array to query item from chain_read_t. */
static void add_chains_to_query(cJSON* query_item, chain_read_t* read) {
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

// ============================================================================
// mm_reg1_t helpers (from align_priv.h)
// ============================================================================

/** Create JSON object for a single alignment (mm_reg1_t). */
static cJSON* alignment_to_json(const mm_reg1_t* r) {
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

// ============================================================================
// Main
// ============================================================================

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
    
    // Validate parameters
    if (k <= 0 || k > 28) {
        fprintf(stderr, "Error: k must be between 1 and 28\n");
        return 1;
    }
    if (w <= 0) {
        fprintf(stderr, "Error: w must be positive\n");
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
        KallocGuard km;
        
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
            
            mm_map_align(ctx.mi, &ctx.opt, &read, &regs, &n_regs, NULL, km);
            
            for (int j = 0; j < n_regs; j++) {
                cJSON_AddItemToArray(alignments_arr, alignment_to_json(&regs[j]));
                if (regs[j].p) free(regs[j].p);
            }
            free(regs);
        }
        
        cJSON_AddItemToObject(query_item, "alignments", alignments_arr);
        cJSON_AddItemToArray(queries_arr, query_item);
        
        free_chain_read(&read);
    }
    
    cJSON_AddItemToObject(ctx.output_json, "queries", queries_arr);
    
    if (ctx.write_output(output_path) != 0) {
        fprintf(stderr, "Error: Failed to write output file\n");
        return 1;
    }
    
    fprintf(stderr, "Alignment complete. Processed %d queries.\n", ctx.n_seqs);
    return 0;
}
