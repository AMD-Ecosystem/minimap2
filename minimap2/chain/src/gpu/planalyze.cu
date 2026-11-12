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

/* Implement kernel performance analysis that requires extra device
 * synchornization. disabled unless DEBUG_LEVEL is set to analyze.
 * Enable individual verbose prints in planalyze.cu 
 */
#include "planalyze.cuh"
#include "mm_log.h"

#ifdef DEBUG_CHECK
void planalyze_short_kernel(const gpu_worker_t* w, int uid, float throughput[])
{
	cudaStreamSynchronize(w->cudastream);
	size_t total_n = w->host_mems[uid].total_n;
	chain_read_t* reads = w->reads;
	deviceMemPtr* dev_mem = const_cast<deviceMemPtr*>(&w->dev_mem);
	hostMemPtr* host_mem = const_cast<hostMemPtr*>(&w->host_mems[uid]);
	size_t cut_num = w->host_mems[uid].cut_num;
	unsigned int num_mid_seg, num_long_seg;
	cudaMemcpy(&num_mid_seg, dev_mem->d_mid_seg_count, sizeof(unsigned int),
	    cudaMemcpyDeviceToHost);
	num_long_seg = host_mem->long_segs_num[0] - (uid > 0 ? w->host_mems[uid - 1].long_segs_num[0] : 0);
	cudaMemcpy(&num_long_seg, dev_mem->d_long_seg_count, sizeof(unsigned int),
	    cudaMemcpyDeviceToHost);
#ifdef DEBUG_VERBOSE
	mm_log_debug("(MICROBATCH# {}) total segs: {}, short:{} mid: {}", uid, cut_num, cut_num - num_mid_seg - num_long_seg, num_mid_seg);
#endif // DEBUG_VERBOSE

	int32_t* range = (int32_t*)malloc(sizeof(int32_t) * total_n);
	cudaMemcpy(range, dev_mem->d_range, sizeof(int32_t) * total_n,
	    cudaMemcpyDeviceToHost);
	size_t* cut = (size_t*)malloc(sizeof(size_t) * cut_num);
	cudaMemcpy(cut, dev_mem->d_cut, sizeof(size_t) * cut_num,
	    cudaMemcpyDeviceToHost);

	seg_t* mid_segs = (seg_t*)malloc(sizeof(seg_t) * num_mid_seg);
	cudaMemcpy(mid_segs, dev_mem->d_mid_seg, sizeof(seg_t) * num_mid_seg,
	    cudaMemcpyDeviceToHost);


	longMemPtr* long_mem = const_cast<longMemPtr*>(&w->long_mem);
	unsigned int num_aggregated_long_segs;
	cudaMemcpy(&num_aggregated_long_segs, dev_mem->d_long_seg_count, sizeof(unsigned int),
	    cudaMemcpyDeviceToHost);
#ifdef DEBUG_VERBOSE
	mm_log_debug("aggreagated num of long segs {}, {}-{} belongs to this "
		     "minibatch",
	    num_aggregated_long_segs,
	    uid > 0 ? w->host_mems[uid - 1].long_segs_num[0] : 0,
	    num_aggregated_long_segs);
#endif // DEBUG_VERBOSE

	seg_t* long_segs = (seg_t*)malloc(sizeof(seg_t) * num_aggregated_long_segs);
	cudaMemcpy(long_segs, dev_mem->d_long_seg, sizeof(seg_t) * num_aggregated_long_segs,
	    cudaMemcpyDeviceToHost);

	size_t long_segs_total_n;
	cudaMemcpy(&long_segs_total_n, dev_mem->d_total_n_long, sizeof(size_t), cudaMemcpyDeviceToHost);
	int32_t* long_range = (int32_t*)malloc(sizeof(int32_t) * long_segs_total_n);
	cudaMemcpy(long_range, dev_mem->d_range_long, sizeof(int32_t) * long_segs_total_n, cudaMemcpyDeviceToHost);

	// Calculate long segs total workload (sc pairs)
	size_t long_seg_sc_pairs = 0;
	for (unsigned int segid = (uid > 0 ? w->host_mems[uid - 1].long_segs_num[0] : 0); segid < num_aggregated_long_segs; segid++) {
		for (size_t i = long_segs[segid].start_idx; i < long_segs[segid].end_idx; i++)
			long_seg_sc_pairs += long_range[i];
	}
#ifdef DEBUG_VERBOSE
	mm_log_debug("workload (sc pairs) in long segs: {}", long_seg_sc_pairs);
#endif // DEBUG_VERBOSE

	// Calculate total workload (sc pairs)
	size_t total_sc_pairs = 0;
	for (size_t i = 0; i < total_n; i++) {
		total_sc_pairs += range[i];
	}

#ifdef DEBUG_VERBOSE
	mm_log_debug("Total workload (sc pairs) in batch: {}. {:.2f}% work are in long segs.", total_sc_pairs, (float)long_seg_sc_pairs / total_sc_pairs * 100);
#endif // DEBUG_VERBOSE
	assert(long_seg_sc_pairs <= total_sc_pairs);

	// calculate short kernel throughput
	float short_kernel_runtime_ms = 0;
	hipEventElapsedTime(&short_kernel_runtime_ms, w->short_kernel_start_event[uid], w->short_kernel_stop_event[uid]);
	throughput[uid] = (total_sc_pairs - long_seg_sc_pairs) / short_kernel_runtime_ms / (float)1000;
#ifdef DEBUG_VERBOSE
	mm_log_debug("Short Seg kernel #{} throughput: {:.2f} Mpairs/s", uid, throughput[uid]);
#endif // DEBUG_VERBOSE

	free(cut);
	free(range);
}
#endif


