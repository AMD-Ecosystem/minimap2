// MIT License
//
// Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

/**
 * @file mm_json_dump.cpp
 * @brief JSON dump implementation for intermediate mapping data
 * 
 * JSON structure is compatible with cli/cli_json.h and cli/cli_common.h
 * for interoperability with mm2_seed, mm2_chain, mm2_align CLI tools.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cinttypes>
#include <string>
#include <sys/stat.h>
#include <cerrno>
#include <atomic>
#include <mutex>

#include "mm_json_dump.h"
#include "chain_read.h"
#include "mm_log.h"
#include "cJSON.h"

/* Global state with thread-safe access */
static std::atomic<bool> g_json_dump_enabled{false};
static std::string g_json_dump_dir = "./mm2_json_dump";
static std::mutex g_json_dump_dir_mutex;
static std::atomic<bool> g_json_dump_initialized{false};
static std::atomic<bool> g_json_dump_intermediates{false};

namespace {

/* Helper to create directory recursively */
int mkdir_p(const std::string& path) {
    std::string tmp = path;
    
    if (!tmp.empty() && tmp.back() == '/')
        tmp.pop_back();
    
    for (size_t i = 1; i < tmp.size(); i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp.c_str(), 0755) != 0 && errno != EEXIST)
                return -1;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp.c_str(), 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

/* Sanitize filename (replace problematic characters) */
std::string sanitize_filename(const char* src) {
    std::string result;
    result.reserve(256);
    
    for (const char* p = src; *p && result.size() < 255; p++) {
        char c = *p;
        if (c == '/' || c == '\\' || c == ':' || c == '*' || 
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
            result += '_';
        } else {
            result += c;
        }
    }
    return result;
}

/* Thread-safe helper to get the current output directory */
std::string get_output_dir() {
    std::lock_guard<std::mutex> lock(g_json_dump_dir_mutex);
    return g_json_dump_dir;
}

/* Helper to write JSON to file */
int write_json_file(const std::string& filepath, cJSON* json) {
    char* json_str = cJSON_Print(json);
    if (!json_str) {
        mm_log_warn("Failed to serialize JSON");
        return -1;
    }
    
    FILE* fp = fopen(filepath.c_str(), "w");
    if (!fp) {
        mm_log_warn("Failed to open file for writing: {}", filepath.c_str());
        free(json_str);
        return -1;
    }
    
    fputs(json_str, fp);
    fclose(fp);
    free(json_str);
    return 0;
}

/* Add uint64_t as string to preserve precision (matches cli_json.h json_add_uint64) */
void json_add_uint64(cJSON* obj, const char* name, uint64_t value) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%" PRIu64, value);
    cJSON_AddStringToObject(obj, name, buf);
}

/* Create JSON anchor object (matches cli_json.h json_anchor) */
cJSON* json_anchor(uint64_t x, uint64_t y) {
    cJSON* anchor = cJSON_CreateObject();
    json_add_uint64(anchor, "x", x);
    json_add_uint64(anchor, "y", y);
    return anchor;
}

/* Create JSON chain object (matches cli_json.h json_chain) */
cJSON* json_chain(int32_t score, int32_t length,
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

/* Build CIGAR string from ops array */
std::string build_cigar_string(const uint32_t* cigar, uint32_t n_cigar) {
    static constexpr char ops[] = "MIDNSHP=X";
    static constexpr int n_ops = sizeof(ops) - 1;  // Exclude null terminator
    std::string result;
    if (!cigar || n_cigar == 0) return result;
    
    result.reserve(n_cigar * 8);
    
    for (uint32_t i = 0; i < n_cigar; i++) {
        int op = cigar[i] & 0xf;
        int len = cigar[i] >> 4;
        if (op >= n_ops) op = 0;  // Safety bound - use array size
        char buf[16];
        snprintf(buf, sizeof(buf), "%d%c", len, ops[op]);
        result += buf;
    }
    return result;
}

} // anonymous namespace

