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

/* GPU memory management  */


#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include <utility>
#include "plmem.cuh"
#include "plrange.cuh"
#include "plscore.cuh"
#include <time.h>
#include <limits.h>
#include "mm_log.h"

// Helper function for integer ceiling division with overflow checking
// Uses formula: ceil(a/b) = 1 + (a-1)/b to avoid overflow
inline int ceil_div(int numerator, int denominator) {
    // Check for division by zero
    if (denominator == 0) {
        mm_log_error("ceil_div: division by zero (denominator=0)");
        exit(1);
    }
    
    // Handle negative values
    if (numerator <= 0 || denominator < 0) {
        mm_log_error("ceil_div: expected positive values, got numerator={}, denominator={}",
                numerator, denominator);
        exit(1);
    }
    
    return 1 + (numerator - 1) / denominator;
}

void plmem_malloc_host_mem(hostMemPtr *host_mem, size_t anchor_per_batch,
                           int range_grid_size, size_t buffer_size_long) {
#ifdef DEBUG_PRINT
    size_t host_mem_size; 
    host_mem_size = anchor_per_batch * (sizeof(int32_t) + sizeof(int32_t) + 
                    sizeof(int8_t) + sizeof(int32_t) + sizeof(int32_t) + sizeof(uint16_t));
    host_mem_size += range_grid_size * (sizeof(size_t) + sizeof(size_t) + sizeof(size_t));
    mm_gpu_log_info("Host Malloc Pinned Memory Size {:.2f} GB", (float)host_mem_size / OneG);
#endif

    // data array
    cudaMallocHost((void**)&host_mem->ax, anchor_per_batch * sizeof(int32_t));
    cudaMallocHost((void**)&host_mem->ay, anchor_per_batch * sizeof(int32_t));
    cudaMallocHost((void**)&host_mem->sid, anchor_per_batch * sizeof(int8_t));
    cudaMallocHost((void**)&host_mem->qspan, anchor_per_batch * sizeof(uint8_t));
    cudaMallocHost((void**)&host_mem->xrev, anchor_per_batch * sizeof(int32_t));
    cudaMallocHost((void**)&host_mem->f, anchor_per_batch * sizeof(int32_t));
    cudaMallocHost((void**)&host_mem->p, anchor_per_batch * sizeof(uint16_t));

    //index
    cudaMallocHost((void**)&host_mem->start_idx, range_grid_size * sizeof(size_t));
    cudaMallocHost((void**)&host_mem->read_end_idx, range_grid_size * sizeof(size_t));
    cudaMallocHost((void**)&host_mem->cut_start_idx, range_grid_size * sizeof(size_t));

    cudaMallocHost((void**)&host_mem->long_segs_num, sizeof(unsigned int));
    cudaCheck();
}

void plmem_malloc_long_mem(longMemPtr *long_mem, size_t buffer_size_long) {
#ifdef DEBUG_PRINT
    size_t host_mem_size; 
    host_mem_size =  buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t);
    host_mem_size += buffer_size_long * (sizeof(int32_t) + sizeof(uint16_t));
    mm_gpu_log_info("Host Malloc Pinned Memory Size {:.2f} GB (long seg)", (float)host_mem_size / OneG);
#endif
    // data array
    cudaMallocHost((void**)&long_mem->long_segs_og_idx, buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t));
    cudaMallocHost((void**)&long_mem->long_segs_buf_idx, buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t));
    cudaMallocHost((void**)&long_mem->f_long, buffer_size_long * sizeof(int32_t));
    cudaMallocHost((void**)&long_mem->p_long, buffer_size_long * sizeof(uint16_t));
    cudaMallocHost((void**)&long_mem->total_long_segs_num, sizeof(unsigned int));
    cudaMallocHost((void**)&long_mem->total_long_segs_n, sizeof(size_t));
    cudaCheck();
}

void plmem_free_host_mem(hostMemPtr *host_mem) { 
    cudaFreeHost(host_mem->ax);
    cudaFreeHost(host_mem->ay);
    cudaFreeHost(host_mem->sid);
    cudaFreeHost(host_mem->qspan);
    cudaFreeHost(host_mem->xrev);
    cudaFreeHost(host_mem->f);
    cudaFreeHost(host_mem->p);
    cudaFreeHost(host_mem->start_idx);
    cudaFreeHost(host_mem->read_end_idx);
    cudaFreeHost(host_mem->cut_start_idx);
    cudaFreeHost(host_mem->long_segs_num);
    cudaCheck();
}

void plmem_free_long_mem(longMemPtr *long_mem) { 
    cudaFreeHost(long_mem->long_segs_og_idx);
    cudaFreeHost(long_mem->long_segs_buf_idx);
    cudaFreeHost(long_mem->f_long);
    cudaFreeHost(long_mem->p_long);
    cudaFreeHost(long_mem->total_long_segs_num);
    cudaFreeHost(long_mem->total_long_segs_n);
    cudaCheck();
}

