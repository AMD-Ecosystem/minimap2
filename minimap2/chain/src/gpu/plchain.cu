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

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>


#include "chain_priv.h"
#include "plutils.h"
#include "plmem.cuh"
#include "plrange.cuh"
#include "plscore.cuh"
#include "plchain.h"
#include <utility>
#include <algorithm>
#include "mm_log.h"
#include "mm_profiler.h"

#ifdef DEBUG_CHECK
#include "planalyze.cuh"
#include "debug.h"
#endif // DEBUG_CHECK

// utils functions
struct
{
    bool operator()(std::pair<size_t,unsigned> a, std::pair<size_t,unsigned> b) const {
        return a.first > b.first;
    }
}
comp;

void pairsort(seg_t *sdata, unsigned *map, unsigned N){
    std::pair<size_t,unsigned> elements[N];
    for (unsigned i = 0; i < N; ++i){
      elements[i].second = map[i];
      elements[i].first = sdata[i].end_idx - sdata[i].start_idx;
    }

    std::sort(elements, elements+N, comp); // descent order

    for (unsigned i = 0; i < N; ++i){
      map[i] = elements[i].second;
    }
}

/**
 * translate relative predecessor index to abs index 
 * Input
 *  rel[]   relative predecessor index
 * Output
 *  p[]     absolute predecessor index (of each read)
 */
void p_rel2idx(const uint16_t* rel, int64_t* p, size_t n) {
    for (int i = 0; i < n; ++i) {
        if (rel[i] == 0)
            p[i] = -1;
        else
            p[i] = i - rel[i];
    }
}

//////////////////////////////////////////////////////////////////////////
///////////         Backtracking    //////////////////////////////////////
//////////////////////////////////////////////////////////////////////////

/**
 * @brief start from end index of the chain, find the location of min score on
 * the chain until anchor has no predecessor OR anchor is in another chain
 *
 * @param max_drop
 * @param z [in] {sc, anchor idx}, sorted by sc
 * @param f [in] score
 * @param p [in] predecessor
 * @param k [in] chain end index
 * @param t [update] 0 for unchained anchor, 1 for chained anchor
 * @return min_i minmute score location in the chain
 */

static int64_t mg_chain_bk_end(int32_t max_drop, const mm128_t *z,
                               const int32_t *f, const int64_t *p, int32_t *t,
                               int64_t k) {
    int64_t i = z[k].y, end_i = -1, max_i = i;
    int32_t max_s = 0;
    if (i < 0 || t[i] != 0) return i;
    do {
        int32_t s;
        t[i] = 2;
        end_i = i = p[i];
        s = i < 0 ? z[k].x : (int32_t)z[k].x - f[i];
        if (s > max_s)
            max_s = s, max_i = i;
        else if (max_s - s > max_drop)
            break;
    } while (i >= 0 && t[i] == 0);
    for (i = z[k].y; i >= 0 && i != end_i; i = p[i])  // reset modified t[]
        t[i] = 0;
    return max_i;
}

void plchain_backtracking(hostMemPtr *host_mem, chain_read_t *reads, Misc misc, void* km){
    int max_drop = misc.bw;
    if (misc.max_dist_x < misc.bw) misc.max_dist_x = misc.bw;
    if (misc.max_dist_y < misc.bw && !misc.is_cdna) misc.max_dist_y = misc.bw;
    if (misc.is_cdna) max_drop = INT32_MAX;

    size_t n_read = host_mem->size;

    uint16_t* p_hostmem = host_mem->p;
    int32_t* f = host_mem->f;
    for (int i = 0; i < n_read; i++) {
        int64_t* p;
        KMALLOC(km, p, reads[i].n);
        p_rel2idx(p_hostmem, p, reads[i].n);
// print scores
#if defined(DEBUG_VERBOSE) && 0
        debug_print_score(p, f, reads[i].n);
#endif
// Check score w.r.t to input (MAKE SURE INPUT SCORE EXISTS: search for SCORE CHECK) 
#if defined(DEBUG_CHECK) && 0
        debug_check_score(p, f, reads[i].p, reads[i].f, reads[i].n);
#endif

        /* Backtracking */
        uint64_t* u;
        int32_t *v, *t;
        KMALLOC(km, v, reads[i].n);
        KCALLOC(km, t, reads[i].n);
        int32_t n_u, n_v;
        
#ifdef DEBUG_VERBOSE
        debug_print_backtrack_params(reads[i].seq.name, reads[i].n, f, p, misc.min_cnt, misc.min_score, max_drop);
#endif
        
        u = mg_chain_backtrack(km, reads[i].n, f, p, v, t, misc.min_cnt, misc.min_score, max_drop, &n_u, &n_v);
        reads[i].u = u;
        reads[i].n_u = n_u;
        kfree(km, p);
        // here f is not managed by km memory pool
        kfree(km, t);
        if (n_u == 0) {
            kfree(km, reads[i].a);
            kfree(km, v);
            reads[i].a = 0;

            f += reads[i].n;
            p_hostmem += reads[i].n;
            continue;
        }

        mm128_t* new_a = compact_a(km, n_u, u, n_v, v, reads[i].a);
        reads[i].a = new_a;

#ifdef DEBUG_VERBOSE
        debug_print_chain(reads[i].a, reads[i].u, reads[i].n_u, reads[i].seq.name);
#endif
        f += reads[i].n;
        p_hostmem += reads[i].n;
    }
}