extern "C" {

int mm_json_dump_init(void) {
    const char* env_enable = getenv("MM_JSON_DUMP_ENABLE");
    const char* env_dir = getenv("MM_JSON_DUMP_DIR");
    
    if (env_enable && (strcmp(env_enable, "1") == 0 || strcmp(env_enable, "true") == 0)) {
        g_json_dump_enabled.store(true, std::memory_order_release);
    }
    
    if (env_dir && strlen(env_dir) > 0) {
        std::lock_guard<std::mutex> lock(g_json_dump_dir_mutex);
        g_json_dump_dir = env_dir;
    }
    
    if (g_json_dump_enabled.load(std::memory_order_acquire)) {
        std::string base_dir;
        {
            std::lock_guard<std::mutex> lock(g_json_dump_dir_mutex);
            base_dir = g_json_dump_dir;
        }
        
        /* Create output directories with proper error checking */
        if (mkdir_p(base_dir) != 0) {
            mm_log_warn("Failed to create JSON dump directory: {}", base_dir.c_str());
            return -1;
        }
        
        if (mkdir_p(base_dir + "/seeds") != 0 ||
            mkdir_p(base_dir + "/chains") != 0 ||
            mkdir_p(base_dir + "/alignments") != 0 ||
            mkdir_p(base_dir + "/full") != 0 ||
            mkdir_p(base_dir + "/stats") != 0) {
            mm_log_warn("Failed to create JSON dump subdirectories in: {}", base_dir.c_str());
            return -1;
        }
        
        mm_log_debug("JSON dump enabled, output dir: {}", base_dir.c_str());
    }
    
    g_json_dump_initialized.store(true, std::memory_order_release);
    return 0;
}

void mm_json_dump_cleanup(void) {
    g_json_dump_initialized.store(false, std::memory_order_release);
}

int mm_json_set_output_dir(const char* dir) {
    if (!dir || strlen(dir) == 0)
        return -1;
    std::lock_guard<std::mutex> lock(g_json_dump_dir_mutex);
    g_json_dump_dir = dir;
    return 0;
}

void mm_json_set_enabled(int enable) {
    g_json_dump_enabled.store(enable != 0, std::memory_order_release);
}

int mm_json_is_enabled(void) {
    return g_json_dump_enabled.load(std::memory_order_acquire) ? 1 : 0;
}

void mm_json_set_intermediates_enabled(int enable) {
    g_json_dump_intermediates.store(enable != 0, std::memory_order_release);
}

int mm_json_intermediates_enabled(void) {
    return g_json_dump_intermediates.load(std::memory_order_acquire) ? 1 : 0;
}

/**
 * Dump seeds - CLI compatible structure
 * 
 * Structure matches mm2_seed.cpp output:
 * {
 *   "name": "read_name",
 *   "length": 12345,
 *   "n_seeds": 100,
 *   "seeds": [{"x": "123", "y": "456"}, ...],
 *   "index_params": {"k": 15, "w": 10, ...},
 *   // Extra fields for debugging:
 *   "n_seg": 1,
 *   "rep_len": 100,
 *   "n_mini_pos": 500
 * }
 */
int mm_json_dump_seeds(const char* qname, const chain_read_t* read, const mm_idx_t* mi) {
    if (!g_json_dump_enabled.load(std::memory_order_acquire) || !g_json_dump_intermediates.load(std::memory_order_acquire) || !qname || !read)
        return 0;
    
    if (!g_json_dump_initialized.load(std::memory_order_acquire))
        mm_json_dump_init();
    
    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;
    
    /* CLI-compatible fields — metadata first, then arrays (matches v224 ordering) */
    cJSON_AddStringToObject(root, "name", qname);
    cJSON_AddNumberToObject(root, "length", read->seq.qlen_sum);
    cJSON_AddNumberToObject(root, "n_seg", read->n_seg);
    cJSON_AddNumberToObject(root, "n_seeds", static_cast<double>(read->n));
    cJSON_AddNumberToObject(root, "n_mini_pos", read->n_mini_pos);
    cJSON_AddNumberToObject(root, "rep_len", read->rep_len);
    cJSON_AddNumberToObject(root, "n_minimizers", read->n_minimizers);
    
    /* Per-segment query lengths */
    if (read->qlens && read->n_seg > 0) {
        cJSON* qlens_arr = cJSON_CreateArray();
        for (int i = 0; i < read->n_seg; i++) {
            cJSON_AddItemToArray(qlens_arr, cJSON_CreateNumber(read->qlens[i]));
        }
        cJSON_AddItemToObject(root, "qlens", qlens_arr);
    }
    
    /* Sequence prefixes (first 50bp per segment, matching debug output) */
    if (read->qseqs && read->n_seg > 0) {
        cJSON* seqs_arr = cJSON_CreateArray();
        for (int i = 0; i < read->n_seg && i < 3; i++) {
            if (read->qseqs[i]) {
                char prefix[51];
                int len = read->qlens ? read->qlens[i] : 0;
                if (len < 0) len = 0;
                if (len > 50) len = 50;
                memcpy(prefix, read->qseqs[i], len);
                prefix[len] = '\0';
                cJSON_AddItemToArray(seqs_arr, cJSON_CreateString(prefix));
            }
        }
        cJSON_AddItemToObject(root, "seq_prefixes", seqs_arr);
    }
    
    /* Index parameters */
    if (mi) {
        cJSON* idx_params = cJSON_CreateObject();
        cJSON_AddNumberToObject(idx_params, "k", mi->k);
        cJSON_AddNumberToObject(idx_params, "w", mi->w);
        cJSON_AddItemToObject(root, "index_params", idx_params);
    }
    
    /* Seeds array - use string format for x,y to preserve uint64 precision */
    cJSON* seeds_arr = cJSON_CreateArray();
    if (read->a && read->n > 0) {
        for (int64_t i = 0; i < read->n; i++) {
            cJSON_AddItemToArray(seeds_arr, json_anchor(read->a[i].x, read->a[i].y));
        }
    }
    cJSON_AddItemToObject(root, "seeds", seeds_arr);

    /* Write to file */
    std::string safe_name = sanitize_filename(qname);
    std::string filepath = get_output_dir() + "/seeds/" + safe_name + ".json";
    
    int ret = write_json_file(filepath, root);
    cJSON_Delete(root);
    return ret;
}

/**
 * Dump chains - CLI compatible structure
 * 
 * Structure matches mm2_chain.cpp output:
 * {
 *   "name": "read_name",
 *   "length": 12345,
 *   "n_seeds": 100,
 *   "seeds": [{"x": "123", "y": "456"}, ...],
 *   "n_chains": 5,
 *   "chains": [{"score": 100, "length": 20, "first_qpos": ..., "first_tpos": ..., "last_qpos": ..., "last_tpos": ...}, ...],
 *   "index_params": {"k": 15, "w": 10},
 *   // Extra fields for debugging
 * }
 */
int mm_json_dump_chains(const char* qname, const chain_read_t* read, const mm_idx_t* mi) {
    if (!g_json_dump_enabled.load(std::memory_order_acquire) || !g_json_dump_intermediates.load(std::memory_order_acquire) || !qname || !read)
        return 0;
    
    if (!g_json_dump_initialized.load(std::memory_order_acquire))
        mm_json_dump_init();
    
    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;
    
    /* CLI-compatible fields — metadata first, then arrays (matches v224 ordering) */
    cJSON_AddStringToObject(root, "name", qname);
    cJSON_AddNumberToObject(root, "length", read->seq.qlen_sum);
    
    /* Calculate actual number of anchors from chain lengths 
     * (read->n may not be valid after chaining modifies the array) */
    int64_t actual_n_anchors = 0;
    if (read->u && read->n_u > 0) {
        for (int i = 0; i < read->n_u; i++) {
            actual_n_anchors += static_cast<int32_t>(read->u[i] & 0xFFFFFFFF);
        }
    }
    
    cJSON_AddNumberToObject(root, "n_seeds", static_cast<double>(actual_n_anchors));
    cJSON_AddNumberToObject(root, "n_chains", read->n_u);
    cJSON_AddNumberToObject(root, "n_seg", read->n_seg);
    cJSON_AddNumberToObject(root, "frag_gap", read->frag_gap);
    cJSON_AddNumberToObject(root, "rep_len", read->rep_len);
    cJSON_AddNumberToObject(root, "n_mini_pos", read->n_mini_pos);
    
    /* Index parameters */
    if (mi) {
        cJSON* idx_params = cJSON_CreateObject();
        cJSON_AddNumberToObject(idx_params, "k", mi->k);
        cJSON_AddNumberToObject(idx_params, "w", mi->w);
        cJSON_AddItemToObject(root, "index_params", idx_params);
    }
    
    /* Seeds array - include all seeds that are part of chains */
    cJSON* seeds_arr = cJSON_CreateArray();
    if (read->a && actual_n_anchors > 0) {
        for (int64_t i = 0; i < actual_n_anchors; i++) {
            cJSON_AddItemToArray(seeds_arr, json_anchor(read->a[i].x, read->a[i].y));
        }
    }
    cJSON_AddItemToObject(root, "seeds", seeds_arr);
    
    /* Chains array - CLI compatible format */
    cJSON* chains_arr = cJSON_CreateArray();
    int64_t anchor_offset = 0;
    
    if (read->u && read->n_u > 0 && read->a) {
        for (int i = 0; i < read->n_u; i++) {
            int32_t chain_len = static_cast<int32_t>(read->u[i] & 0xFFFFFFFF);
            int32_t chain_score = static_cast<int32_t>(read->u[i] >> 32);
            
            /* Bounds check */
            if (chain_len <= 0 || anchor_offset < 0 || anchor_offset >= actual_n_anchors) {
                anchor_offset += chain_len;
                continue;
            }
            if (anchor_offset + chain_len > actual_n_anchors) {
                chain_len = static_cast<int32_t>(actual_n_anchors - anchor_offset);
            }
            if (chain_len <= 0) {
                continue;
            }
            
            uint32_t first_qpos = static_cast<uint32_t>(read->a[anchor_offset].y & 0xFFFFFFFF);
            uint32_t first_tpos = static_cast<uint32_t>(read->a[anchor_offset].x);
            uint32_t last_qpos = static_cast<uint32_t>(read->a[anchor_offset + chain_len - 1].y & 0xFFFFFFFF);
            uint32_t last_tpos = static_cast<uint32_t>(read->a[anchor_offset + chain_len - 1].x);
            
            cJSON* chain = json_chain(chain_score, chain_len, 
                                      first_qpos, first_tpos, last_qpos, last_tpos);
            
            /* Extra chain info (beyond CLI) */
            int rev = read->a[anchor_offset].x >> 63;
            uint32_t rid = (read->a[anchor_offset].x << 1) >> 33;
            cJSON_AddNumberToObject(chain, "rev", rev);
            cJSON_AddNumberToObject(chain, "rid", rid);
            if (mi && rid < mi->n_seq) {
                cJSON_AddStringToObject(chain, "rname", mi->seq[rid].name);
            }
            
            cJSON_AddItemToArray(chains_arr, chain);
            anchor_offset += chain_len;
        }
    }
    cJSON_AddItemToObject(root, "chains", chains_arr);

    /* Write to file */
    std::string safe_name = sanitize_filename(qname);
    std::string filepath = get_output_dir() + "/chains/" + safe_name + ".json";
    
    int ret = write_json_file(filepath, root);
    cJSON_Delete(root);
    return ret;
}

/**
 * Dump alignments - CLI compatible structure
 * 
 * Structure matches mm2_align.cpp output:
 * {
 *   "name": "read_name",
 *   "length": 12345,
 *   "alignments": [{"rid": 0, "score": 100, "dp_score": 95, "qs": ..., "qe": ..., "rs": ..., "re": ..., "mapq": 60, "rev": 0, "cigar": "100M", ...}, ...],
 *   "index_params": {"k": 15, "w": 10}
 * }
 */
int mm_json_dump_alignments(const char* qname, int n_segs, int qlen_sum,
                            const int* n_regs, mm_reg1_t** regs, const mm_idx_t* mi) {
    if (!g_json_dump_enabled.load(std::memory_order_acquire) || !g_json_dump_intermediates.load(std::memory_order_acquire) || !qname || !n_regs || !regs)
        return 0;
    
    if (!g_json_dump_initialized.load(std::memory_order_acquire))
        mm_json_dump_init();
    
    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;
    
    /* CLI-compatible fields */
    cJSON_AddStringToObject(root, "name", qname);
    cJSON_AddNumberToObject(root, "length", qlen_sum);
    
    /* Count total alignments for metadata */
    int total_alignments = 0;
    for (int s = 0; s < n_segs; s++) {
        if (regs[s]) total_alignments += n_regs[s];
    }
    cJSON_AddNumberToObject(root, "n_alignments", total_alignments);
    cJSON_AddNumberToObject(root, "n_segs", n_segs);
    
    /* Index parameters */
    if (mi) {
        cJSON* idx_params = cJSON_CreateObject();
        cJSON_AddNumberToObject(idx_params, "k", mi->k);
        cJSON_AddNumberToObject(idx_params, "w", mi->w);
        cJSON_AddItemToObject(root, "index_params", idx_params);
    }
    
    /* Flat alignments array (CLI style) - combine all segments */
    cJSON* alignments_arr = cJSON_CreateArray();
    
    for (int s = 0; s < n_segs; s++) {
        if (regs[s]) {
            for (int a = 0; a < n_regs[s]; a++) {
                mm_reg1_t* r = &regs[s][a];
                cJSON* aln = cJSON_CreateObject();
                
                /* CLI-compatible fields */
                cJSON_AddNumberToObject(aln, "rid", r->rid);
                cJSON_AddNumberToObject(aln, "score", r->score);
                cJSON_AddNumberToObject(aln, "dp_score", r->p ? r->p->dp_score : 0);
                cJSON_AddNumberToObject(aln, "qs", r->qs);
                cJSON_AddNumberToObject(aln, "qe", r->qe);
                cJSON_AddNumberToObject(aln, "rs", r->rs);
                cJSON_AddNumberToObject(aln, "re", r->re);
                cJSON_AddNumberToObject(aln, "mapq", r->mapq);
                cJSON_AddNumberToObject(aln, "rev", r->rev);
                cJSON_AddNumberToObject(aln, "n_cigar_ops", r->p ? r->p->n_cigar : 0);
                
                /* CIGAR string (CLI style) */
                if (r->p && r->p->n_cigar > 0) {
                    std::string cigar_str = build_cigar_string(r->p->cigar, r->p->n_cigar);
                    cJSON_AddStringToObject(aln, "cigar", cigar_str.c_str());
                }
                
                /* Reference name */
                if (mi && r->rid >= 0 && static_cast<uint32_t>(r->rid) < mi->n_seq) {
                    cJSON_AddStringToObject(aln, "rname", mi->seq[r->rid].name);
                }
                
                /* Extra fields (beyond CLI) */
                cJSON_AddNumberToObject(aln, "seg_id", s);
                cJSON_AddNumberToObject(aln, "score0", r->score0);
                cJSON_AddNumberToObject(aln, "inv", r->inv);
                cJSON_AddNumberToObject(aln, "parent", r->parent);
                cJSON_AddNumberToObject(aln, "subsc", r->subsc);
                cJSON_AddNumberToObject(aln, "mlen", r->mlen);
                cJSON_AddNumberToObject(aln, "blen", r->blen);
                cJSON_AddNumberToObject(aln, "n_sub", r->n_sub);
                cJSON_AddNumberToObject(aln, "sam_pri", r->sam_pri);
                
                if (r->p) {
                    cJSON_AddNumberToObject(aln, "dp_max", r->p->dp_max);
                    cJSON_AddNumberToObject(aln, "dp_max2", r->p->dp_max2);
                    cJSON_AddNumberToObject(aln, "n_ambi", r->p->n_ambi);
                }
                
                cJSON_AddItemToArray(alignments_arr, aln);
            }
        }
    }
    cJSON_AddItemToObject(root, "alignments", alignments_arr);
    
    /* Write to file */
    std::string safe_name = sanitize_filename(qname);
    std::string filepath = get_output_dir() + "/alignments/" + safe_name + ".json";
    
    int ret = write_json_file(filepath, root);
    cJSON_Delete(root);
    return ret;
}

/**
 * Dump full pipeline data - combines seeds, chains, alignments
 */
int mm_json_dump_full(const char* qname, const chain_read_t* read,
                      int n_segs, const int* n_regs, mm_reg1_t** regs,
                      const mm_idx_t* mi) {
    if (!g_json_dump_enabled.load(std::memory_order_acquire) || !qname)
        return 0;
    
    if (!g_json_dump_initialized.load(std::memory_order_acquire))
        mm_json_dump_init();
    
    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;
    
    /* CLI-compatible fields */
    cJSON_AddStringToObject(root, "name", qname);
    if (read) {
        cJSON_AddNumberToObject(root, "length", read->seq.qlen_sum);
    }
    
    /* Index parameters */
    if (mi) {
        cJSON* idx_params = cJSON_CreateObject();
        cJSON_AddNumberToObject(idx_params, "k", mi->k);
        cJSON_AddNumberToObject(idx_params, "w", mi->w);
        cJSON_AddNumberToObject(idx_params, "n_seq", mi->n_seq);
        cJSON_AddItemToObject(root, "index_params", idx_params);
    }
    
    /* Seeds and Chains - calculate actual anchor count from chain lengths
     * (read->n may not be valid after chaining modifies the array) */
    if (read) {
        int64_t actual_n_anchors = 0;
        if (read->u && read->n_u > 0) {
            for (int i = 0; i < read->n_u; i++) {
                actual_n_anchors += static_cast<int32_t>(read->u[i] & 0xFFFFFFFF);
            }
        }
        
        cJSON* seeds_arr = cJSON_CreateArray();
        if (read->a && actual_n_anchors > 0) {
            for (int64_t i = 0; i < actual_n_anchors; i++) {
                cJSON_AddItemToArray(seeds_arr, json_anchor(read->a[i].x, read->a[i].y));
            }
        }
        cJSON_AddItemToObject(root, "seeds", seeds_arr);
        cJSON_AddNumberToObject(root, "n_seeds", static_cast<double>(actual_n_anchors));
        
        /* Chains */
        cJSON* chains_arr = cJSON_CreateArray();
        int64_t anchor_offset = 0;
        
        if (read->u && read->n_u > 0 && read->a) {
            for (int i = 0; i < read->n_u; i++) {
                int32_t chain_len = static_cast<int32_t>(read->u[i] & 0xFFFFFFFF);
                int32_t chain_score = static_cast<int32_t>(read->u[i] >> 32);
                
                /* Bounds check using actual_n_anchors */
                if (chain_len <= 0 || anchor_offset < 0 || anchor_offset >= actual_n_anchors) {
                    anchor_offset += chain_len;
                    continue;
                }
                if (anchor_offset + chain_len > actual_n_anchors) {
                    chain_len = static_cast<int32_t>(actual_n_anchors - anchor_offset);
                }
                if (chain_len <= 0) {
                    continue;
                }
                
                uint32_t first_qpos = static_cast<uint32_t>(read->a[anchor_offset].y);
                uint32_t first_tpos = static_cast<uint32_t>(read->a[anchor_offset].x);
                uint32_t last_qpos = static_cast<uint32_t>(read->a[anchor_offset + chain_len - 1].y);
                uint32_t last_tpos = static_cast<uint32_t>(read->a[anchor_offset + chain_len - 1].x);
                
                cJSON* chain = json_chain(chain_score, chain_len,
                                          first_qpos, first_tpos, last_qpos, last_tpos);
                
                uint32_t rid = (read->a[anchor_offset].x << 1) >> 33;
                cJSON_AddNumberToObject(chain, "rid", rid);
                if (mi && rid < mi->n_seq) {
                    cJSON_AddStringToObject(chain, "rname", mi->seq[rid].name);
                }
                
                cJSON_AddItemToArray(chains_arr, chain);
                anchor_offset += chain_len;
            }
        }
        cJSON_AddItemToObject(root, "chains", chains_arr);
        cJSON_AddNumberToObject(root, "n_chains", read->n_u);
    }
    
    /* Alignments */
    if (n_regs && regs) {
        cJSON* alignments_arr = cJSON_CreateArray();
        int total = 0;
        
        for (int s = 0; s < n_segs; s++) {
            if (regs[s]) {
                for (int a = 0; a < n_regs[s]; a++) {
                    mm_reg1_t* r = &regs[s][a];
                    cJSON* aln = cJSON_CreateObject();
                    
                    cJSON_AddNumberToObject(aln, "rid", r->rid);
                    cJSON_AddNumberToObject(aln, "score", r->score);
                    cJSON_AddNumberToObject(aln, "dp_score", r->p ? r->p->dp_score : 0);
                    cJSON_AddNumberToObject(aln, "qs", r->qs);
                    cJSON_AddNumberToObject(aln, "qe", r->qe);
                    cJSON_AddNumberToObject(aln, "rs", r->rs);
                    cJSON_AddNumberToObject(aln, "re", r->re);
                    cJSON_AddNumberToObject(aln, "mapq", r->mapq);
                    cJSON_AddNumberToObject(aln, "rev", r->rev);
                    
                    if (r->p && r->p->n_cigar > 0) {
                        std::string cigar_str = build_cigar_string(r->p->cigar, r->p->n_cigar);
                        cJSON_AddStringToObject(aln, "cigar", cigar_str.c_str());
                    }
                    
                    if (mi && r->rid >= 0 && static_cast<uint32_t>(r->rid) < mi->n_seq) {
                        cJSON_AddStringToObject(aln, "rname", mi->seq[r->rid].name);
                    }
                    
                    cJSON_AddItemToArray(alignments_arr, aln);
                    total++;
                }
            }
        }
        cJSON_AddItemToObject(root, "alignments", alignments_arr);
        cJSON_AddNumberToObject(root, "n_alignments", total);
    }
    
    /* Write to file */
    std::string safe_name = sanitize_filename(qname);
    std::string filepath = get_output_dir() + "/full/" + safe_name + ".json";
    
    int ret = write_json_file(filepath, root);
    cJSON_Delete(root);
    return ret;
}

int mm_json_dump_timer_stats(const mm_timer_stats_t* ts,
                             double wall_time,
                             double cpu_time,
                             double peak_rss_gb,
                             int n_threads) {
    if (!g_json_dump_enabled.load(std::memory_order_acquire) || !ts)
        return 0;

    if (!g_json_dump_initialized.load(std::memory_order_acquire))
        mm_json_dump_init();

    cJSON* root = cJSON_CreateObject();
    if (!root) return -1;

    const double total_sum = ts->seed_sum + ts->chain_sum + ts->align_sum;
    const double inv = n_threads > 0 ? (1.0 / (double)n_threads) : 0.0;
    const double stage_per_thread_equiv = total_sum * inv;
    const double overhead = wall_time - stage_per_thread_equiv;
    const double per_batch_thread = (ts->batch_count > 0 && n_threads > 0)
        ? (total_sum / ((double)n_threads * (double)ts->batch_count)) : 0.0;
    const double per_query = (ts->query_count > 0)
        ? (total_sum / (double)ts->query_count) : 0.0;

    cJSON_AddNumberToObject(root, "n_threads", n_threads);
    cJSON_AddNumberToObject(root, "wall_time_sec", wall_time);
    cJSON_AddNumberToObject(root, "cpu_time_sec", cpu_time);
    cJSON_AddNumberToObject(root, "peak_rss_gb", peak_rss_gb);

    json_add_uint64(root, "batch_count", ts->batch_count);
    json_add_uint64(root, "query_count", ts->query_count);

    cJSON* stages = cJSON_CreateObject();
    if (!stages) {
        cJSON_Delete(root);
        return -1;
    }

    cJSON* seed = cJSON_CreateObject();
    cJSON_AddNumberToObject(seed, "sum_sec", ts->seed_sum);
    cJSON_AddNumberToObject(seed, "total_per_thread_sec", ts->seed_sum * inv);
    cJSON_AddNumberToObject(seed, "min_thread_batch_sec", ts->seed_min);
    cJSON_AddNumberToObject(seed, "max_thread_batch_sec", ts->seed_max);
    cJSON_AddNumberToObject(seed, "avg_thread_batch_sec", ts->seed_avg);
    cJSON_AddNumberToObject(seed, "call_min_sec", ts->seed_call_min);
    cJSON_AddNumberToObject(seed, "call_max_sec", ts->seed_call_max);
    cJSON_AddNumberToObject(seed, "call_avg_sec", ts->seed_call_avg);
    json_add_uint64(seed, "call_count", ts->seed_call_count);
    cJSON_AddItemToObject(stages, "seed", seed);

    cJSON* chain = cJSON_CreateObject();
    cJSON_AddNumberToObject(chain, "sum_sec", ts->chain_sum);
    cJSON_AddNumberToObject(chain, "total_per_thread_sec", ts->chain_sum * inv);
    cJSON_AddNumberToObject(chain, "min_thread_batch_sec", ts->chain_min);
    cJSON_AddNumberToObject(chain, "max_thread_batch_sec", ts->chain_max);
    cJSON_AddNumberToObject(chain, "avg_thread_batch_sec", ts->chain_avg);
    cJSON_AddNumberToObject(chain, "call_min_sec", ts->chain_call_min);
    cJSON_AddNumberToObject(chain, "call_max_sec", ts->chain_call_max);
    cJSON_AddNumberToObject(chain, "call_avg_sec", ts->chain_call_avg);
    json_add_uint64(chain, "call_count", ts->chain_call_count);
    cJSON_AddItemToObject(stages, "chain", chain);

    cJSON* align = cJSON_CreateObject();
    cJSON_AddNumberToObject(align, "sum_sec", ts->align_sum);
    cJSON_AddNumberToObject(align, "total_per_thread_sec", ts->align_sum * inv);
    cJSON_AddNumberToObject(align, "min_thread_batch_sec", ts->align_min);
    cJSON_AddNumberToObject(align, "max_thread_batch_sec", ts->align_max);
    cJSON_AddNumberToObject(align, "avg_thread_batch_sec", ts->align_avg);
    cJSON_AddNumberToObject(align, "call_min_sec", ts->align_call_min);
    cJSON_AddNumberToObject(align, "call_max_sec", ts->align_call_max);
    cJSON_AddNumberToObject(align, "call_avg_sec", ts->align_call_avg);
    json_add_uint64(align, "call_count", ts->align_call_count);
    cJSON_AddItemToObject(stages, "align", align);

    cJSON_AddItemToObject(root, "stages", stages);
    cJSON_AddNumberToObject(root, "stage_total_sum_sec", total_sum);
    cJSON_AddNumberToObject(root, "stage_per_thread_equiv_sec", stage_per_thread_equiv);
    cJSON_AddNumberToObject(root, "avg_total_per_thread_per_batch_sec", per_batch_thread);
    cJSON_AddNumberToObject(root, "avg_total_per_query_sec", per_query);
    cJSON_AddNumberToObject(root, "approx_non_stage_overhead_sec", overhead);
    json_add_uint64(root, "pool_reset_count", ts->pool_reset_count);

    std::string filepath = get_output_dir() + "/stats/timer_summary.json";
    int ret = write_json_file(filepath, root);
    cJSON_Delete(root);
    return ret;
}

} // extern "C"