void plmem_malloc_device_mem(deviceMemPtr *dev_mem, size_t anchor_per_batch, int range_grid_size, int num_cut){
    // d_map: sort-order index for long segments, pre-allocated to max possible count
    cudaMalloc(&dev_mem->d_map, dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(unsigned));
    // data array
    cudaMalloc(&dev_mem->d_ax, anchor_per_batch * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_ay, anchor_per_batch * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_sid, anchor_per_batch * sizeof(int8_t));
    cudaMalloc(&dev_mem->d_qspan, anchor_per_batch * sizeof(uint8_t));
    cudaMalloc(&dev_mem->d_xrev, anchor_per_batch * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_range, anchor_per_batch * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_f, anchor_per_batch * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_p, anchor_per_batch * sizeof(uint16_t));

    //index
    cudaMalloc(&dev_mem->d_start_idx, range_grid_size * sizeof(size_t));
    cudaMalloc(&dev_mem->d_read_end_idx, range_grid_size * sizeof(size_t));
    cudaMalloc(&dev_mem->d_cut_start_idx, range_grid_size * sizeof(size_t));

    // cut
    cudaMalloc(&dev_mem->d_cut, num_cut * sizeof(size_t));
    cudaMalloc(&dev_mem->d_long_seg_count, sizeof(unsigned int));
    cudaMalloc(&dev_mem->d_long_seg, dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t));
    cudaMalloc(&dev_mem->d_long_seg_og, dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t));
    cudaMalloc(&dev_mem->d_mid_seg_count, sizeof(unsigned int));
    cudaMalloc(&dev_mem->d_mid_seg, num_cut/(score_kernel_config.mid_seg_cutoff + 1) * sizeof(seg_t));

    size_t gpu_free_mem, gpu_total_mem;
    cudaMemGetInfo(&gpu_free_mem, &gpu_total_mem);
#ifdef DEBUG_PRINT
        mm_gpu_log_info("GPU free mem: {:.2f} GB, total mem: {:.2f} GB (before alloc long seg buffer)", (float)gpu_free_mem / OneG, (float)gpu_total_mem / OneG);
#endif

    // long seg buffer
    cudaMalloc(&dev_mem->d_ax_long, dev_mem->buffer_size_long * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_ay_long, dev_mem->buffer_size_long  * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_sid_long, dev_mem->buffer_size_long  * sizeof(int8_t));
    cudaMalloc(&dev_mem->d_qspan_long, dev_mem->buffer_size_long * sizeof(uint8_t));
    cudaMalloc(&dev_mem->d_range_long, dev_mem->buffer_size_long * sizeof(int32_t));
    cudaMalloc(&dev_mem->d_total_n_long, sizeof(size_t));
    cudaMalloc(&dev_mem->d_f_long, sizeof(int32_t) * dev_mem->buffer_size_long);
    cudaMalloc(&dev_mem->d_p_long, sizeof(uint16_t) * dev_mem->buffer_size_long); 
    cudaCheck();
}

void plmem_free_device_mem(deviceMemPtr *dev_mem) { 
    cudaFree(dev_mem->d_ax);
    cudaFree(dev_mem->d_ay);
    cudaFree(dev_mem->d_sid);
    cudaFree(dev_mem->d_qspan);
    cudaFree(dev_mem->d_xrev);
    cudaFree(dev_mem->d_range);
    cudaFree(dev_mem->d_f);
    cudaFree(dev_mem->d_p);

    cudaFree(dev_mem->d_start_idx);
    cudaFree(dev_mem->d_read_end_idx);
    cudaFree(dev_mem->d_cut_start_idx);

    cudaFree(dev_mem->d_cut);
    cudaFree(dev_mem->d_long_seg);
    cudaFree(dev_mem->d_long_seg_count);
    cudaFree(dev_mem->d_mid_seg);
    cudaFree(dev_mem->d_mid_seg_count);

    cudaFree(dev_mem->d_long_seg_og);
    cudaFree(dev_mem->d_map);
    cudaFree(dev_mem->d_ax_long);
    cudaFree(dev_mem->d_ay_long);
    cudaFree(dev_mem->d_sid_long);
    cudaFree(dev_mem->d_qspan_long);
    cudaFree(dev_mem->d_range_long);
    cudaFree(dev_mem->d_total_n_long);
    cudaFree(dev_mem->d_f_long);
    cudaFree(dev_mem->d_p_long);
    cudaCheck();
}


/**
 * Input
 *  reads[]:    array
 *  n_reads
 *  config:     range kernel configuartions
 * Output
 *  *host_mem   populate host_mem
*/
void plmem_reorg_input_arr(const gpu_chain_ctx_t *ctx,
                           chain_read_t *reads, int n_read,
                           hostMemPtr *host_mem, range_kernel_config_t config) {
    (void)ctx;  // ctx threading is mechanical for this commit; kernel configs move onto ctx in a later commit
    size_t total_n = 0, cut_num = 0;
    size_t griddim = 0;

#ifdef DEBUG_VERBOSE
    mm_log_debug("plmem_reorg_input_arr: n_read={}, config.anchor_per_block={}, config.blockdim={}",
            n_read, config.anchor_per_block, config.blockdim);
#endif

    host_mem->size = n_read;
    for (int i = 0; i < n_read; i++) {
        total_n += reads[i].n;
    }
    host_mem->total_n = total_n;

#ifdef DEBUG_VERBOSE
    mm_log_debug("plmem_reorg_input_arr: total_n={}", total_n);
#endif

    size_t idx = 0;
    for (int i = 0; i < n_read; i++) {
        int n = reads[i].n;
        // Skip reads with no anchors (can occur if no seeds found or filtering removed all anchors)
        if (n <= 0) continue;
        
        int block_num = ceil_div(n, config.anchor_per_block);

        host_mem->start_idx[griddim] = idx;
        size_t end_idx = idx + config.anchor_per_block;
        host_mem->read_end_idx[griddim] = idx + n;
        host_mem->cut_start_idx[griddim] = cut_num;
        
        // Process full blocks (all except the last)
        for (int j = 1; j < block_num; j++) {
            // Each full block has exactly (anchor_per_block / blockdim) segments
            cut_num += config.anchor_per_block / config.blockdim;
            host_mem->start_idx[griddim + j] = end_idx;
            end_idx = host_mem->start_idx[griddim + j] + config.anchor_per_block;
            host_mem->read_end_idx[griddim + j] = idx + n;
            host_mem->cut_start_idx[griddim + j] = cut_num;
        }
        
        // Process the last block (may be partial) using ceiling division
        int remaining_anchors = n - (block_num - 1) * config.anchor_per_block;
        int last_block_cuts = ceil_div(remaining_anchors, config.blockdim);
        cut_num += last_block_cuts;

#ifdef DEBUG_VERBOSE
        mm_log_debug("plmem_reorg_input_arr: read {}: n={}, block_num={}, remaining={}, cuts_added={}, griddim={}, cut_num={}",
                i, n, block_num, remaining_anchors, last_block_cuts, griddim, cut_num);
#endif

        griddim += block_num;
        
        for (int j = 0; j < n; j++) {
            host_mem->ax[idx] = (int32_t)reads[i].a[j].x;
            host_mem->ay[idx] = (int32_t)reads[i].a[j].y;
            host_mem->sid[idx] = (reads[i].a[j].y & MM_SEED_SEG_MASK) >> MM_SEED_SEG_SHIFT;
            host_mem->qspan[idx] = (reads[i].a[j].y >> 32) & 0xff;  // q_span for scoring
            host_mem->xrev[idx] = reads[i].a[j].x >> 32;
            ++idx;
        }
    }
    host_mem->cut_num = cut_num;
    host_mem->griddim = griddim;

#ifdef DEBUG_VERBOSE
    mm_log_debug("plmem_reorg_input_arr: FINAL cut_num={}, griddim={}", cut_num, griddim);
#endif
}

