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

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <assert.h>
#include "plscore.cuh"
#include "hipify.cuh"
#include "mm_log.h"

/* 

Parallel chaining helper functions with CUDA

*/

__constant__ Misc misc;
__constant__ int long_seg_cutoff;
__constant__ int mid_seg_cutoff;
// __device__ curr_long_segid removed in commit 5 (AIOSS-4546). The work-
// stealing counter is now per-worker (deviceMemPtr::d_long_segid), zeroed
// via cudaMemsetAsync before each long-kernel launch. score_generation_long_map
// adds gridDim.x to its atomic returns to recover the original "start at
// gridDim.x" dispatch range.

/* arithmetic functions begin */

// Matches CPU mg_log2() from misc.h - polynomial approximation using IEEE 754 representation
__device__ static inline float cuda_mg_log2(float x) // NB: this doesn't work when x<2
{
    union { float f; uint32_t i; } z = { x };
    float log_2 = ((z.i >> 23) & 255) - 128;
    z.i &= ~(255 << 23);
    z.i += 127 << 23;
    log_2 += (-0.34484843f * z.f + 2.02466578f) * z.f - 0.67487759f;
    return log_2;
}

inline __device__ int32_t comput_sc(const int32_t ai_x, const int32_t ai_y, const int32_t aj_x, const int32_t aj_y,
                                const int32_t sidi,  const int32_t sidj,
                                const int32_t q_span,  // actual q_span from anchor, not hardcoded
                                const int32_t max_dist_x, const int32_t max_dist_y,
                                const int32_t bw, const float chn_pen_gap,
                                const float chn_pen_skip, const int is_cdna, const int n_seg) {
    // Match CPU logic from lchain.c:comput_sc exactly
    const int32_t dq = ai_y - aj_y;
    if (dq <= 0 || dq > max_dist_x) return INT32_MIN;
    const int32_t dr = ai_x - aj_x;

    // Cache repeated comparisons for better performance
    const bool same_seg = (sidi == sidj);  // same segment ID
    const bool diff_seg = !same_seg;
    const bool dr_gt_dq = (dr > dq);
    const bool dr_eq_0 = (dr == 0);

    if (same_seg && (dr_eq_0 || dq > max_dist_y)) return INT32_MIN;
    const int32_t dd = dr_gt_dq ? dr - dq : dq - dr;  // abs(dr - dq)
    if (same_seg && dd > bw) return INT32_MIN;
    if (n_seg > 1 && !is_cdna && same_seg && dr > max_dist_y) return INT32_MIN;

    const int32_t dg = dr < dq ? dr : dq;
    int32_t sc = q_span < dg ? q_span : dg;

    if (dd || dg > q_span) {
        float lin_pen, log_pen;
        lin_pen = chn_pen_gap * (float)dd + chn_pen_skip * (float)dg;
        log_pen = dd >= 1 ? cuda_mg_log2(dd + 1) : 0.0f;  // Match CPU mg_log2
        if (is_cdna || diff_seg) {
            if (diff_seg && dr_eq_0)
                ++sc;  // minor bonus for overlapping paired ends
            else if (dr_gt_dq || diff_seg)
                sc -= (int)(lin_pen < log_pen ? lin_pen : log_pen);  // deletion or jump
            else
                sc -= (int)(lin_pen + 0.5f * log_pen);
        } else {
            sc -= (int)(lin_pen + 0.5f * log_pen);
        }
    }
    return sc;
}


/* arithmetic functions end */