#ifdef DEBUG_CHECK

void planalyze_long_kernel(const gpu_worker_t* w, float* throughput)
{
	deviceMemPtr* dev_mem = const_cast<deviceMemPtr*>(&w->dev_mem);
	longMemPtr* long_mem = const_cast<longMemPtr*>(&w->long_mem);

	unsigned int num_long_seg = long_mem->total_long_segs_num[0];
#ifdef DEBUG_VERBOSE
	mm_log_debug("LONG Kernel: num of long segs {}", num_long_seg);
#endif // DEBUG_VERBOSE


	seg_t* long_segs = (seg_t*)malloc(sizeof(seg_t) * num_long_seg);
	cudaMemcpy(long_segs, dev_mem->d_long_seg, sizeof(seg_t) * num_long_seg,
	    cudaMemcpyDeviceToHost);
	int32_t* long_range = (int32_t*)malloc(sizeof(int32_t) * *(long_mem->total_long_segs_n));
	cudaMemcpy(long_range, dev_mem->d_range_long, sizeof(int32_t) * *(long_mem->total_long_segs_n), cudaMemcpyDeviceToHost);
#ifdef DEBUG_VERBOSE
	mm_log_debug("Total n of anchors in long segs {}", *long_mem->total_long_segs_n);
#endif // DEBUG_VERBOSE

	// Calculate total workload (sc pairs)
	size_t long_seg_sc_pairs = 0;
	for (size_t i = 0; i < *long_mem->total_long_segs_n; i++) {
		long_seg_sc_pairs += long_range[i];
	}
#ifdef DEBUG_VERBOSE
	mm_log_debug("workload (sc pairs) in long kernel: {}", long_seg_sc_pairs);
#endif // DEBUG_VERBOSE


	// calculate long kernel throughput
	float long_kernel_runtime_ms = 0;
	hipEventElapsedTime(&long_kernel_runtime_ms, w->long_kernel_event, w->stopevent);
	float long_kernel_througput = long_seg_sc_pairs / long_kernel_runtime_ms / (float)1000;
#ifdef DEBUG_VERBOSE
	mm_log_debug("Long Seg kernel throughput: {:.2f} Mpairs/s", long_kernel_througput);
#endif // DEBUG_VERBOSE
	throughput[w->parent_ctx->score_config.micro_batch] = long_kernel_througput;

	free(long_segs);
	free(long_range);
}

#endif // DEBUG_CHECK