void plmem_async_h2d_short_memcpy(gpu_worker_t* worker, size_t uid) {
    hostMemPtr *host_mem = &worker->host_mems[uid];
    deviceMemPtr *dev_mem = &worker->dev_mem;
    cudaStream_t *stream = &worker->cudastream;
    cudaMemcpyAsync(dev_mem->d_ax, host_mem->ax,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_ay, host_mem->ay,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_sid, host_mem->sid,
                    sizeof(int8_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_qspan, host_mem->qspan,
                    sizeof(uint8_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_xrev, host_mem->xrev,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_start_idx, host_mem->start_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_read_end_idx, host_mem->read_end_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_cut_start_idx, host_mem->cut_start_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemsetAsync(dev_mem->d_cut, 0xff,
                    sizeof(size_t) * host_mem->cut_num, *stream);
    cudaMemsetAsync(dev_mem->d_f, 0, sizeof(int32_t) * host_mem->total_n,
                    *stream);
    cudaMemsetAsync(dev_mem->d_p, 0, sizeof(uint16_t) * host_mem->total_n,
                    *stream);
    cudaCheck();
    dev_mem->total_n = host_mem->total_n;
    dev_mem->num_cut = host_mem->cut_num;
    dev_mem->size = host_mem->size;
    dev_mem->griddim = host_mem->griddim;
}

void plmem_async_h2d_memcpy(gpu_worker_t* worker) {
    size_t uid = 0;
    hostMemPtr *host_mem = &worker->host_mems[uid];
    deviceMemPtr *dev_mem = &worker->dev_mem;
    cudaStream_t *stream = &worker->cudastream;
    cudaMemcpyAsync(dev_mem->d_ax, host_mem->ax,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_ay, host_mem->ay,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_sid, host_mem->sid,
                    sizeof(int8_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_qspan, host_mem->qspan,
                    sizeof(uint8_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_xrev, host_mem->xrev,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_start_idx, host_mem->start_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_read_end_idx, host_mem->read_end_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemcpyAsync(dev_mem->d_cut_start_idx, host_mem->cut_start_idx,
                    sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice,
                    *stream);
    cudaMemsetAsync(dev_mem->d_cut, 0xff,
                    sizeof(size_t) * host_mem->cut_num, *stream);
    cudaMemsetAsync(dev_mem->d_f, 0, sizeof(int32_t) * host_mem->total_n,
                    *stream);
    cudaMemsetAsync(dev_mem->d_p, 0, sizeof(uint16_t) * host_mem->total_n,
                    *stream);
    cudaCheck();
    dev_mem->total_n = host_mem->total_n;
    dev_mem->num_cut = host_mem->cut_num;
    dev_mem->size = host_mem->size;
    dev_mem->griddim = host_mem->griddim;
}

void plmem_sync_h2d_memcpy(hostMemPtr *host_mem, deviceMemPtr *dev_mem) {
    cudaMemcpy(dev_mem->d_ax, host_mem->ax, sizeof(int32_t) * host_mem->total_n,
               cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_ay, host_mem->ay, sizeof(int32_t) * host_mem->total_n,
               cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_sid, host_mem->sid, sizeof(int8_t) * host_mem->total_n,
               cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_qspan, host_mem->qspan, sizeof(uint8_t) * host_mem->total_n,
               cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_xrev, host_mem->xrev,
               sizeof(int32_t) * host_mem->total_n, cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_start_idx, host_mem->start_idx,
               sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_read_end_idx, host_mem->read_end_idx,
               sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice);
    cudaMemcpy(dev_mem->d_cut_start_idx, host_mem->cut_start_idx,
               sizeof(size_t) * host_mem->griddim, cudaMemcpyHostToDevice);
    cudaMemset(dev_mem->d_cut, 0xff, sizeof(size_t) * host_mem->cut_num);
    dev_mem->total_n = host_mem->total_n;
    dev_mem->num_cut = host_mem->cut_num;
    dev_mem->size = host_mem->size;
    dev_mem->griddim = host_mem->griddim;
    cudaCheck();
}

void plmem_async_d2h_memcpy(gpu_worker_t *worker) {
    size_t uid = 0;
    hostMemPtr *host_mem = &worker->host_mems[uid];
    longMemPtr *long_mem = &worker->long_mem;
    deviceMemPtr *dev_mem = &worker->dev_mem;
    cudaStream_t *stream = &worker->cudastream;
    cudaMemcpyAsync(host_mem->f, dev_mem->d_f,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyDeviceToHost,
                    *stream);
    cudaMemcpyAsync(host_mem->p, dev_mem->d_p,
                    sizeof(uint16_t) * host_mem->total_n,
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->long_segs_og_idx, dev_mem->d_long_seg_og,
                    dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t),
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->long_segs_buf_idx, dev_mem->d_long_seg,
                    dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t),
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(host_mem->long_segs_num, dev_mem->d_long_seg_count,
                    sizeof(unsigned int), cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->f_long, dev_mem->d_f_long, sizeof(int32_t)*dev_mem->buffer_size_long,
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->p_long, dev_mem->d_p_long, sizeof(uint16_t)*dev_mem->buffer_size_long,
                    cudaMemcpyDeviceToHost, *stream);
    cudaCheck();
}

void plmem_async_d2h_short_memcpy(gpu_worker_t *worker, size_t uid) {
    hostMemPtr *host_mem = &worker->host_mems[uid];
    deviceMemPtr *dev_mem = &worker->dev_mem;
    cudaStream_t *stream = &worker->cudastream;
    cudaMemcpyAsync(host_mem->f, dev_mem->d_f,
                    sizeof(int32_t) * host_mem->total_n, cudaMemcpyDeviceToHost,
                    *stream);
    cudaMemcpyAsync(host_mem->p, dev_mem->d_p,
                    sizeof(uint16_t) * host_mem->total_n,
                    cudaMemcpyDeviceToHost, *stream);
    // copy back d_long_seg_count to long_segs_num, this is an accumulative value
    cudaMemcpyAsync(host_mem->long_segs_num, dev_mem->d_long_seg_count,
                    sizeof(unsigned int), cudaMemcpyDeviceToHost, *stream);
    cudaCheck();
    
#ifdef DEBUG_VERBOSE
    // Sync and check scores after copy
    cudaStreamSynchronize(*stream);
    if (host_mem->total_n > 0) {
        mm_log_debug("GPU Scores after D2H copy (uid={}, total_n={}):", uid, host_mem->total_n);
        char score_buf[256];
        int pos = 0;
        pos = snprintf(score_buf, sizeof(score_buf), "  First 10 scores:");
        for (size_t i = 0; i < host_mem->total_n && i < 10; i++) {
            pos += snprintf(score_buf + pos, sizeof(score_buf) - pos, " %d", host_mem->f[i]);
        }
        mm_log_debug("{}", score_buf);
        if (host_mem->total_n > 10) {
            pos = snprintf(score_buf, sizeof(score_buf), "  Last 10 scores:");
            for (size_t i = (host_mem->total_n > 10 ? host_mem->total_n - 10 : 0); i < host_mem->total_n; i++) {
                pos += snprintf(score_buf + pos, sizeof(score_buf) - pos, " %d", host_mem->f[i]);
            }
            mm_log_debug("{}", score_buf);
        }
    }
#endif
}

void plmem_async_d2h_long_memcpy(gpu_worker_t *worker) {
    size_t uid = 0;
    longMemPtr *long_mem = &worker->long_mem;
    deviceMemPtr *dev_mem = &worker->dev_mem;
    cudaStream_t *stream = &worker->cudastream;
    cudaMemcpyAsync(long_mem->long_segs_og_idx, dev_mem->d_long_seg_og,
                    dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t),
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->long_segs_buf_idx, dev_mem->d_long_seg,
                    dev_mem->buffer_size_long / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit) * sizeof(seg_t),
                    cudaMemcpyDeviceToHost, *stream);
    // cudaMemcpyAsync(&long_mem->total_long_segs_num, dev_mem->d_long_seg_count,
    //                 sizeof(unsigned int), cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->f_long, dev_mem->d_f_long, sizeof(int32_t)*dev_mem->buffer_size_long,
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->p_long, dev_mem->d_p_long, sizeof(uint16_t)*dev_mem->buffer_size_long,
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->total_long_segs_n, dev_mem->d_total_n_long, sizeof(size_t),
                    cudaMemcpyDeviceToHost, *stream);
    cudaMemcpyAsync(long_mem->total_long_segs_num, dev_mem->d_long_seg_count, sizeof(unsigned int),
                    cudaMemcpyDeviceToHost, *stream);
    cudaCheck();
}

void plmem_sync_d2h_memcpy(hostMemPtr *host_mem, deviceMemPtr *dev_mem){
    cudaMemcpy(host_mem->f, dev_mem->d_f, sizeof(int32_t) * host_mem->total_n,
               cudaMemcpyDeviceToHost);
    cudaMemcpy(host_mem->p, dev_mem->d_p, sizeof(uint16_t) * host_mem->total_n,
               cudaMemcpyDeviceToHost);
    cudaCheck();
}

//////////////////// Initialization and Cleanup ////////////////////////
gpu_chain_ctx_t g_gpu_chain_ctx;

#include "cJSON.h"
cJSON *plmem_parse_gpu_config(const char filename[]){
    // read json file to cstring
    char *buffer = 0;
    long length;
    FILE *f = fopen(filename, "rb");

    if (f) {
        fseek(f, 0, SEEK_END);
        length = ftell(f);
        fseek(f, 0, SEEK_SET);
        buffer = (char*)malloc(length);
        if (buffer) {
            fread(buffer, 1, length, f);
        }
        fclose(f);
    }

    if (!buffer) {
        mm_log_error("fail to open gpu config file {}", filename);
        exit(1);
    }

    cJSON *json = cJSON_Parse(buffer);
    if (!json) {
        const char *error_ptr = cJSON_GetErrorPtr();
        if (error_ptr != NULL) {
            mm_log_error("cJSON error before {}", error_ptr);
        }
        exit(1);
    }

    return json;
}

int get_json_int(cJSON *json, const char name[]) {
    cJSON *elt = cJSON_GetObjectItem(json, name);
    if (!cJSON_IsNumber(elt)) {
        mm_log_error("cJSON error failed to get field {}", name);
        exit(1);
    }
    return elt->valueint;
}

void plmem_config_kernels(cJSON *json) {
    cJSON *range_config_json = cJSON_GetObjectItem(json, "range_kernel");
    range_kernel_config.blockdim = get_json_int(range_config_json, "blockdim");
    range_kernel_config.cut_check_anchors =
        get_json_int(range_config_json, "cut_check_anchors");
    range_kernel_config.anchor_per_block =
        get_json_int(range_config_json, "anchor_per_block");

    // Validate configuration constraints
    if (range_kernel_config.blockdim <= 0) {
        mm_log_error("[gpu config] range_kernel:blockdim must be positive, got {}",
                range_kernel_config.blockdim);
        exit(1);
    }
    if (range_kernel_config.anchor_per_block <= 0) {
        mm_log_error("[gpu config] range_kernel:anchor_per_block must be positive, got {}",
                range_kernel_config.anchor_per_block);
        exit(1);
    }
    if (range_kernel_config.anchor_per_block % range_kernel_config.blockdim != 0) {
        mm_log_warn("[gpu config] anchor_per_block ({}) is not evenly divisible by blockdim ({}). "
                "This may cause uneven workload distribution across GPU threads.",
                range_kernel_config.anchor_per_block, range_kernel_config.blockdim);
    }

    cJSON *score_config_json = cJSON_GetObjectItem(json, "score_kernel");
    cudaDeviceProp device_prop;
    cudaGetDeviceProperties(&device_prop, 0);
    score_kernel_config.short_blockdim = device_prop.warpSize;
    score_kernel_config.long_blockdim = device_prop.maxThreadsPerBlock;
    score_kernel_config.mid_blockdim =
        get_json_int(score_config_json, "mid_blockdim");
    score_kernel_config.short_griddim =
        get_json_int(score_config_json, "short_griddim");
    score_kernel_config.long_griddim =
        get_json_int(score_config_json, "long_griddim");
    score_kernel_config.mid_griddim =
        get_json_int(score_config_json, "mid_griddim");
    score_kernel_config.long_seg_cutoff =
        get_json_int(score_config_json, "long_seg_cutoff");
    score_kernel_config.mid_seg_cutoff =
        get_json_int(score_config_json, "mid_seg_cutoff");
    score_kernel_config.cut_unit = range_kernel_config.blockdim;
    score_kernel_config.micro_batch = 
        get_json_int(score_config_json, "micro_batch");
    if (score_kernel_config.micro_batch > MAX_MICRO_BATCH) {
        mm_log_error("[gpu config] score_kernel:micro_batch should be less than {}"
                " or recompile with MAX_MICRO_BATCH=%d"
                , MAX_MICRO_BATCH, score_kernel_config.micro_batch);
        exit(1);
    }
    
}

void plmem_config_stream(size_t *max_range_grid_, size_t *max_num_cut_, size_t max_total_n, size_t max_read, size_t min_n){
    size_t max_range_grid, max_num_cut;
    max_range_grid =
        (max_total_n - 1) / range_kernel_config.anchor_per_block + 1 + max_read;
    max_num_cut = (max_total_n - 1) / range_kernel_config.blockdim + 1 + max_read;
    *max_range_grid_ = max_range_grid;
    *max_num_cut_ = max_num_cut;

    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);
    cudaCheck();

    if (*max_range_grid_ > prop.maxGridSize[0]) {
        mm_log_error("Invalid memory config");
        exit(1);
    }

}


template <bool is_blooking = false>
void plmem_config_batch(cJSON *json, int *num_stream_,
                         int *min_n_, size_t *max_total_n_,
                         int *max_read_, size_t *long_seg_buffer_size_) {
    if (is_blooking) 
        *num_stream_ = 16;
    else
        *num_stream_ = get_json_int(json, "num_streams");

    size_t min_anchors = get_json_int(json, "min_n");
    *min_n_ = min_anchors;

    /* If Use define max_total_n & max_read */
    // FIXME: this is limited by int32max
    cJSON *max_total_n_json = cJSON_GetObjectItem(json, "max_total_n"); 
    cJSON *max_read_json = cJSON_GetObjectItem(json, "max_read");
    cJSON *long_seg_buffer_size_json = cJSON_GetObjectItem(json, "long_seg_buffer_size");
    if (max_total_n_json && max_read_json){
        *max_total_n_ = (size_t) max_total_n_json->valuedouble;
        *max_read_ = max_read_json->valueint;
        *long_seg_buffer_size_ = long_seg_buffer_size_json->valueint;
        return;
    }

    /* Determine configuration smartly */
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);

    size_t avail_mem_per_stream = (prop.totalGlobalMem / *num_stream_ ) * 0.9;

    // memory per anchor = (ax + ay + range + f + p) + (start_idx + read_end_idx
    // + cut_start_idx) + cut + long_seg size: F1 = ax + ay + range + f + p; F2
    // = start_idx + read_end_idx + cut_start_idx; F3 = cut; F4 = long_seg
    int F1 = 8 + 8 + 4 + 4 + 2, F2 = 8 + 8 + 8, F3 = 8, F4 = 16;
    // TODO: define these data types

    // max iteration of each block, must be an integer
    // int max_it =
    //     range_kernel_config.anchor_per_block / range_kernel_config.blockdim;
    // int blockdim = range_kernel_config.blockdim;

    // g = max_grid_size
    // g * F2 + g * blockdim * max_it * F1 + max_cut * F3 + max_cut/2 * F4 <
    // mem_per_stream max_cut = g * max_it
    /*
    size_t cost_per_anchor = F1;
    size_t cost_per_grid = F2;
    size_t cost_per_cut = F3 + F4 / 2;
    */
    size_t avg_read_n = get_json_int(json, "avg_read_n");

    /**
     * Assume max_total_n = max_read * avg_read_n
     * max_grid = max_total_n / range.anchor_per_block + max_read
     *          = max_read *( avg_read_n / anchor_per_block + 1)
     * max_cut  = max_total_n / range.blockdim + max_read
     *          = max_read * ( avg_read_n / blockdim + 1)
     * total_mem = max_grid * cost_per_grid + max_cut * cost_per_cut + max_total_n * cost_per_anchor
     */

    float grid_cost_per_read =
        (avg_read_n / (float)range_kernel_config.anchor_per_block + 1) * F2;
    float cut_cost_per_read =
        (avg_read_n / (float)range_kernel_config.blockdim + 1) * (F3 + F4 / 2);
    *max_read_ = floor(avail_mem_per_stream /
                 (grid_cost_per_read + cut_cost_per_read + F1 * avg_read_n));
    *max_total_n_ = *max_read_ * avg_read_n;
}