inline __device__ void compute_sc_seg_one_wf(const int32_t* anchors_x, const int32_t* anchors_y, const int8_t* sid, const uint8_t* qspan, const int32_t* range,
                    const size_t start_idx, const size_t end_idx,
                    int32_t* f, uint16_t* p
){
    const Misc blk_misc = misc;
    int tid = threadIdx.x;
    // init f and p using actual q_span values from anchors
    for (size_t i=start_idx+tid; i < end_idx; i += blockDim.x) {
        f[i] = qspan[i];  // Use actual q_span instead of MM_QSPAN
        p[i] = 0;
    }
#ifndef USEHIP
        __syncwarp(); // NOTE: single warp, no need to sync
#endif // USEHIP
    for (size_t i=start_idx; i < end_idx; i++) {
        int32_t range_i = range[i];

        const int32_t q_span_i = qspan[i];
        const int32_t anchors_x_i = anchors_x[i];
        const int32_t anchors_y_i = anchors_y[i];
        const int32_t sid_i = sid[i];
        const int32_t f_i = f[i];

        for (int32_t j = tid; j < range_i; j += blockDim.x) {
            // Compute i+j+1 once per iteration
            const size_t idx_ij1 = i + j + 1;

            int32_t sc = comput_sc(
                                anchors_x[idx_ij1],
                                anchors_y[idx_ij1],
                                anchors_x_i,
                                anchors_y_i,
                                sid[idx_ij1],
                                sid_i,
                                q_span_i,
                                blk_misc.max_dist_x, blk_misc.max_dist_y, blk_misc.bw, blk_misc.chn_pen_gap,
                                blk_misc.chn_pen_skip, blk_misc.is_cdna, blk_misc.n_seg);
            if (sc == INT32_MIN) continue;
            sc += f_i;
            int32_t init_score = qspan[idx_ij1];
            if (sc >= f[idx_ij1] && sc != init_score) {
                f[idx_ij1] = sc;
                p[idx_ij1] = j+1;
            }
        }
#ifndef USEHIP
        __syncwarp(); // NOTE: single warp, no need to sync
#endif // USEHIP
    }
}


inline __device__ void compute_sc_seg_multi_wf(const int32_t* anchors_x, const int32_t* anchors_y, const int8_t* sid, const uint8_t* qspan, const int32_t* range,
                    const size_t start_idx, const size_t end_idx,
                    int32_t* f, uint16_t* p
){
    const Misc blk_misc = misc;
    int tid = threadIdx.x;
    // init f and p using actual q_span values from anchors
    for (size_t i=start_idx+tid; i < end_idx; i += blockDim.x) {
        f[i] = qspan[i];  // Use actual q_span instead of MM_QSPAN
        p[i] = 0;
    }
    __syncthreads();
    for (size_t i=start_idx; i < end_idx; i++) {
        int32_t range_i = range[i];

        // Hoist invariant loads outside inner loop
        const int32_t q_span_i = qspan[i];
        const int32_t anchors_x_i = anchors_x[i];
        const int32_t anchors_y_i = anchors_y[i];
        const int32_t sid_i = sid[i];
        const int32_t f_i = f[i];

        for (int32_t j = tid; j < range_i; j += blockDim.x) {
            // Compute i+j+1 once per iteration
            const size_t idx_ij1 = i + j + 1;

            int32_t sc = comput_sc(
                                anchors_x[idx_ij1],
                                anchors_y[idx_ij1],
                                anchors_x_i,
                                anchors_y_i,
                                sid[idx_ij1],
                                sid_i,
                                q_span_i,
                                blk_misc.max_dist_x, blk_misc.max_dist_y, blk_misc.bw, blk_misc.chn_pen_gap,
                                blk_misc.chn_pen_skip, blk_misc.is_cdna, blk_misc.n_seg);
            if (sc == INT32_MIN) continue;
            sc += f_i;
            int32_t init_score = qspan[idx_ij1];
            if (sc >= f[idx_ij1] && sc != init_score) {
                f[idx_ij1] = sc;
                p[idx_ij1] = j+1;
            }
        }
        __syncthreads();
    }
}

#define NUM_ANCHORS_PREFETCH 1024

// inline __device__ void compute_sc_seg_shared(const int64_t* anchors_x, const int64_t* anchors_y, int32_t* range, 
//                     size_t start_idx, size_t end_idx,
//                     int32_t* f, uint16_t* p
// ){
//     Misc blk_misc = misc;
//     int tid = threadIdx.x;
//     int bid = blockIdx.x;
//     // init f and p
//     for (size_t i=start_idx+tid; i < end_idx; i += blockDim.x) {
//         f[i] = anchors_y[i] >> 32 & 0xff;
//         p[i] = 0;
//     }
//     __syncthreads();
//     // assert(range[end_idx-1] == 0);
//     __shared__ int64_t anchors_x_shared[NUM_ANCHORS_PREFETCH];