//////////////////////////////////////////////////////////////////////////
///////////         Stream Management    /////////////////////////////////
//////////////////////////////////////////////////////////////////////////

/**
 * Wait and find a free stream
 *  stream_setup:    [in]
 *  batchid:         [in]
 *  stream_id:      [out] stream_id to schedule to
 * RETURN
 *  true if need to cleanup current stream
*/
int plchain_schedule_stream(const streamSetup_t stream_setup, const int batchid){
    /* Haven't fill all the streams*/
    if (batchid < stream_setup.num_stream) {
        return batchid;
    }
    
    // wait until one stream is free
    int streamid = -1;
    while(streamid == -1){
        for (int t = 0; t < stream_setup.num_stream; t++){
            if (!cudaEventQuery(stream_setup.streams[t].stopevent)) {
                streamid = t;
                // FIXME: unnecessary recreate?
                cudaEventDestroy(stream_setup.streams[t].stopevent);
                cudaEventCreate(&stream_setup.streams[t].stopevent);
                cudaCheck();
                break;
            }
            // cudaCheck();
        }
    }
    return streamid;
}


// Global variable for debug prints. Throughput, runtime & mem usage
#ifdef DEBUG_PRINT
    float kernel_mem_usage[MAX_MICRO_BATCH + 1] = {0};
    float kernel_throughput[MAX_MICRO_BATCH + 1] = {0};
#endif // DEBUG_PRINT