// intialize and config kernels for gpu blocking setup
void plmem_initialize(size_t *max_total_n_, int *max_read_,
                      int *min_anchors_) {
#ifndef GPU_CONFIG
    cJSON *json = plmem_parse_gpu_config("gpu/gpu_config.json");
#else 
    cJSON *json = plmem_parse_gpu_config(GPU_CONFIG);
#endif
    plmem_config_kernels(json);
    int num_streams;
    size_t buffer_size_long;
    plmem_config_batch<true>(json, &num_streams, min_anchors_, max_total_n_,
                             max_read_, &buffer_size_long);
}

// Parse a GPU config JSON file into a gpu_stream_config_t struct
gpu_stream_config_t plmem_parse_stream_config(const char* gpu_config_file) {
    gpu_stream_config_t config;
    memset(&config, 0, sizeof(config));

    cJSON *json = plmem_parse_gpu_config(gpu_config_file);

    // batch config
    config.min_n = get_json_int(json, "min_n");

    cJSON *max_total_n_json = cJSON_GetObjectItem(json, "max_total_n");
    cJSON *max_read_json = cJSON_GetObjectItem(json, "max_read");
    cJSON *long_seg_buffer_size_json = cJSON_GetObjectItem(json, "long_seg_buffer_size");
    if (max_total_n_json && max_read_json) {
        config.max_total_n = (size_t)max_total_n_json->valuedouble;
        config.max_read = max_read_json->valueint;
        config.long_seg_buffer_size = long_seg_buffer_size_json ? long_seg_buffer_size_json->valueint : 0;
    }

    cJSON *avg_read_n_json = cJSON_GetObjectItem(json, "avg_read_n");
    if (avg_read_n_json && cJSON_IsNumber(avg_read_n_json)) {
        config.avg_read_n = (size_t)avg_read_n_json->valueint;
    }

    // range kernel config
    cJSON *range_json = cJSON_GetObjectItem(json, "range_kernel");
    config.range_blockdim = get_json_int(range_json, "blockdim");
    config.range_cut_check_anchors = get_json_int(range_json, "cut_check_anchors");
    config.range_anchor_per_block = get_json_int(range_json, "anchor_per_block");

    // score kernel config
    cJSON *score_json = cJSON_GetObjectItem(json, "score_kernel");
    config.score_micro_batch = get_json_int(score_json, "micro_batch");
    config.score_mid_blockdim = get_json_int(score_json, "mid_blockdim");
    config.score_short_griddim = get_json_int(score_json, "short_griddim");
    config.score_long_griddim = get_json_int(score_json, "long_griddim");
    config.score_mid_griddim = get_json_int(score_json, "mid_griddim");
    config.score_long_seg_cutoff = get_json_int(score_json, "long_seg_cutoff");
    config.score_mid_seg_cutoff = get_json_int(score_json, "mid_seg_cutoff");

    cJSON_Delete(json);
    return config;
}