//     __shared__ int64_t anchors_y_shared[NUM_ANCHORS_PREFETCH];
//     size_t prefetch_end_idx = 0;
//     unsigned int prefetch_smem_offset = 0;
//     for (size_t i = start_idx; i < end_idx; i++) {
//         int32_t range_i = range[i];
//         // if (range_i + i >= end_idx)
//         //     printf("range_i %d i %lu start_idx %lu, end_idx %lu\n", range_i, i, start_idx, end_idx);
//         // assert(range_i + i < end_idx);
//         for (int32_t j = tid; j < range_i; j += blockDim.x) {
//             int32_t sc = comput_sc(
//                                 anchors_x[i+j+1], 
//                                 anchors_y[i+j+1], 
//                                 anchors_x[i], 
//                                 anchors_y[i],
//                                 blk_misc.max_dist_x, blk_misc.max_dist_y, blk_misc.bw, blk_misc.chn_pen_gap, 
//                                 blk_misc.chn_pen_skip, blk_misc.is_cdna, blk_misc.n_seg);
//             if (sc == INT32_MIN) continue;
//             sc += f[i];
//             if (sc >= f[i+j+1] && sc != (anchors_y[i+j+1]>>32 & 0xff)) {
//                 f[i+j+1] = sc;
//                 p[i+j+1] = j+1;

//             }
//         }
//         __syncthreads();
//     }
// }

// inline __device__ void compute_sc_long_seg_one_wf(const int64_t* anchors_x, const int64_t* anchors_y, int32_t* range, 
//                     size_t start_idx, size_t end_idx,
//                     int32_t* f, uint16_t* p
// ){
//     Misc blk_misc = misc;
//     int tid = threadIdx.x;
//     // int bid = blockIdx.x;
//     // NOTE: smallest alignd offset that is greater than start_idx
//     //      anchor_offset = tid;
//     //      while (anchor_offset <= start_idx) anchor_offset += blockDim.x;
//     int anchor_offset = tid + (start_idx - tid + blockDim.x) / blockDim.x * blockDim.x;
//     // init f and p
//     for (size_t i=anchor_offset; i < end_idx; i += blockDim.x) {
//         f[i] = anchors_y[i] >> 32 & 0xff;
//         p[i] = 0;
//     }
//     // int64_t local_anchors[10];
//     int64_t anchor_x = anchors_x[anchor_offset];
//     int64_t anchor_y = anchors_y[anchor_offset];
//     __syncthreads();
//     // assert(range[end_idx-1] == 0);
//     for (size_t i=start_idx; i < end_idx; i++) {
//         int32_t range_i = range[i];
//         // if (range_i + i >= end_idx)
//         //     printf("range_i %d i %lu start_idx %lu, end_idx %lu\n", range_i, i, start_idx, end_idx);
//         // assert(range_i + i < end_idx);
//         // for (int32_t j = tid; j < range_i; j += blockDim.x) {
//         for (unsigned j = anchor_offset; j < i+range_i+1; j += blockDim.x) {
//             anchor_x = anchors_x[j];
//             anchor_y = anchors_y[j];
//             int32_t sc = comput_sc(
//                                 anchor_x, 
//                                 anchor_y, 
//                                 anchors_x[i], 
//                                 anchors_y[i],
//                                 blk_misc.max_dist_x, blk_misc.max_dist_y, blk_misc.bw, blk_misc.chn_pen_gap, 
//                                 blk_misc.chn_pen_skip, blk_misc.is_cdna, blk_misc.n_seg);
//             if (sc == INT32_MIN) continue;
//             sc += f[i];
//             if (sc >= f[j] && sc != (anchors_y[j]>>32 & 0xff)) {
//                 f[j] = sc;
//                 p[j] = j+1;
//             }
//         }
//         anchor_offset += (anchor_offset <= i+1) * blockDim.x; // update anchor offset
//         __syncthreads();
//     }
    
// }



/* kernels begin */


