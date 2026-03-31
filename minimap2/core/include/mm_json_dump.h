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
 * @file mm_json_dump.h
 * @brief JSON dump utilities for intermediate data from mapping stages
 *
 * This module provides functions to dump intermediate mapping data (seeds,
 * chains, alignments) to JSON files. This is more efficient and reliable
 * than parsing CLI debug output for test data generation.
 *
 * Usage:
 *   1. Set the output directory via mm_json_set_output_dir() or 
 *      MM_JSON_DUMP_DIR environment variable
 *   2. Enable dumping via mm_json_set_enabled(1) or 
 *      MM_JSON_DUMP_ENABLE=1 environment variable
 *   3. Call mm_json_dump_seeds(), mm_json_dump_chains(), mm_json_dump_alignments()
 *      from the respective stages
 */

#ifndef MM_JSON_DUMP_H
#define MM_JSON_DUMP_H

#include <stdint.h>
#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declarations */
struct chain_read_s;
typedef struct chain_read_s chain_read_t;

/**
 * @brief Initialize JSON dump system
 * 
 * Reads configuration from environment variables:
 *   - MM_JSON_DUMP_ENABLE: Set to "1" to enable dumping
 *   - MM_JSON_DUMP_DIR: Output directory (default: "./mm2_json_dump")
 * 
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_init(void);

/**
 * @brief Cleanup JSON dump system
 */
void mm_json_dump_cleanup(void);

/**
 * @brief Set the output directory for JSON dumps
 * @param dir Directory path (will be created if it doesn't exist)
 * @return 0 on success, -1 on failure
 */
int mm_json_set_output_dir(const char* dir);

/**
 * @brief Enable or disable JSON dumping
 * @param enable 1 to enable, 0 to disable
 */
void mm_json_set_enabled(int enable);

/**
 * @brief Check if JSON dumping is enabled
 * @return 1 if enabled, 0 if disabled
 */
int mm_json_is_enabled(void);

/**
 * @brief Enable or disable dumping of intermediate data (seeds/chains/alignments)
 * @param enable 1 to enable, 0 to disable
 */
void mm_json_set_intermediates_enabled(int enable);

/**
 * @brief Check if intermediate data dumping is enabled
 * @return 1 if enabled, 0 if disabled
 */
int mm_json_intermediates_enabled(void);

/**
 * @brief Dump seed/anchor data after mm_map_seed
 * 
 * Creates a JSON file with seed anchors for the given query.
 * File: {output_dir}/seeds/{query_name}.json
 * 
 * @param qname Query name
 * @param read Chain read structure with seed data
 * @param mi Index (for reference info)
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_seeds(const char* qname, const chain_read_t* read, const mm_idx_t* mi);

/**
 * @brief Dump chain data after mm_map_chain
 * 
 * Creates a JSON file with chain information for the given query.
 * File: {output_dir}/chains/{query_name}.json
 * 
 * @param qname Query name
 * @param read Chain read structure with chain data
 * @param mi Index (for reference info)
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_chains(const char* qname, const chain_read_t* read, const mm_idx_t* mi);

/**
 * @brief Dump alignment data after mm_map_align
 * 
 * Creates a JSON file with alignment results for the given query.
 * File: {output_dir}/alignments/{query_name}.json
 * 
 * @param qname Query name
 * @param n_segs Number of segments
 * @param n_regs Array of number of alignments per segment
 * @param regs Array of alignment results per segment
 * @param mi Index (for reference info)
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_alignments(const char* qname, int n_segs, int qlen_sum,
                            const int* n_regs, mm_reg1_t** regs, const mm_idx_t* mi);

/**
 * @brief Dump all intermediate data for a query (convenience function)
 * 
 * Creates a single JSON file with seeds, chains, and alignments.
 * File: {output_dir}/full/{query_name}.json
 * 
 * @param qname Query name
 * @param read Chain read structure (after chaining)
 * @param n_segs Number of segments
 * @param n_regs Array of number of alignments per segment
 * @param regs Array of alignment results per segment
 * @param mi Index (for reference info)
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_full(const char* qname, const chain_read_t* read,
                      int n_segs, const int* n_regs, mm_reg1_t** regs,
                      const mm_idx_t* mi);

/**
 * @brief Dump run-level timer statistics summary
 *
 * Creates a single JSON file with consolidated timer and overhead metrics.
 * File: {output_dir}/stats/timer_summary.json
 *
 * @param ts Timer stats structure
 * @param wall_time Total wall time in seconds
 * @param cpu_time Total CPU time in seconds
 * @param peak_rss_gb Peak RSS in GB
 * @param n_threads Number of threads used for mapping
 * @return 0 on success, -1 on failure
 */
int mm_json_dump_timer_stats(const mm_timer_stats_t* ts,
                             double wall_time,
                             double cpu_time,
                             double peak_rss_gb,
                             int n_threads);

#ifdef __cplusplus
}
#endif

#endif /* MM_JSON_DUMP_H */