// Apply a gpu_stream_config_t to the global kernel config variables
static void plmem_apply_stream_config(const gpu_stream_config_t* config) {
    // range kernel
    range_kernel_config.blockdim = config->range_blockdim;
    range_kernel_config.cut_check_anchors = config->range_cut_check_anchors;
    range_kernel_config.anchor_per_block = config->range_anchor_per_block;

    // Validate range config
    if (range_kernel_config.blockdim <= 0) {
        mm_log_error("[gpu config] range_kernel:blockdim must be positive, got {}",
                range_kernel_config.blockdim);
        exit(1);
    }
    if (range_kernel_config.anchor_per_block <= 0) {
        mm_log_error("[gpu config] range_kernel:anchor_per_block must be positive, got {}",
                range_kernel_config.anchor_per_block);
        exit(1);
    }
    if (range_kernel_config.anchor_per_block % range_kernel_config.blockdim != 0) {
        mm_log_warn("[gpu config] anchor_per_block ({}) is not evenly divisible by blockdim ({}). "
                "This may cause uneven workload distribution across GPU threads.",
                range_kernel_config.anchor_per_block, range_kernel_config.blockdim);
    }

    // score kernel
    cudaDeviceProp device_prop;
    cudaGetDeviceProperties(&device_prop, 0);
    score_kernel_config.short_blockdim = device_prop.warpSize;
    score_kernel_config.long_blockdim = device_prop.maxThreadsPerBlock;
    score_kernel_config.mid_blockdim = config->score_mid_blockdim;
    score_kernel_config.short_griddim = config->score_short_griddim;
    score_kernel_config.long_griddim = config->score_long_griddim;
    score_kernel_config.mid_griddim = config->score_mid_griddim;
    score_kernel_config.long_seg_cutoff = config->score_long_seg_cutoff;
    score_kernel_config.mid_seg_cutoff = config->score_mid_seg_cutoff;
    score_kernel_config.cut_unit = range_kernel_config.blockdim;
    score_kernel_config.micro_batch = config->score_micro_batch;
    if (score_kernel_config.micro_batch > MAX_MICRO_BATCH) {
        mm_log_error("[gpu config] score_kernel:micro_batch should be less than {}"
                " or recompile with MAX_MICRO_BATCH=%d"
                , MAX_MICRO_BATCH, score_kernel_config.micro_batch);
        exit(1);
    }
}