template <size_t short_block_size>
__launch_bounds__(short_block_size)
__global__ void score_generation_short(
                                /* Input: Anchor & Range Inputs */
                                int32_t* anchors_x, int32_t* anchors_y, int8_t* sid, uint8_t* qspan, int32_t *range, 
                                /* Input: Segmentations */
                                size_t *seg_start_arr,
                                /* Output: Score and Previous Anchor */
                                int32_t* f, uint16_t* p, 
                                /* Sizes*/
                                size_t total_n, size_t seg_count,
                                /* Output: Long segs */
                                int32_t* a_x_long, int32_t* a_y_long, int8_t* sid_long, uint8_t* qspan_long, int32_t* range_long, /* aggregated memory space for long seg */
                                size_t* total_n_long, size_t buffer_size_long 
                                , seg_t* long_seg, seg_t* long_seg_og, unsigned int *long_seg_count
                                ,seg_t *mid_seg, unsigned int *mid_seg_count){
    int tid = threadIdx.x;
    int bid = blockIdx.x;

    size_t long_seg_start_idx;
#ifndef USEHIP
    __shared__ size_t long_seg_start_idx_shared;
#endif

    for(int segid = bid; segid < seg_count; segid += gridDim.x){
        size_t start_idx = seg_start_arr[segid];
        if (start_idx == SIZE_MAX) continue; // start at a failed cut: continue to next iteration
        size_t end_idx = SIZE_MAX;
        int end_segid = segid + 1;
        while (true) {
            if (end_segid >= seg_count) {
                end_idx = total_n;
                break;
            }
            if (seg_start_arr[end_segid] != SIZE_MAX) {
                end_idx = seg_start_arr[end_segid];
                break;
            }
            ++end_segid;
        }
        if (end_segid > segid + long_seg_cutoff) {
            if (tid == 0) {
                /* Allocate space in long seg buffer */
                long_seg_start_idx = atomicAdd((unsigned long long int*)total_n_long, (unsigned long long int)end_idx - start_idx);
                if (long_seg_start_idx + (end_idx - start_idx) >= buffer_size_long){ // long segement buffer is full
                /* rollback total_n_long */
#ifdef USEHIP
                    atomicSub((unsigned long long int*)total_n_long, (unsigned long long int)end_idx - start_idx);
#else // CUDA. CUDA does not support atomicSub for unsigned long long int. 
                    atomicAdd((unsigned long long int*)total_n_long, (unsigned long long int)(start_idx - end_idx)); 

#endif // USEHIP
                    long_seg_start_idx = SIZE_MAX;
                    // fallback to mid kernel
                    int mid_seg_idx = atomicAdd((unsigned long long int*)mid_seg_count, 1);
                    mid_seg[mid_seg_idx].start_idx = start_idx;
                    mid_seg[mid_seg_idx].end_idx = end_idx;
                } else {
                    int long_seg_idx = atomicAdd((unsigned long long int*)long_seg_count, 1);
                    long_seg[long_seg_idx].start_idx = long_seg_start_idx;
                    long_seg[long_seg_idx].end_idx = long_seg_start_idx + (end_idx - start_idx);
                    long_seg_og[long_seg_idx].start_idx = start_idx;
                    long_seg_og[long_seg_idx].end_idx = end_idx;
        //DEBUG: used for debug plchain_cal_long_seg_range_dis LONG_SEG_RANGE_DIS
        #ifdef DEBUG_VERBOSE
                    long_seg_og[long_seg_idx].start_segid = segid;
                    long_seg_og[long_seg_idx].end_segid = end_segid;
        #endif // DEBUG_VERBOSE
                }
            }
            // broadcast long_seg_start_idx to all scalar registers
#ifdef USEHIP
            long_seg_start_idx = __builtin_amdgcn_readfirstlane(long_seg_start_idx);
#else       
            if (tid == 0) long_seg_start_idx_shared = long_seg_start_idx;
            __syncwarp();
            long_seg_start_idx = long_seg_start_idx_shared;
            __syncwarp();
#endif
            if (long_seg_start_idx == SIZE_MAX)
                continue;  // failed to allocate long_seg buffer
            for (uint64_t idx = tid; idx < end_idx - start_idx; idx += blockDim.x){
                a_x_long[long_seg_start_idx + idx] = anchors_x[start_idx + idx];
                a_y_long[long_seg_start_idx + idx] = anchors_y[start_idx + idx];
                sid_long[long_seg_start_idx + idx] = sid[start_idx + idx];
                qspan_long[long_seg_start_idx + idx] = qspan[start_idx + idx];
                range_long[long_seg_start_idx + idx] = range[start_idx + idx];
            }
            continue;
        } else if (end_segid > segid + mid_seg_cutoff) {
            if (tid == 0) {
                int mid_seg_idx = atomicAdd(mid_seg_count, 1);
                mid_seg[mid_seg_idx].start_idx = start_idx;
                mid_seg[mid_seg_idx].end_idx = end_idx;
            }
            continue;
        }
        compute_sc_seg_one_wf(anchors_x, anchors_y, sid, qspan, range, start_idx, end_idx, f, p);
    }
}