/*
 * Accepts a stream that has already been synced, and finished processing a batch
 * Finish and cleanup the stream, save primary chain results to unpinned CPU memory.  
 * RETURN: number of reads in last batch 
*/
int plchain_post_gpu_helper(streamSetup_t stream_setup, int stream_id, Misc misc, void* km){
    int n_reads = 0; // Number of reads in the batch

#if defined(DEBUG_CHECK)
    planalyze_long_kernel(stream_setup.streams[stream_id], kernel_throughput);
#endif  // DEBUG_CHECK

#ifdef DEBUG_PRINT
    kernel_mem_usage[score_kernel_config.micro_batch] = (float)(*stream_setup.streams[stream_id].long_mem.total_long_segs_n)/stream_setup.long_seg_buffer_size_stream*100;

    float kernel_runtime_ms[MAX_MICRO_BATCH + 1] = {0};
    float kernel_throughput_anchors[MAX_MICRO_BATCH + 1] = {0};
    cudaEventElapsedTime(&kernel_runtime_ms[score_kernel_config.micro_batch], stream_setup.streams[stream_id].long_kernel_event, stream_setup.streams[stream_id].stopevent);
    kernel_throughput_anchors[score_kernel_config.micro_batch] = *stream_setup.streams[stream_id].long_mem.total_long_segs_n / kernel_runtime_ms[score_kernel_config.micro_batch] / (float)1000;
#endif


    seg_t* long_segs = stream_setup.streams[stream_id].long_mem.long_segs_og_idx;
    size_t long_seg_idx = 0;
    size_t long_i = 0;
    for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) {
        if (stream_setup.streams[stream_id].host_mems[uid].size == 0) continue;
        // regorg long to each host mem ptr
        // NOTE: this is the number of long segs till this microbatch
        unsigned int long_segs_num = stream_setup.streams[stream_id].host_mems[uid].long_segs_num[0];
        size_t total_n_long_segs = 0;
        for (; long_seg_idx < long_segs_num; long_seg_idx++) {
            for (size_t i = long_segs[long_seg_idx].start_idx;
                 i < long_segs[long_seg_idx].end_idx; i++, long_i++) {
                stream_setup.streams[stream_id].host_mems[uid].f[i] =
                    stream_setup.streams[stream_id].long_mem.f_long[long_i];
                stream_setup.streams[stream_id].host_mems[uid].p[i] =
                    stream_setup.streams[stream_id].long_mem.p_long[long_i];
            }
            total_n_long_segs += long_segs[long_seg_idx].end_idx - long_segs[long_seg_idx].start_idx;
        }

        // backtrack after p/f is copied
        plchain_backtracking(&stream_setup.streams[stream_id].host_mems[uid],
                            stream_setup.streams[stream_id].reads + n_reads, misc, km);
        // accumulate n_reads
        n_reads += stream_setup.streams[stream_id].host_mems[uid].size;
#ifdef DEBUG_PRINT
        cudaEventElapsedTime(&kernel_runtime_ms[uid], stream_setup.streams[stream_id].short_kernel_start_event[uid], stream_setup.streams[stream_id].short_kernel_stop_event[uid]);
        kernel_throughput_anchors[uid] =
            (stream_setup.streams[stream_id].host_mems[uid].total_n - total_n_long_segs) /
            kernel_runtime_ms[uid] / (float)1000;
#ifdef DEBUG_VERBOSE
    mm_log_debug("{} ({}:{}) MICROBATCH${} FINISHED: long seg {} - {}, {:.2f}% anchors are in long segs.", 
                __func__, __FILE__, __LINE__, uid, long_seg_idx, long_segs_num,
                stream_setup.streams[stream_id].host_mems[uid].total_n > 0 ? 
                (float)total_n_long_segs / stream_setup.streams[stream_id].host_mems[uid].total_n * 100 : 0.0f);
#endif // DEBUG_VERBOSE
#endif // DEBUG_PRINT
    }

#ifdef DEBUG_PRINT
    // Only print performance table if there was actual work done (n_reads > 0)
    if (n_reads > 0) {
        // Build performance table as a single string to avoid interleaving with other log messages
        char table_buf[2048];
        int pos = 0;
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, 
            "----------------------------------------------------------------------------\n                  ");
        for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) 
            pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "Short%d     ", uid);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "Long\n");
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos,
            "----------------------------------------------------------------------------\n");
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "Mem Usage  = ");
        for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) 
            pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, " %9.2f%%", kernel_mem_usage[uid]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, " %9.2f %%\n", kernel_mem_usage[score_kernel_config.micro_batch]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "Runtime(s) = ");
        for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) 
            pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "%11.2f", kernel_runtime_ms[uid] / 1000);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, " %11.2f\n", kernel_runtime_ms[score_kernel_config.micro_batch] / 1000);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "BW (Ma/s)  = ");
        for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) 
            pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "%11.2f", kernel_throughput_anchors[uid]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, " %11.2f\n", kernel_throughput_anchors[score_kernel_config.micro_batch]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "BW(Mpair/s)= ");
        for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) 
            pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, "%11.2f", kernel_throughput[uid]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos, " %11.2f\n", kernel_throughput[score_kernel_config.micro_batch]);
        pos += snprintf(table_buf + pos, sizeof(table_buf) - pos,
            "----------------------------------------------------------------------------");
        mm_gpu_log_info("\n{}", table_buf);
        if (kernel_mem_usage[score_kernel_config.micro_batch] > 99){
            mm_log_warn("long segment buffer is full. Consider increase "
                    "long_seg_buffer_size to improve performance.");
        }
    }
#endif 

    return n_reads;
} 


/* 
 * 1. synchronize stream and process previous batch. cleanup stream
 * 2. launch kernels (asynchornizely) for the input batch 
 */