// Derive batch sizes from a gpu_stream_config_t (non-blocking path)
static void plmem_derive_batch_from_config(const gpu_stream_config_t* config,
                                           int n_workers, int *min_n_,
                                           size_t *max_total_n_, int *max_read_,
                                           size_t *long_seg_buffer_size_) {
    *min_n_ = config->min_n;

    // If explicit sizes provided, divide by n_workers so each worker gets
    // a fair share of GPU memory instead of the full config value.
    if (config->max_total_n > 0 && config->max_read > 0) {
        *max_total_n_ = config->max_total_n / n_workers;
        *max_read_ = config->max_read / n_workers;
        *long_seg_buffer_size_ = config->long_seg_buffer_size / n_workers;
        return;
    }

    // Auto-detect from GPU memory
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);
    size_t avail_mem_per_stream = (prop.totalGlobalMem / n_workers) * 0.9;
    int F1 = 8 + 8 + 4 + 4 + 2, F2 = 8 + 8 + 8, F3 = 8, F4 = 16;
    size_t avg_read_n = config->avg_read_n;

    float grid_cost_per_read =
        (avg_read_n / (float)range_kernel_config.anchor_per_block + 1) * F2;
    float cut_cost_per_read =
        (avg_read_n / (float)range_kernel_config.blockdim + 1) * (F3 + F4 / 2);
    *max_read_ = floor(avail_mem_per_stream /
                 (grid_cost_per_read + cut_cost_per_read + F1 * avg_read_n));
    *max_total_n_ = *max_read_ * avg_read_n;
}