template <size_t mid_block_size>
__launch_bounds__(mid_block_size)
__global__ void score_generation_mid(int32_t* anchors_x, int32_t* anchors_y, int8_t* sid, uint8_t* qspan, int32_t *range,
                                seg_t *long_seg, unsigned int* long_seg_count,
                                int32_t* f, uint16_t* p){
    int tid = threadIdx.x;
    int bid = blockIdx.x;

    for(int segid = bid; segid < *long_seg_count; segid += gridDim.x){
        seg_t seg = long_seg[segid]; 
        compute_sc_seg_multi_wf(anchors_x, anchors_y, sid, qspan, range, seg.start_idx, seg.end_idx, f, p);
    }
}

template <size_t long_block_size>
__launch_bounds__(long_block_size)
__global__ void score_generation_long(int32_t* anchors_x, int32_t* anchors_y, int8_t* sid, uint8_t* qspan, int32_t *range,
                                seg_t *long_seg, unsigned int* long_seg_count,
                                int32_t* f, uint16_t* p){
    int tid = threadIdx.x;
    int bid = blockIdx.x;

    for(int segid = bid; segid < *long_seg_count; segid += gridDim.x){
        seg_t seg = long_seg[segid]; 
        compute_sc_seg_multi_wf(anchors_x, anchors_y, sid, qspan, range, seg.start_idx, seg.end_idx, f, p);
    }
}

// FIXME: merge together
template <size_t long_block_size>
__launch_bounds__(long_block_size)
__global__ void score_generation_long_map(int32_t* anchors_x, int32_t* anchors_y, int8_t* sid, uint8_t* qspan, int32_t *range,
                                seg_t *long_seg, unsigned int* long_seg_count,
                                int32_t* f, uint16_t* p, unsigned int* map,
                                unsigned int* d_long_segid){
    int tid = threadIdx.x;
    int bid = blockIdx.x;
    unsigned int seg_count = 0;

    // #ifdef DEBUG_CHECK
    // auto start = clock64();
    // #endif

    // d_long_segid is initialised to 0 by the host (cudaMemsetAsync) before
    // launch. Each block first processes its own bid; subsequent work is
    // grabbed via atomicAdd, with gridDim.x added back so segIDs hand out
    // gridDim.x, gridDim.x+1, ... matching the original __device__-global
    // semantics without the cross-run race.
    __shared__ unsigned int segid;
    if (tid == 0) {
        segid = bid;
    }

    __syncthreads();
    while (segid < *long_seg_count) {
        seg_t seg = long_seg[map[segid]]; // sorted
        // seg_t seg = long_seg[segid]; // unsorted
        compute_sc_seg_multi_wf(anchors_x, anchors_y, sid, qspan, range, seg.start_idx, seg.end_idx, f, p);
        seg_count++;
        if (tid == 0) segid = atomicAdd(d_long_segid, 1) + gridDim.x;
        __syncthreads();
    }
}

__global__ void score_generation_naive(int32_t* anchors_x, int32_t* anchors_y, int8_t* sid, uint8_t* qspan, int32_t *range,
                        size_t *seg_start_arr, 
                        int32_t* f, uint16_t* p, size_t total_n, size_t seg_count) {

    // NOTE: each block deal with one batch 
    // the number of threads in a block is fixed, so we need to calculate iter
    // n = end_idx_arr - start_idx_arr
    // iter = (range[i] - 1) / num_threads + 1

    int tid = threadIdx.x;
    int bid = blockIdx.x;
    for (int segid = bid; segid < seg_count; segid += gridDim.x){
        /* calculate the segement for current block */
        size_t start_idx = seg_start_arr[segid];
        if (start_idx == SIZE_MAX) continue; // start at a failed cut: continue to next iteration
        size_t end_idx = SIZE_MAX;
        int end_segid = segid + 1;
        while (true) {
            if (end_segid >= seg_count) {
                end_idx = total_n;
                break;
            }
            if (seg_start_arr[end_segid] != SIZE_MAX) {
                end_idx = seg_start_arr[end_segid];
                break;
            }
            ++end_segid;
        }
        // assert(end_idx <= total_n);
        compute_sc_seg_one_wf(anchors_x, anchors_y, sid, qspan, range, start_idx, end_idx, f, p);
    }
}

/* kernels end */

