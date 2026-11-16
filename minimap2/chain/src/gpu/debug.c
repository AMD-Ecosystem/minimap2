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

#include "debug.h"

#include "plchain.h"
#include "mm_log.h"

#ifdef DEBUG_VERBOSE

void debug_print_chain(mm128_t* a, uint64_t* u, int32_t n_u, const char* qname)
{
	static FILE* fout_chain = NULL;
	if (fout_chain == NULL) {
		char fout_chain_filename[50];
		strcpy(fout_chain_filename, debug_folder);
		strcat(fout_chain_filename, ".chain.out");
		if ((fout_chain = fopen(fout_chain_filename, "w+")) == NULL) {
			mm_log_error("Cannot create chain output file: %s",
			    fout_chain_filename);
			exit(1);
		}
		mm_gpu_log_info("Writing chain to file %s",
		    fout_chain_filename);
		fprintf(fout_chain, "[score] anchors\n");
	}
	fprintf(fout_chain, "<%s\n", qname);
	for (int i = 0, j = 0; i < n_u; i++) {
		fprintf(fout_chain, "[%ld] #%d: ", u[i] >> 32, (uint32_t)u[i]);
		for (int new_j = j + (uint32_t)u[i]; j < new_j; j++) {
			fprintf(fout_chain, "%lx,%lx ", a[j].x, a[j].y);
		}
		fprintf(fout_chain, "\n");
	}
}

void debug_print_backtrack_params(const char* qname, int64_t n, int32_t* f, int64_t* p, int32_t min_cnt, int64_t min_score, float max_drop)
{
	mm_log_debug("");
	mm_log_debug("=== GPU Backtracking Parameters ===");
	mm_log_debug("Query: %s", qname);
	mm_log_debug("Number of anchors (n): %ld", n);
	mm_log_debug("min_cnt: %d, min_score: %ld, max_drop: %.2f", min_cnt, min_score, max_drop);

	// Print score statistics
	if (n > 0 && f != NULL) {
		int32_t max_score = f[0];
		int32_t min_score_val = f[0];
		int64_t total_score = 0;
		for (int64_t i = 0; i < n; i++) {
			if (f[i] > max_score) max_score = f[i];
			if (f[i] < min_score_val) min_score_val = f[i];
			total_score += f[i];
		}
		mm_log_debug("Score range: [%d, %d], avg: %.2f", min_score_val, max_score, (double)total_score / n);

		// Print first 10 and last 10 scores with proper bounds checking
		char buf[512]; // Increased buffer size for safety
		int offset = snprintf(buf, sizeof(buf), "First 10 scores: ");
		int64_t print_count = n < 10 ? n : 10;
		for (int64_t i = 0; i < print_count && offset < (int)sizeof(buf) - 32; i++) {
			int written = snprintf(buf + offset, sizeof(buf) - offset, "%d ", f[i]);
			if (written > 0 && offset + written < (int)sizeof(buf)) {
				offset += written;
			} else {
				break; // Stop if buffer is full
			}
		}
		mm_log_debug("%s", buf);
		if (n > 10) {
			offset = snprintf(buf, sizeof(buf), "Last 10 scores: ");
			for (int64_t i = n - 10; i < n && offset < (int)sizeof(buf) - 32; i++) {
				int written = snprintf(buf + offset, sizeof(buf) - offset, "%d ", f[i]);
				if (written > 0 && offset + written < (int)sizeof(buf)) {
					offset += written;
				} else {
					break;
				}
			}
			mm_log_debug("%s", buf);
		}
	}
	mm_log_debug("===================================");
	mm_log_debug("");
}

#endif // DEBUG_VERBOSE