void plchain_cal_score_async(chain_read_t **reads_, int *n_read_, Misc misc, streamSetup_t stream_setup, int thread_id, void* km){
    chain_read_t* reads = *reads_;
    *reads_ = NULL;
    int n_read = *n_read_;
    *n_read_ = 0;

    /* sync stream and process previous batch */
    int stream_id = thread_id;
    if (stream_setup.streams[stream_id].busy) {
        cudaStreamSynchronize(stream_setup.streams[stream_id].cudastream);
        *n_read_ = plchain_post_gpu_helper(stream_setup, stream_id, misc, km);
        *reads_ = stream_setup.streams[stream_id].reads;
        stream_setup.streams[stream_id].busy = false;
    }

#ifdef DEBUG_PRINT
    for(int uid = 0; uid < score_kernel_config.micro_batch + 1; uid++) {
        kernel_mem_usage[uid] = 0;
        kernel_throughput[uid] = 0;
    }
#endif // DEBUG_PRINT


    cudaEventRecord(stream_setup.streams[stream_id].startevent,
                    stream_setup.streams[stream_id].cudastream);
    size_t total_n = 0;
    for (int i = 0; i < n_read; i++) {
        total_n += reads[i].n;
    } // compute total_n first
#ifdef DEBUG_PRINT
    mm_log_debug("{} ({}:{}) Launching Batch: n_read {}, total anchors {} (mem usage: {:.2f}%)", __func__, __FILE__, __LINE__, n_read, total_n, (float)total_n/stream_setup.max_anchors_stream*100);
#endif // DEBUG_PRINT

    // reset long seg counters
    cudaMemsetAsync(stream_setup.streams[stream_id].dev_mem.d_long_seg_count, 0, sizeof(unsigned int),
                    stream_setup.streams[stream_id].cudastream);
    cudaMemsetAsync(stream_setup.streams[stream_id].dev_mem.d_total_n_long, 0, sizeof(size_t),
                    stream_setup.streams[stream_id].cudastream);
    cudaCheck();
    stream_setup.streams[stream_id].long_mem.total_long_segs_num[0] = 0;
    stream_setup.streams[stream_id].long_mem.total_long_segs_n[0] = 0;
    for(int uid = 0; uid < score_kernel_config.micro_batch; uid++) {
        stream_setup.streams[stream_id].host_mems[uid].long_segs_num[0] = 0;
        stream_setup.streams[stream_id].host_mems[uid].index = uid;
        stream_setup.streams[stream_id].host_mems[uid].griddim = 0;
        stream_setup.streams[stream_id].host_mems[uid].size = 0;
        stream_setup.streams[stream_id].host_mems[uid].total_n = 0;
        stream_setup.streams[stream_id].host_mems[uid].cut_num = 0;
    }

    stream_setup.streams[stream_id].reads = reads;
    stream_setup.streams[stream_id].n_read = n_read;
    int read_start = 0;

    for (int uid = 0; uid < score_kernel_config.micro_batch; uid++) {
        if (read_start == n_read) continue;
        MM_PROFILE_CHAIN("microbatch");
        // decide the size of micro batch
        size_t batch_n = 0;
        int read_end = 0;
        size_t cut_num = 0;
        int griddim = 0;
        for (read_end = read_start; read_end < n_read; read_end++) {
            if (batch_n + reads[read_end].n > stream_setup.max_anchors_stream) {
                break;
            }
            batch_n += reads[read_end].n;
            int an_p_block = range_kernel_config.anchor_per_block;
            int an_p_cut = range_kernel_config.blockdim;
            int block_num = (reads[read_end].n - 1) / an_p_block + 1;
            griddim += block_num;
            cut_num += (reads[read_end].n - 1) / an_p_cut + 1;
        }
#ifdef DEBUG_VERBOSE
        mm_log_debug("{} ({}:{}) MICROBATCH#{} batch_n {}, read_start {}, read_end {} usage {:.2f} %", __func__, __FILE__, __LINE__, uid, batch_n, read_start, read_end, (float)batch_n/stream_setup.max_anchors_stream*100);
#endif // DEBUG_VERBOS 

#ifdef DEBUG_PRINT
        kernel_mem_usage[uid] = (float)batch_n/stream_setup.max_anchors_stream*100;
#endif // DEBUG_PRINT

        // sanity check
        assert(stream_setup.max_anchors_stream >= batch_n);
        assert(stream_setup.max_range_grid >= griddim);
        assert(stream_setup.max_num_cut >= cut_num);
        // work on micro batch
        MM_PROFILE_CHAIN("reorg");
        // step1: reorg input
        plmem_reorg_input_arr(reads + read_start, read_end - read_start,
                          &stream_setup.streams[stream_id].host_mems[uid],
                          range_kernel_config);
        // step2: copy to device
        MM_PROFILE_RANGE_POP(); // reorg
        plmem_async_h2d_short_memcpy(&stream_setup.streams[stream_id], uid);
        // step3: range selection
#ifdef DEBUG_PRINT
        cudaEventRecord(stream_setup.streams[stream_id].short_kernel_start_event[uid],
                    stream_setup.streams[stream_id].cudastream);
#endif // DEBUG_PRINT
        plrange_async_range_selection(&stream_setup.streams[stream_id].dev_mem,
                                    &stream_setup.streams[stream_id].cudastream);
        // step4: score generation for short and mid segs
        plscore_async_short_mid_forward_dp(&stream_setup.streams[stream_id].dev_mem,
                                    &stream_setup.streams[stream_id].cudastream);
#ifdef DEBUG_PRINT
        cudaEventRecord(stream_setup.streams[stream_id].short_kernel_stop_event[uid],
                    stream_setup.streams[stream_id].cudastream);
#endif // DEBUG_PRINT
        // step5: copy short and mid results back
        plmem_async_d2h_short_memcpy(&stream_setup.streams[stream_id], uid);
        // update index
        read_start = read_end;

        MM_PROFILE_RANGE_POP(); // microbatch

#ifdef DEBUG_CHECK
        planalyze_short_kernel(stream_setup.streams[stream_id], uid, kernel_throughput);
#endif // DEBUG_CHECK
    }

// FIXME: temporary solution for microbatching
    if (read_start < n_read) {
        mm_log_warn("Unable to fit reads {} - {} into a microbatch. Fall back to cpu chaining", read_start, n_read-1);
    }

    // step6: copy back long_segs_og
    cudaStreamSynchronize(stream_setup.streams[stream_id].cudastream);
    unsigned int num_long_seg;
    cudaMemcpy(&num_long_seg, stream_setup.streams[stream_id].dev_mem.d_long_seg_count, sizeof(unsigned int),
                cudaMemcpyDeviceToHost);
    seg_t* long_segs_og = (seg_t*)malloc(sizeof(seg_t) * num_long_seg);
    cudaMemcpy(long_segs_og, stream_setup.streams[stream_id].dev_mem.d_long_seg_og, sizeof(seg_t) * num_long_seg,
                cudaMemcpyDeviceToHost);

    // step7: sort long segs in descent order
    unsigned *map = new unsigned[num_long_seg];
    for (unsigned i = 0; i < num_long_seg; i++) {
        map[i] = i;
    }
    pairsort(long_segs_og, map, num_long_seg);
    #ifdef DEBUG_VERBOSE
    auto last_length = long_segs_og[map[0]].end_idx - long_segs_og[map[0]].start_idx;
    for (int i = 1; i < num_long_seg; i++){
        auto this_length = long_segs_og[map[i]].end_idx - long_segs_og[map[i]].start_idx;
        if (this_length > last_length)
            mm_log_debug("Failed sort at: {} - {}", i, map[i]);
    }
    #endif // DEBUG_VERBOSE
    free(long_segs_og);

    // step8: copy map to device
    cudaMalloc(&stream_setup.streams[stream_id].dev_mem.d_map, sizeof(unsigned) * num_long_seg);
    cudaMemcpy(stream_setup.streams[stream_id].dev_mem.d_map, map, sizeof(unsigned) * num_long_seg, cudaMemcpyHostToDevice);
    free(map);

    cudaEventRecord(stream_setup.streams[stream_id].long_kernel_event,
                    stream_setup.streams[stream_id].cudastream);
    plscore_async_long_forward_dp(&stream_setup.streams[stream_id].dev_mem,
                                   &stream_setup.streams[stream_id].cudastream);
    cudaEventRecord(stream_setup.streams[stream_id].stopevent,
                    stream_setup.streams[stream_id].cudastream);
    plmem_async_d2h_long_memcpy(&stream_setup.streams[stream_id]);
    stream_setup.streams[stream_id].busy = true;
    cudaCheck();
}