/* host functions begin */
// score_kernel_config global removed in commit 4 (AIOSS-4546); configs now
// live on each gpu_chain_ctx_t (ctx->score_config).

void plscore_upload_misc(const gpu_chain_ctx_t *ctx, Misc input_misc) {
#ifdef USEHIP
    hipMemcpyToSymbol(HIP_SYMBOL(misc), &input_misc, sizeof(Misc));
    hipMemcpyToSymbol(HIP_SYMBOL(long_seg_cutoff), &ctx->score_config.long_seg_cutoff, sizeof(int));
    hipMemcpyToSymbol(HIP_SYMBOL(mid_seg_cutoff), &ctx->score_config.mid_seg_cutoff, sizeof(int));
#else
    cudaMemcpyToSymbol(misc, &input_misc, sizeof(Misc));
    cudaMemcpyToSymbol(long_seg_cutoff, &ctx->score_config.long_seg_cutoff, sizeof(int));
    cudaMemcpyToSymbol(mid_seg_cutoff, &ctx->score_config.mid_seg_cutoff, sizeof(int));
#endif
    cudaCheck();
}

void plscore_async_short_mid_forward_dp(const gpu_chain_ctx_t *ctx, deviceMemPtr* dev_mem, cudaStream_t* stream) {
    size_t total_n = dev_mem->total_n;
    size_t cut_num = dev_mem->num_cut;

    // Skip kernel launch if no work to do
    if (total_n == 0 || cut_num == 0) {
        return;
    }

    size_t buffer_size_long = dev_mem->buffer_size_long;
    dim3 shortDimGrid(ctx->score_config.short_griddim, 1, 1);
    dim3 midDimGrid(ctx->score_config.mid_griddim, 1, 1);
    dim3 shortDimBlock(ctx->score_config.short_blockdim, 1, 1);

#ifdef DEBUG_VERBOSE
    mm_log_debug("plscore_async_short_mid_forward_dp: total_n={}, cut_num={}, short_griddim={}, short_blockdim={}",
            total_n, cut_num, ctx->score_config.short_griddim, ctx->score_config.short_blockdim);
#endif

    // Run kernel;
    cudaMemsetAsync(dev_mem->d_mid_seg_count, 0, sizeof(unsigned int),
                    *stream);

    if (ctx->score_config.short_blockdim == 32 ){
    score_generation_short<32><<<shortDimGrid, dim3(32, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range,
        dev_mem->d_cut, dev_mem->d_f, dev_mem->d_p, total_n, cut_num,
        dev_mem->d_ax_long, dev_mem->d_ay_long, dev_mem->d_sid_long, dev_mem->d_qspan_long, dev_mem->d_range_long,
        dev_mem->d_total_n_long, buffer_size_long,
        dev_mem->d_long_seg, dev_mem->d_long_seg_og, dev_mem->d_long_seg_count,
        dev_mem->d_mid_seg, dev_mem->d_mid_seg_count);
    } else if (ctx->score_config.short_blockdim == 64) {
        score_generation_short<64><<<shortDimGrid, dim3(64, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range,
        dev_mem->d_cut, dev_mem->d_f, dev_mem->d_p, total_n, cut_num,
        dev_mem->d_ax_long, dev_mem->d_ay_long, dev_mem->d_sid_long, dev_mem->d_qspan_long, dev_mem->d_range_long,
        dev_mem->d_total_n_long, buffer_size_long,
        dev_mem->d_long_seg, dev_mem->d_long_seg_og, dev_mem->d_long_seg_count,
        dev_mem->d_mid_seg, dev_mem->d_mid_seg_count);
    } else {
        mm_log_error("Unsupported warpsize: {}. mm2-gb only supports device "
                "with a warpsize of 32 / 64. ",
                ctx->score_config.short_blockdim);
        exit(1);
    }
    cudaCheck();


    if (ctx->score_config.mid_blockdim == 128){
    score_generation_mid<128><<<midDimGrid, dim3(128, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range, dev_mem->d_mid_seg,
        dev_mem->d_mid_seg_count, dev_mem->d_f, dev_mem->d_p);
    } else if (ctx->score_config.mid_blockdim == 256){
        score_generation_mid<256><<<midDimGrid, dim3(256, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range, dev_mem->d_mid_seg,
        dev_mem->d_mid_seg_count, dev_mem->d_f, dev_mem->d_p);
    } else if (ctx->score_config.mid_blockdim == 512){
        score_generation_mid<512><<<midDimGrid, dim3(512, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range, dev_mem->d_mid_seg,
        dev_mem->d_mid_seg_count, dev_mem->d_f, dev_mem->d_p);
    } else if (ctx->score_config.mid_blockdim == 1024){
        score_generation_mid<1024><<<midDimGrid, dim3(1024, 1, 1), 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range, dev_mem->d_mid_seg,
        dev_mem->d_mid_seg_count, dev_mem->d_f, dev_mem->d_p);
    } else {
        mm_log_error("Unsupported mid_blockdim: {}. mm2-gb only supports a "
                "blockdim of 128/256/512/1024 for mid kernel \n\n"
                "Please adjust score_kernel:mid_blockdim in gpu config file. ",
                ctx->score_config.mid_blockdim);
        exit(1);
    }
    cudaCheck();