// initialize global gpu_chain_ctx from a config struct
void plmem_stream_initialize(size_t *max_total_n_,
                             int *max_read_, int *min_anchors_,
                             const gpu_stream_config_t* config, int n_threads,
                             int n_gpu_workers) {

    int n_workers = n_gpu_workers > 0 ? n_gpu_workers : (n_threads > 1 ? 2 : 1);
    if (n_workers > n_threads) n_workers = n_threads;  // no more workers than threads
    size_t max_anchors_stream, max_range_grid, max_num_cut, long_seg_buffer_size;

    plmem_apply_stream_config(config);
    size_t gpu_free_mem, gpu_total_mem;
    cudaMemGetInfo(&gpu_free_mem, &gpu_total_mem);

    plmem_derive_batch_from_config(config, n_workers, min_anchors_,
                                   &max_anchors_stream, max_read_,
                                   &long_seg_buffer_size);
    plmem_config_stream(&max_range_grid, &max_num_cut, max_anchors_stream,
                        *max_read_, *min_anchors_);

    g_gpu_chain_ctx.n_workers = n_workers;

    g_gpu_chain_ctx.workers = new gpu_worker_t[n_workers];
#ifdef DEBUG_PRINT
    mm_gpu_log_info("max anchors per stream: {}, max range grid {} "
            "max_num_cut {} long_seg_buffer_size {}",
            max_anchors_stream, max_range_grid, max_num_cut,
            long_seg_buffer_size);
#endif  // DEBUG_PRINT

    for (int i = 0; i < n_workers; i++) {
        gpu_worker_t *w = &g_gpu_chain_ctx.workers[i];
        w->busy = false;
#ifdef DEBUG_PRINT
        memset(w->kernel_mem_usage, 0, sizeof(w->kernel_mem_usage));
        memset(w->kernel_throughput, 0, sizeof(w->kernel_throughput));
#endif
        cudaStreamCreate(&w->cudastream);
        cudaEventCreate(&w->stopevent);
        cudaEventCreate(&w->startevent);
        cudaEventCreate(&w->long_kernel_event);
        cudaCheck();
        w->dev_mem.buffer_size_long = long_seg_buffer_size;
        // one worker has multiple host mems
        for (int j = 0; j < score_kernel_config.micro_batch; j++) {
            plmem_malloc_host_mem(&w->host_mems[j], max_anchors_stream,
                              max_range_grid, long_seg_buffer_size);
            cudaEventCreate(&w->short_kernel_start_event[j]);
            cudaEventCreate(&w->short_kernel_stop_event[j]);
        }
        // one worker has one long mem and one device mem
        plmem_malloc_long_mem(&w->long_mem, long_seg_buffer_size);
        plmem_malloc_device_mem(&w->dev_mem, max_anchors_stream,
                                max_range_grid, max_num_cut);
        // Pre-allocate scratch buffers for long-seg sorting
        w->max_long_segs = long_seg_buffer_size / (score_kernel_config.long_seg_cutoff * score_kernel_config.cut_unit);
        w->long_segs_scratch = (seg_t*)malloc(w->max_long_segs * sizeof(seg_t));
        w->map_scratch = (unsigned*)malloc(w->max_long_segs * sizeof(unsigned));
        w->sort_scratch = malloc(w->max_long_segs * sizeof(std::pair<size_t,unsigned>));
        cudaMemset(w->dev_mem.d_long_seg_count, 0, sizeof(unsigned int));
        cudaMemset(w->dev_mem.d_mid_seg_count, 0, sizeof(unsigned int));
        cudaMemset(w->dev_mem.d_total_n_long, 0, sizeof(size_t));
        cudaCheck();
    }

cudaMemGetInfo(&gpu_free_mem, &gpu_total_mem);
#ifdef DEBUG_PRINT
        mm_gpu_log_info("GPU free mem: {:.2f} GB, total mem: {:.2f} GB", (float)gpu_free_mem / OneG, (float)gpu_total_mem / OneG);
#endif

    *max_total_n_ = max_anchors_stream * score_kernel_config.micro_batch;
    *max_read_ = *max_read_ * score_kernel_config.micro_batch;

    g_gpu_chain_ctx.max_anchors_per_worker = max_anchors_stream;
    g_gpu_chain_ctx.max_range_grid = max_range_grid;
    g_gpu_chain_ctx.max_num_cut = max_num_cut;
    g_gpu_chain_ctx.long_seg_buffer_size = long_seg_buffer_size;

    // Initialize worker pool
    g_gpu_chain_ctx.n_threads = n_threads;
    g_gpu_chain_ctx.thread_worker_map = new int[n_threads];
    for (int i = 0; i < n_threads; i++)
        g_gpu_chain_ctx.thread_worker_map[i] = -1;
    pthread_mutex_init(&g_gpu_chain_ctx.pool_mutex, NULL);
    pthread_cond_init(&g_gpu_chain_ctx.pool_cond, NULL);

    mm_log_info("[gpu] Worker pool: {} GPU workers for {} threads", n_workers, n_threads);
    cudaCheck();
}