#ifdef __cplusplus
extern "C" {
#endif  // __cplusplus

gpu_stream_config_t parse_gpu_config(const char *gpu_config_file) {
    return plmem_parse_stream_config(gpu_config_file);
}

void init_stream_gpu(size_t* total_n, int* max_reads, int *min_n, const gpu_stream_config_t *config, Misc misc) {
    plmem_stream_initialize(total_n, max_reads, min_n, config);
    plrange_upload_misc(misc);
    plscore_upload_misc(misc);
#ifdef DEBUG_PRINT
    mm_gpu_log_info("gpu initialized for chaining");
    mm_gpu_log_info("Compile time config:");
#ifdef USEHIP
    mm_gpu_log_info("  USE HIP");
#else
    mm_gpu_log_info("  USE CUDA");
#endif // USEHIP
#ifdef MAX_MICRO_BATCH
    mm_gpu_log_info("  MAX MICRO BATCH: {}", MAX_MICRO_BATCH);
#endif // MAX_MICRO_BATCH
#endif  // DEBUG_PRINT
}

/**
 * post_chaining_helper: Helper for optional re-chaining with different parameters
 * @param mi minimap2 index
 * @param opt mapping options
 * @param read query read structure
 * @param misc chaining configuration
 * @param km memory pool for allocation
 * 
 * Checks if re-chaining is needed (when chains don't cover all segments or
 * when rescue mode is needed for long reads). If so, re-collects seeds and
 * re-chains with adjusted parameters for better sensitivity.
 * This function is called from plchain.cu after GPU chaining completes.
 */
void post_chaining_helper(const mm_idx_t* mi, const mm_mapopt_t* opt, chain_read_t* read, Misc misc, void* km)
{
	int n_segs = read->n_seg;
	const char* qname = read->seq.name;
	int* rep_len = &read->rep_len;
	int* frag_gap = &read->frag_gap;
	int* qlen_sum = &read->seq.qlen_sum;
	int* n_regs0 = &read->n_u;
	int* n_mini_pos = &read->n_mini_pos;
	uint64_t** mini_pos = &read->mini_pos;
	int64_t* n_a = &read->n;
	uint64_t** u = &read->u;
	mm128_t** a = &read->a;

	int i;
	mm128_v mv = {0, 0, 0};
	int regenerated_mv = 0;

	if (read->minimizers_a && read->minimizers_n > 0) {
		mv.a = read->minimizers_a;
		mv.n = mv.m = (size_t)read->minimizers_n;
	}

	if (opt->bw_long > opt->bw &&
	    (opt->flag & (MM_F_SPLICE | MM_F_SR | MM_F_NO_LJOIN)) == 0 &&
	    n_segs == 1 && *n_regs0 > 1) { // re-chain/long-join for long sequences
		int32_t st = (int32_t)(*a)[0].y, en = (int32_t)(*a)[(int32_t)(*u)[0] - 1].y;
		if (*qlen_sum - (en - st) > opt->rmq_rescue_size || en - st > *qlen_sum * opt->rmq_rescue_ratio) {
			int32_t i;
			for (i = 0, *n_a = 0; i < *n_regs0; ++i) *n_a += (int32_t)(*u)[i];
			kfree(km, *u);
			radix_sort_128x(*a, (*a) + *n_a);
			*a = mg_lchain_rmq(opt->max_gap, opt->rmq_inner_dist, opt->bw_long, opt->max_chain_skip, opt->rmq_size_cap, opt->min_cnt, opt->min_chain_score,
			    misc.chn_pen_gap, misc.chn_pen_skip, *n_a, *a, n_regs0, u, km);
		}
	} else if (opt->max_occ > opt->mid_occ && *rep_len > 0 &&
	    !(opt->flag & MM_F_RMQ)) { // re-chain, mostly for short reads
		int rechain = 0;
		if (*n_regs0 > 0) { // test if the best chain has all the segments
			int n_chained_segs = 1, max = 0, max_i = -1, max_off = -1, off = 0;
			for (i = 0; i < *n_regs0; ++i) { // find the best chain
				if (max < (int)((*u)[i] >> 32)) max = (*u)[i] >> 32, max_i = i, max_off = off;
				off += (uint32_t)(*u)[i];
			}
			for (i = 1; i < (int32_t)(*u)[max_i]; ++i) // count the number of segments in the best chain
				if (((*a)[max_off + i].y & MM_SEED_SEG_MASK) != ((*a)[max_off + i - 1].y & MM_SEED_SEG_MASK))
					++n_chained_segs;
			if (n_chained_segs < n_segs)
				rechain = 1;
		} else
			rechain = 1;
		if (rechain) { // redo chaining with a higher max_occ threshold
			kfree(km, *a);
			kfree(km, *u);
			kfree(km, *mini_pos);
			if (mv.a == NULL) {
				// Fallback for paths that don't cache minimizers from seed stage.
				mm_collect_minimizers(km, mi, n_segs, read->qlens, read->qseqs, opt->sdust_thres, &mv);
				if (opt->q_occ_frac > 0.0f) mm_seed_mz_flt(km, &mv, opt->mid_occ, opt->q_occ_frac);
				regenerated_mv = 1;
			}
			if (opt->flag & MM_F_HEAP_SORT)
				*a = collect_seed_hits_heap(km, opt, opt->max_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);
			else
				*a = collect_seed_hits(km, opt, opt->max_occ, mi, qname, &mv, *qlen_sum, n_a, rep_len, n_mini_pos, mini_pos);
			*a = mg_lchain_dp(misc.max_dist_x, misc.max_dist_y, opt->bw, opt->max_chain_skip, opt->max_chain_iter, opt->min_cnt, opt->min_chain_score,
			    misc.chn_pen_gap, misc.chn_pen_skip, misc.is_cdna, n_segs, *n_a, *a, n_regs0, u, km);
		}
	}
	if (mv.a) {
		kfree(km, mv.a);
		if (!regenerated_mv) {
			read->minimizers_a = NULL;
			read->minimizers_n = 0;
		}
	}
	*frag_gap = misc.max_dist_x;
}

/**
 * worker for launching forward chaining on gpu (streaming)
 * use KMALLOC and kfree for cpu memory management
 * [in/out] in_arr_: ptr to array of reads, updated to a batch launched in previous run 
 *                  (NULL if no finishing batch)
 * [in/out] n_read_: ptr to num of reads in array, updated to a batch launched in previous run
 *                  (NULL if no finishing batch)
*/
void chain_stream_gpu(const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t **in_arr_, int *n_read_,
                      int thread_id, void* km) {
    // assume only one seg. and qlen_sum desn't matter
    assert(opt->max_frag_len <= 0);
    // GPU chaining uses DP algorithm; RMQ mode requires mg_lchain_rmq which is CPU-only
    assert(!(opt->flag & MM_F_RMQ));
    Misc misc = build_misc(mi, opt, 0, 1);
    plchain_cal_score_async(in_arr_, n_read_, misc, stream_setup, thread_id, km);
    if (in_arr_) {
        int n_read = *n_read_;
        chain_read_t* out_arr = *in_arr_;
        for (int i = 0; i < n_read; i++) {
            post_chaining_helper(mi, opt, &out_arr[i], misc, km);
        }
    }
}


/**
 * worker for finish all forward chaining kernenls on gpu
 * use KMALLOC and kfree for cpu memory management
 * [out] batches:   array of batches
 * [out] num_reads: array of number of reads in each batch
 */
void finish_stream_gpu(const mm_idx_t *mi, const mm_mapopt_t *opt, chain_read_t** reads_,
                       int* n_read_, int t, void* km) {
    // assume only one seg. and qlen_sum desn't matter
    assert(opt->max_frag_len <= 0);
    // GPU chaining uses DP algorithm; RMQ mode requires mg_lchain_rmq which is CPU-only
    assert(!(opt->flag & MM_F_RMQ));
    Misc misc = build_misc(mi, opt, 0, 1);
    /* Sync all the pending batches + backtracking */
    if (!stream_setup.streams[t].busy) {
        *reads_ = NULL;
        *n_read_ = 0;
        return;
    }

    chain_read_t* reads;
    int n_read = 0;
    cudaStreamSynchronize(stream_setup.streams[t].cudastream);
    cudaCheck();

    n_read = plchain_post_gpu_helper(stream_setup, t, misc, km);
    reads = stream_setup.streams[t].reads;
    stream_setup.streams[t].busy = false;

    for (int i = 0; i < n_read; i++) {
        post_chaining_helper(mi, opt, &reads[i], misc, km);
    }

    *reads_ = reads;
    *n_read_ = n_read;

}


void free_stream_gpu(int n_threads){
    plmem_stream_cleanup();

    size_t gpu_free_mem, gpu_total_mem;
    cudaMemGetInfo(&gpu_free_mem, &gpu_total_mem);
#ifdef DEBUG_PRINT
        mm_gpu_log_info("GPU free mem: {:.2f} GB, total mem: {:.2f} GB (after cleanup)", (float)gpu_free_mem / OneG, (float)gpu_total_mem / OneG);
#endif
}

#ifdef __cplusplus
} // extern "C"
#endif  // __cplusplus