#ifdef DEBUG_PRINT
    // fprintf(stderr, "[Info] %s (%s:%d) short mid score kernel launched\n", __func__, __FILE__, __LINE__);
#endif

    cudaCheck();
}

void plscore_async_long_forward_dp(const gpu_chain_ctx_t *ctx, deviceMemPtr* dev_mem, cudaStream_t* stream) {
    size_t total_n = dev_mem->total_n;
    size_t cut_num = dev_mem->num_cut;
    size_t buffer_size_long = dev_mem->buffer_size_long;
    dim3 longDimGrid(ctx->score_config.long_griddim, 1, 1);

    // Reset the per-worker work-stealing counter to 0 before each launch.
    // The kernel adds gridDim.x to atomic returns, so dispatched segIDs are
    // gridDim.x, gridDim.x+1, ... -- the same range as the old __device__
    // curr_long_segid, but isolated per worker so concurrent ctxs don't race.
    cudaMemsetAsync(dev_mem->d_long_segid, 0, sizeof(unsigned), *stream);

#ifdef DEBUG_VERBOSE
    mm_log_debug("{} ({}:{}) Long Grid Dim = {}", __func__, __FILE__, __LINE__, longDimGrid.x);
#endif // DEBUG_VERBOSE


    if (ctx->score_config.long_blockdim == 1024){
    score_generation_long_map<1024><<<longDimGrid, dim3(1024, 1, 1), 0, *stream>>>(
        dev_mem->d_ax_long, dev_mem->d_ay_long, dev_mem->d_sid_long, dev_mem->d_qspan_long, dev_mem->d_range_long, dev_mem->d_long_seg,
        dev_mem->d_long_seg_count, dev_mem->d_f_long, dev_mem->d_p_long, dev_mem->d_map, dev_mem->d_long_segid);
    } else {
        mm_log_error("Unsupported MaxThreadsPerBlock: {}. mm2-gb only supports a blockdim of 1024 for long kernel ",
                ctx->score_config.long_blockdim);
        exit(1);
    }

    cudaCheck();

#ifdef DEBUG_PRINT
    // fprintf(stderr, "[Info] %s (%s:%d) long score generation launched\n", __func__, __FILE__, __LINE__);
#endif

    cudaCheck();
    (void)total_n; (void)cut_num; (void)buffer_size_long;
}

void plscore_async_naive_forward_dp(const gpu_chain_ctx_t *ctx,
                                    deviceMemPtr* dev_mem,
                                    cudaStream_t* stream) {
    size_t total_n = dev_mem->total_n;
    size_t cut_num = dev_mem->num_cut;
    dim3 DimBlock(ctx->score_config.long_blockdim, 1, 1);
    dim3 longDimGrid(ctx->score_config.long_griddim, 1, 1);
    dim3 shortDimGrid(ctx->score_config.short_griddim, 1, 1);

    // Run kernel
    // printf("Grid Dim, %d\n", DimGrid.x);
    score_generation_naive<<<shortDimGrid, DimBlock, 0, *stream>>>(
        dev_mem->d_ax, dev_mem->d_ay, dev_mem->d_sid, dev_mem->d_qspan, dev_mem->d_range, dev_mem->d_cut,
        dev_mem->d_f, dev_mem->d_p, total_n, cut_num);
    cudaCheck();
#ifdef DEBUG_VERBOSE
    mm_log_debug("[M::{}] score generation kernel launch success", __func__);
#endif

    cudaCheck();
}