void plmem_stream_cleanup() {
    for (int i = 0; i < g_gpu_chain_ctx.n_workers; i++) {
        gpu_worker_t *w = &g_gpu_chain_ctx.workers[i];
        cudaStreamDestroy(w->cudastream);
        cudaEventDestroy(w->stopevent);
        cudaEventDestroy(w->startevent);
        cudaEventDestroy(w->long_kernel_event);
        cudaCheck();
        // free multiple host mems
        for (int j = 0; j < score_kernel_config.micro_batch; j++) {
            plmem_free_host_mem(&w->host_mems[j]);
        }
        plmem_free_long_mem(&w->long_mem);
        plmem_free_device_mem(&w->dev_mem);
        free(w->long_segs_scratch);
        free(w->map_scratch);
        free(w->sort_scratch);
    }
    delete[] g_gpu_chain_ctx.workers;
    delete[] g_gpu_chain_ctx.thread_worker_map;
    pthread_mutex_destroy(&g_gpu_chain_ctx.pool_mutex);
    pthread_cond_destroy(&g_gpu_chain_ctx.pool_cond);
}

/**
 * Acquire a GPU worker for the given thread.
 * If the thread already holds a worker, returns it immediately.
 * Otherwise blocks until a worker becomes available.
 * Returns the worker index.
 */
int plmem_pool_acquire(gpu_chain_ctx_t *ctx, int tid) {
    pthread_mutex_lock(&ctx->pool_mutex);

    // Already holding a worker?
    if (ctx->thread_worker_map[tid] >= 0) {
        int wid = ctx->thread_worker_map[tid];
        pthread_mutex_unlock(&ctx->pool_mutex);
        return wid;
    }

    // Find a free worker (not assigned to any thread)
    while (true) {
        for (int w = 0; w < ctx->n_workers; w++) {
            bool taken = false;
            for (int t = 0; t < ctx->n_threads; t++) {
                if (ctx->thread_worker_map[t] == w) {
                    taken = true;
                    break;
                }
            }
            if (!taken) {
                ctx->thread_worker_map[tid] = w;
                pthread_mutex_unlock(&ctx->pool_mutex);
                return w;
            }
        }
        // No free worker — wait for one to be released
        pthread_cond_wait(&ctx->pool_cond, &ctx->pool_mutex);
    }
}

/**
 * Release the GPU worker held by the given thread back to the pool.
 * Signals waiting threads that a worker is available.
 */
void plmem_pool_release(gpu_chain_ctx_t *ctx, int tid) {
    pthread_mutex_lock(&ctx->pool_mutex);
    ctx->thread_worker_map[tid] = -1;
    pthread_cond_signal(&ctx->pool_cond);
    pthread_mutex_unlock(&ctx->pool_mutex);
}
