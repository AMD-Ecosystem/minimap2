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

#include <hip/hip_runtime.h>
#include <string.h>
#include <stdio.h>
// #include <assert.h>
#include "ksw2.h"

// __constant__ int8_t mat[25] = {2, -4, -4, -4, 0, -4, 2, -4, -4, 0, -4, -4, 2, -4, 0, -4, -4, -4, 2, 0, 0, 0, 0, 0, 0};

#define m 5
#define m1 4

#define NUM_SEGMENTS 4 // num segments
#define NUM_ELEMENTS 64 // elements processed simultaneously
#define SEGMENT_SIZE 256 // half-segment number of elements to prefetch
#define SHMEM_SIZE 512 // size of shared memory buffer

#define HALF_SEGMENT_SIZE 128 // half-segment number of elements to prefetch

__device__ size_t get_clock(void) __attribute__((noinline));
__device__ size_t get_clock(void)
{
    return clock64();
}
 
__device__ __forceinline__ int ksw_apply_zdrop_gpu(ksw_extz_t* const ez, const int32_t H, const int a, const int b, const int zdrop, const int8_t e)
{
	if (H > (int32_t)ez->max) {
		ez->max = H, ez->max_t = b, ez->max_q = a - b;
	} else if (b >= ez->max_t && a - b >= ez->max_q) {
		int tl = b - ez->max_t, ql = (a - b) - ez->max_q, l;
		l = tl > ql? tl - ql : ql - tl;
		if (zdrop >= 0 && ez->max - H > zdrop + l * e) {
			ez->zdropped = 1;
			return 1;
		}
	}

	return 0;
}

__device__ __forceinline__ void memcpy_to_shared(int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y, int8_t* const x2, int8_t* const y2, 
			int8_t* const u_shmem, int8_t* const v_shmem, int8_t* const x_shmem, int8_t* const y_shmem, int8_t* const x2_shmem, int8_t* const y2_shmem, const int start){

	
	int16_t* const u_p = (int16_t*)(u + start);
	int16_t* const v_p = (int16_t*)(v + start);
	int16_t* const x_p = (int16_t*)(x + start);
	int16_t* const y_p = (int16_t*)(y + start);
	int16_t* const x2_p = (int16_t*)(x2 + start);
	int16_t* const y2_p = (int16_t*)(y2 + start);

	int16_t* const u_shmem_p = (int16_t*)(u_shmem);
	int16_t* const v_shmem_p = (int16_t*)(v_shmem);
	int16_t* const x_shmem_p = (int16_t*)(x_shmem);
	int16_t* const y_shmem_p = (int16_t*)(y_shmem);
	int16_t* const x2_shmem_p = (int16_t*)(x2_shmem);
	int16_t* const y2_shmem_p = (int16_t*)(y2_shmem);


	int32_t tid = threadIdx.x;
	
	for(int i = 0; i < HALF_SEGMENT_SIZE; i += blockDim.x) 
		if(tid + i < HALF_SEGMENT_SIZE){ 
			u_shmem_p[tid + i] = u_p[i + tid]; 
			v_shmem_p[tid + i] = v_p[i + tid]; 
			x_shmem_p[tid + i] = x_p[i + tid];
			y_shmem_p[tid + i] = y_p[i + tid];
			x2_shmem_p[tid + i] = x2_p[i + tid];
			y2_shmem_p[tid + i] = y2_p[i + tid]; 
		}
	 

	// int32_t tid = threadIdx.x;
	// for(int i = 0; i < SEGMENT_SIZE; i += blockDim.x) 
	// 	if(tid + i < SEGMENT_SIZE){ 
	// 		u_shmem[tid + i] = u[start + i + tid]; 
	// 		v_shmem[tid + i] = v[start + i + tid]; 
	// 		x_shmem[tid + i] = x[start + i + tid];
	// 		y_shmem[tid + i] = y[start + i + tid];
	// 		x2_shmem[tid + i] = x2[start + i + tid];
	// 		y2_shmem[tid + i] = y2[start + i + tid]; 
	// 	}
}

__device__ __forceinline__ void memcpy_to_global(int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y, int8_t* const x2, int8_t* const y2, 
			int8_t* const u_shmem, int8_t* const v_shmem, int8_t* const x_shmem, int8_t* const y_shmem, int8_t* const x2_shmem, int8_t* const y2_shmem, const int start, const int no_elements){

	int16_t* const u_p = (int16_t*)(u + start);
	int16_t* const v_p = (int16_t*)(v + start);
	int16_t* const x_p = (int16_t*)(x + start);
	int16_t* const y_p = (int16_t*)(y + start);
	int16_t* const x2_p = (int16_t*)(x2 + start);
	int16_t* const y2_p = (int16_t*)(y2 + start);

	int16_t* const u_shmem_p = (int16_t*)(u_shmem);
	int16_t* const v_shmem_p = (int16_t*)(v_shmem);
	int16_t* const x_shmem_p = (int16_t*)(x_shmem);
	int16_t* const y_shmem_p = (int16_t*)(y_shmem);
	int16_t* const x2_shmem_p = (int16_t*)(x2_shmem);
	int16_t* const y2_shmem_p = (int16_t*)(y2_shmem);


	int32_t tid = threadIdx.x;
	
	int iters = no_elements >> 1;
	
	for(int i = 0; i < iters; i += blockDim.x) 
		if(tid + i < iters){ 
			u_p[tid + i] = u_shmem_p[i + tid]; 
			v_p[tid + i] = v_shmem_p[i + tid]; 
			x_p[tid + i] = x_shmem_p[i + tid];
			y_p[tid + i] = y_shmem_p[i + tid];
			x2_p[tid + i] = x2_shmem_p[i + tid];
			y2_p[tid + i] = y2_shmem_p[i + tid]; 
		}


	// int32_t tid = threadIdx.x;
	// for(int i = 0; i < no_elements; i += blockDim.x) 
	// 	if(tid + i < no_elements) {
	// 		u[start + i + tid] = u_shmem[tid + i]; 
	// 		v[start + i + tid] = v_shmem[tid + i];
	// 		x[start + i + tid] = x_shmem[tid + i]; 
	// 		y[start + i + tid] = y_shmem[tid + i];
	// 		x2[start + i + tid] = x2_shmem[tid + i];
	// 		y2[start + i + tid] = y2_shmem[tid + i];
	// 	} 
}

__device__ __forceinline__ void swap_pointers(int8_t *&src, int8_t *&dest){
	int8_t *tmp;
	tmp = src;
	src = dest;
	dest = tmp;
}

__launch_bounds__(64,1)
__global__ __attribute__((amdgpu_waves_per_eu(5,8))) void ksw_extd2_gpu_multialign( // void *km, 
					int8_t* __restrict__ const u_d, 
					int8_t* __restrict__ const v_d, 
					int8_t* __restrict__ const x_d, 
					int8_t* __restrict__ const y_d, 
					int8_t* __restrict__ const x2_d, 
					int8_t* __restrict__ const y2_d, 
					// int8_t* __restrict__ const s_d, 
					uint8_t* __restrict__ const p_d, 
					int32_t* __restrict__ const H_d, 
					int* __restrict__ const off_d, 
					int* __restrict__ const off_end_d, 
					const int* __restrict__ const qlen_d, 
					const uint8_t* __restrict__ const query_d, 
					const int* __restrict__ const tlen_d, 
					const uint8_t* __restrict__ const target_d, 
					// const int8_t m, 
					const int8_t* const mat_d,
					const int8_t q, const int8_t e, const int8_t q2, const int8_t e2, const int w_d, const int zdrop, const int end_bonus, const int flag, 
					ksw_extz_t* __restrict__ const ez_d,
					const uint32_t* __restrict__ const tlen_ps_d, 
					const uint32_t* __restrict__ const qlen_ps_d, 
					const uint32_t* __restrict__ const p_ps_d,
					const uint32_t* __restrict__ const off_ps_d,
					const int8_t min_sc)
{

	const int32_t bid = blockIdx.x;
	const int32_t tid = threadIdx.x;

	const uint32_t offset_t_ps = tlen_ps_d[bid];
	const uint32_t offset_q_ps = qlen_ps_d[bid];
	const uint32_t offset_p_ps = p_ps_d[bid];
	const uint32_t offset_o_ps = !(flag&KSW_EZ_SCORE_ONLY) ? off_ps_d[bid] : 0;

	const int qlen = qlen_d[bid];
	const int tlen = tlen_d[bid];
	
	const uint8_t* const target = target_d + offset_t_ps;

	int8_t* const u = u_d + offset_t_ps;
	int8_t* const v = v_d + offset_t_ps;
	int8_t* const x = x_d + offset_t_ps;
	int8_t* const y = y_d + offset_t_ps;
	int8_t* const x2 = x2_d + offset_t_ps;
	int8_t* const y2 = y2_d + offset_t_ps;
	int32_t* const H = H_d + offset_t_ps;

	const uint8_t* const query = query_d + offset_q_ps;
	uint8_t* const p = p_d + offset_p_ps;

	int* const off = !(flag&KSW_EZ_SCORE_ONLY) ? off_d + offset_o_ps : 0;
	int* const off_end = !(flag&KSW_EZ_SCORE_ONLY) ? off_end_d + offset_o_ps : 0;

	int8_t mat[25];
	memcpy(mat, mat_d, 25);

	__shared__ int8_t u_shmem[SHMEM_SIZE];
	__shared__ int8_t v_shmem[SHMEM_SIZE];
	__shared__ int8_t x_shmem[SHMEM_SIZE];
	__shared__ int8_t y_shmem[SHMEM_SIZE];
	__shared__ int8_t x2_shmem[SHMEM_SIZE];
	__shared__ int8_t y2_shmem[SHMEM_SIZE];
	
	__shared__ ksw_extz_t ez_local;
	if(tid == 0){
		ez_local.max_q = ez_local.max_t = ez_local.mqe_t = ez_local.mte_q = -1;
		ez_local.max = 0, ez_local.score = ez_local.mqe = ez_local.mte = KSW_NEG_INF;
		ez_local.n_cigar = 0, ez_local.zdropped = 0, ez_local.reach_end = 0;
	} // __syncthreads();

	// ez_d[bid].max_q = ez_d[bid].max_t = ez_d[bid].mqe_t = ez_d[bid].mte_q = -1;
	// ez_d[bid].max = 0, ez_d[bid].score = ez_d[bid].mqe = ez_d[bid].mte = KSW_NEG_INF;
	// ez_d[bid].n_cigar = 0, ez_d[bid].zdropped = 0, ez_d[bid].reach_end = 0;
	
	if (qlen <= 0 || tlen <= 0) return; // end due to invalid alignment

	int w = w_d;
	if (w < 0) w = tlen > qlen? tlen : qlen;										// set bandwidth in case it is negative (non-banded alignment)
	const int tlen_ = (tlen + 15)>>4; // / 16;										// round to multiple of 16
	int n_col_ = qlen < tlen? qlen : tlen;
    n_col_ = (((n_col_ < w + 1? n_col_ : w + 1) + 15)>>4) + 1;              		// round to multiple of 16
	const int qlen_ = (qlen + 15)>>4; //  / 16;                                     // round to multiple of 16

	const int8_t qe = q + e;
	const int8_t qe2 = q2 + e2;
	const int8_t sc_mch = mat[0];
	const int8_t sc_mis = mat[1];
	const int8_t sc_N = mat[24] == 0? -e2 : mat[24];

	if (-min_sc > 2 * (qe)) return; /* otherwise, we won't see any mismatches */ 

	int long_thres = e != e2 ? (q2 - q) / (e - e2) - 1 : 0; // if double affine, set the threshold for long gaps(?) to ((q2 - q) / (e - e2) - 1), otherwise 0
	if ((qe2) + long_thres * e2 > (qe) + long_thres * e)
		++long_thres;		

	for(int i = 0; i < SHMEM_SIZE; i += blockDim.x){ 
		if(tid + i < SHMEM_SIZE) {
			u_shmem[tid + i] = -qe; 
			v_shmem[tid + i] = -qe; 
			x_shmem[tid + i] = -qe; 
			y_shmem[tid + i] = -qe; 
			x2_shmem[tid + i] = -(qe2); 
			y2_shmem[tid + i] = -(qe2); 
		}
	}
	
	// for(int i = 0; i < tlen_<<4; i += blockDim.x){ 
	// 	if(tid + i < tlen_<<4) {
	// 		u[tid + i] = -qe; 
	// 		v[tid + i] = -qe; 
	// 		x[tid + i] = -qe; 
	// 		y[tid + i] = -qe; 
	// 		x2[tid + i] = -(qe2); 
	// 		y2[tid + i] = -(qe2);
	// 		if (!(flag&KSW_EZ_APPROX_MAX))  H[tid + i] = KSW_NEG_INF;
	// 	}
	// }

	int32_t last_st = -1;
	int32_t last_en = -1;
	int32_t s_local = 0; 
	int32_t H0 = 0, last_H0_t = 0;
	
	// alignment main loop 
	for (int r = 0; r < qlen + tlen - 1; ++r) {

		int32_t st = 0;
		int32_t en = tlen - 1;
		int32_t st0;
		int32_t en0; 
		
		/* find the boundaries */
		if (st < r - qlen + 1) st = r - qlen + 1;
		if (en > r) en = r;
		if (st < (r-w+1)>>1) st = (r-w+1)>>1; 	/* take the ceil */
		if (en > (r+w)>>1) en = (r+w)>>1; 		/* take the floor */
		if (st > en) {
			ez_local.zdropped = 1;
			break;
		}

		st0 = st, en0 = en;
		st = (st >> 4) << 4, en = (((en + 16) >> 4) << 4) - 1;
		
		int8_t x1 = -qe, x21 = -qe2;
		int8_t v1 = -qe;

		bool over_shmem = en >= SHMEM_SIZE;

		__syncthreads();

		/* set boundary conditions */
		
		if (st > 0 && st - 1 >= last_st && st - 1 <= last_en) {
			x1 = !over_shmem ? x_shmem[st - 1] : x[st - 1];
			x21 = !over_shmem ? x2_shmem[st - 1] : x2[st - 1];
			v1 = !over_shmem ? v_shmem[st - 1] : v[st - 1];	/* (r-1,s-1) calculated in the last round */
		} 

		int8_t tmp_val = r == 0? -qe : r < long_thres? -e : r == long_thres? (long_thres * (e - e2) + q - qe2) : -e2;
		
		if (st == 0)
			v1 = tmp_val; // r == 0? -qe : r < long_thres? -e : r == long_thres? (long_thres * (e - e2) + q - qe2) : -e2;

		if (en >= r) {
			if (!over_shmem){
				y_shmem[r] = -qe;
				y2_shmem[r] = -qe2; 	// ((int8_t*)y)[r] = -q - e, ((int8_t*)y2)[r] = -q2 - e2;
				u_shmem[r] = tmp_val; 	// r == 0? -(qe) : r < long_thres? -e : r == long_thres? (long_thres * (e - e2) + q - qe2) : -e2;
			} else {
				y[r] = -qe;
				y2[r] = -qe2; 			// ((int8_t*)y)[r] = -q - e, ((int8_t*)y2)[r] = -q2 - e2;
				u[r] = tmp_val; 		// r == 0? -(qe) : r < long_thres? -e : r == long_thres? (long_thres * (e - e2) + q - qe2) : -e2;
			}
		}	

		int32_t q_start = qlen - 1 - r;

		int32_t max_H = en0 > 0? H[en0-1] : H[en0]; /* special casing the last element */
		int32_t max_H_local = KSW_NEG_INF;
		int32_t max_t_local = -1; 	

		int en0_rounded = ((en0 - st0)/16 + 1)*16 + st0;

		int8_t q_char_local[NUM_SEGMENTS] = {4};
		int8_t t_char_local[NUM_SEGMENTS] = {4};
		int32_t H_local[NUM_SEGMENTS] = {KSW_NEG_INF};
		int8_t p_local[NUM_SEGMENTS] = {0};

		for(int i = 0; i < NUM_SEGMENTS; i++){
			int id = st + tid + i*blockDim.x;
			t_char_local[i] = target[id];
			q_char_local[i] = query[q_start + id];
			H_local[i] = H[id]; 
		}

		if(over_shmem) 
			memcpy_to_shared(u, v, x, y, x2, y2, u_shmem, v_shmem, x_shmem, y_shmem, x2_shmem, y2_shmem, st); 

		if(!(flag&KSW_EZ_SCORE_ONLY)) off[r] = st, off_end[r] = en;
		
		
		int8_t* curr_u = u_shmem; 
		int8_t* curr_v = v_shmem; 
		int8_t* curr_x = x_shmem; 
		int8_t* curr_y = y_shmem; 
		int8_t* curr_x2 = x2_shmem;
		int8_t* curr_y2 = y2_shmem; 		
		
		int8_t* next_u = u_shmem + SEGMENT_SIZE; 
		int8_t* next_v = v_shmem + SEGMENT_SIZE; 
		int8_t* next_x = x_shmem + SEGMENT_SIZE; 
		int8_t* next_y = y_shmem + SEGMENT_SIZE; 
		int8_t* next_x2 = x2_shmem + SEGMENT_SIZE;
		int8_t* next_y2 = y2_shmem + SEGMENT_SIZE;

		__syncthreads();

		if (flag&KSW_EZ_SCORE_ONLY) { // score only

			for (int t = st; t <= en; t += SEGMENT_SIZE) {

				int shift = !over_shmem ? t : 0;

				// __syncthreads();

				if(over_shmem) { // Start issue data from global memory for the following portion, number of elements depends on the antidiagonal size
					// int no_elems2 = SEGMENT_SIZE; // t + 2 * SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - (t + SEGMENT_SIZE) + 1;
					memcpy_to_shared(u, v, x, y, x2, y2, next_u, next_v, next_x, next_y, next_x2, next_y2, t + SEGMENT_SIZE);
				}

				for (int i = 0; i < SEGMENT_SIZE; i += blockDim.x){	
					
					int shmem_idx = tid + i + shift;
					int global_idx = tid + i + t;

					int idx = i / BLOCK_DIM;

					int8_t	q_char = q_char_local[idx];
					int8_t	t_char = t_char_local[idx];
					int32_t	H_val = H_local[idx];
		
					int8_t z = s_local;

					int8_t ut = curr_u[shmem_idx]; 			//  u_shmem[shmem_idx];
					int8_t v_val = curr_v[shmem_idx]; 		//  v_shmem[shmem_idx];
					int8_t x_val = curr_x[shmem_idx]; 		//  x_shmem[shmem_idx];
					int8_t y_val = curr_y[shmem_idx]; 		//  y_shmem[shmem_idx];
					int8_t x2_val = curr_x2[shmem_idx]; 	//  x2_shmem[shmem_idx];
					int8_t y2_val = curr_y2[shmem_idx]; 	//  y2_shmem[shmem_idx];

					if (global_idx >= st0 && global_idx < en0_rounded){
						if (!(flag & KSW_EZ_GENERIC_SC)) {
							z = t_char == q_char ? sc_mch : sc_mis;
							z = t_char == m1 || q_char == m1 ? sc_N : z;
							if(t == st) s_local = z;
						} else {
							z = mat[t_char * m + q_char]; // ((uint8_t*)s)[t] = mat[sf[t] * m + qrr[t]];
							if(t == st) s_local = z;
						}
					}
					
					int8_t xt1 = __shfl_up(x_val, 1);
					int8_t vt1 = __shfl_up(v_val , 1);
					int8_t x2t1 = __shfl_up(x2_val, 1);

					int8_t broadcast_x1 = __shfl(x_val, blockDim.x - 1);
					int8_t broadcast_x2 = __shfl(x2_val, blockDim.x - 1);
					int8_t broadcast_v1 = __shfl(v_val, blockDim.x - 1);

					if(tid == 0){
						xt1 = x1;
						x1 = broadcast_x1; 		// (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x1 : x1_local;
						x2t1 = x21;
						x21 = broadcast_x2; 	// (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x2 : x21_local;
						vt1 = v1;
						v1 = broadcast_v1; 		// (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_v1 : v1_local;
					}
					
					int8_t a = xt1 + vt1;																
					int8_t b = y_val + ut; 							
					
					int8_t a2 = x2t1 + vt1; 							
					int8_t b2 = y2_val + ut;
					
					z = z > a ? z : a;
					z = z > b ? z : b;
					z = z > a2 ? z : a2;
					z = z > b2 ? z : b2;
					
					z = z < sc_mch ? z : sc_mch;

					v_val = z - ut;
					H_val += v_val;

					
					int32_t tmp = H_val > max_H_local ? 1 : 0; 		
					max_H_local = tmp ? H_val : max_H_local;
					max_t_local = tmp ? global_idx : max_t_local;
					H_local[idx] = H_val;

					a = a - (z - q);   									
					b = b - (z - q);   
					a2 = a2 - (z - q2);   						
					b2 = b2 - (z - q2);   	
			
					int8_t u_val = z - vt1;
					x_val = (a > 0 ? a : 0) - (qe);
					y_val = (b > 0 ? b : 0) - (qe);
					x2_val = (a2 > 0 ? a2 : 0) - (qe2);
					y2_val = (b2 > 0 ? b2 : 0) - (qe2);

					if (global_idx <= en){
						curr_u[shmem_idx] = u_val; // u_shmem[shmem_idx] = u_val;
						curr_v[shmem_idx] = v_val; // v_shmem[shmem_idx] = v_val;
						curr_x[shmem_idx] = x_val; // x_shmem[shmem_idx] = x_val;
						curr_y[shmem_idx] = y_val; // y_shmem[shmem_idx] = y_val;
						curr_x2[shmem_idx] = x2_val; // x2_shmem[shmem_idx] = x2_val;
						curr_y2[shmem_idx] = y2_val; // y2_shmem[shmem_idx] = y2_val;
					}
				}

				for(int i = 0; i < NUM_SEGMENTS; i++){
					int id = t + tid + i*blockDim.x;
					if (id >= st0 && id < en0_rounded) H[id] = H_local[i];
					t_char_local[i] = target[id + SEGMENT_SIZE];
					q_char_local[i] = query[q_start + id + SEGMENT_SIZE];
					H_local[i] = H[id + SEGMENT_SIZE];
				}
				
				if(over_shmem) {
					int no_elems = t + SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - t + 1;
					__syncthreads();
					memcpy_to_global(u, v, x, y, x2, y2, curr_u, curr_v, curr_x, curr_y, curr_x2, curr_y2, t, no_elems);

					swap_pointers(curr_u, next_u);
					swap_pointers(curr_v, next_v);
					swap_pointers(curr_x, next_x);
					swap_pointers(curr_y, next_y);
					swap_pointers(curr_x2, next_x2);
					swap_pointers(curr_y2, next_y2);
				}
				
			}
		
		} else if (!(flag&KSW_EZ_RIGHT)) { /* gap left-alignment */

			int row_offset = ((r * n_col_)<<4) - st;
			
			for (int t = st; t <= en; t += SEGMENT_SIZE) {
				
				int shift = !over_shmem ? t : 0;
				 
				if(over_shmem) { // Start issue data from global memory for the following portion, number of elements depends on the antidiagonal size
					// int no_elems2 = SEGMENT_SIZE; // t + 2 * SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - (t + SEGMENT_SIZE) + 1;
					memcpy_to_shared(u, v, x, y, x2, y2, next_u, next_v, next_x, next_y, next_x2, next_y2, t + SEGMENT_SIZE);
				}

				for (int i = 0; i < SEGMENT_SIZE; i += blockDim.x){	
					
					int32_t shmem_idx = tid + i + shift;
					int32_t global_idx = tid + i + t;

					int idx = i / blockDim.x;

					int8_t	q_char = q_char_local[idx];
					int8_t	t_char = t_char_local[idx];
					int32_t	H_val = H_local[idx];
			
					int8_t z = s_local;

					int8_t ut = curr_u[shmem_idx];
					int8_t v_val = curr_v[shmem_idx];
					int8_t x_val = curr_x[shmem_idx];
					int8_t y_val = curr_y[shmem_idx];
					int8_t x2_val = curr_x2[shmem_idx];
					int8_t y2_val = curr_y2[shmem_idx];
					
					if (global_idx >= st0 && global_idx < en0_rounded){
						if (!(flag & KSW_EZ_GENERIC_SC)) {
							z = t_char == q_char ? sc_mch : sc_mis;
							z = t_char == m1 || q_char == m1 ? sc_N : z;
							if(t == st) s_local = z;
						} else {
							z = mat[t_char * m + q_char]; // ((uint8_t*)s)[t] = mat[sf[t] * m + qrr[t]];
							if(t == st) s_local = z;
						}
					}

					int8_t xt1 = __shfl_up(x_val, 1);
					int8_t vt1 = __shfl_up(v_val , 1);
					int8_t x2t1 = __shfl_up(x2_val, 1);

					int8_t broadcast_x1 = __shfl(x_val, blockDim.x - 1);
					int8_t broadcast_x2 = __shfl(x2_val, blockDim.x - 1);
					int8_t broadcast_v1 = __shfl(v_val, blockDim.x - 1);

					if(tid == 0){
						xt1 = x1;
						x1 = broadcast_x1; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x1 : x1_local;
						x2t1 = x21;
						x21 = broadcast_x2; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x2 : x21_local;
						vt1 = v1;
						v1 = broadcast_v1; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_v1 : v1_local;
					}
					
					int8_t a = xt1 + vt1;																
					int8_t b = y_val + ut; 							
					
					int8_t a2 = x2t1 + vt1; 							
					int8_t b2 = y2_val + ut;
				
					int8_t d = a > z ? 1 : 0; 		
					
					z = z > a ? z : a;
					d = b > z ? 2 : d; 	

					z = z > b ? z : b;
					d = a2 > z ? 3 : d; 

					z = z > a2 ? z : a2;
					d = b2 > z ? 4 : d; 
						
					z = z > b2 ? z : b2;
					z = z < sc_mch ? z : sc_mch;

					a = a - z + q;   									
					b = b - z + q;   
					a2 = a2 - z + q2;   						
					b2 = b2 - z + q2;   	

					v_val = z - ut;

					H_val += v_val;

					// if(blockIdx.x == 2 && threadIdx.x == 0 && i == 0) printf("%d\n", z); 

					int32_t tmp = H_val > max_H_local ? 1 : 0; 		
					max_H_local = tmp ? H_val : max_H_local;
					max_t_local = tmp ? global_idx : max_t_local;
					H_local[idx] = H_val;

					/* NOTE: d is already correctly set above (lines 573-584).
					 * The gap-continuation flag bits (0x08..0x40) must be ORed in,
					 * not assigned with =.  Store them here. */
					d |= a > 0 ? 0x08 : 0;
					d |= b > 0 ? 0x10 : 0;
					d |= a2 > 0 ? 0x20 : 0;
					d |= b2 > 0 ? 0x40 : 0;

					ut = z - vt1;
					x_val = (a > 0 ? a : 0) - (qe);
					y_val = (b > 0 ? b : 0) - (qe);
					x2_val = (a2 > 0 ? a2 : 0) - (qe2);
					y2_val = (b2 > 0 ? b2 : 0) - (qe2);

					p_local[idx] = (global_idx <= en) ? d : 0; 

					

					if (global_idx <= en){
						curr_u[shmem_idx] = ut;
						curr_v[shmem_idx] = v_val;
						curr_x[shmem_idx] = x_val;
						curr_y[shmem_idx] = y_val;
						curr_x2[shmem_idx] = x2_val;
						curr_y2[shmem_idx] = y2_val;
					
						// p_local[idx] = d; // p[row_offset + global_idx] = d; 
					}
				}

				for(int i = 0; i < NUM_SEGMENTS; i++){
					int id = t + tid + i*blockDim.x;
					if (id >= st0 && id < en0_rounded) H[id] = H_local[i];
					p[row_offset + id] = p_local[i];
					t_char_local[i] = target[id + SEGMENT_SIZE];
					q_char_local[i] = query[q_start + id + SEGMENT_SIZE];
					H_local[i] = H[id + SEGMENT_SIZE]; 
				}

				if(over_shmem) {
					int no_elems = t + SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - t + 1;
					__syncthreads();
					memcpy_to_global(u, v, x, y, x2, y2, curr_u, curr_v, curr_x, curr_y, curr_x2, curr_y2, t, no_elems);
					
					swap_pointers(curr_u, next_u);
					swap_pointers(curr_v, next_v);
					swap_pointers(curr_x, next_x);
					swap_pointers(curr_y, next_y);
					swap_pointers(curr_x2, next_x2);
					swap_pointers(curr_y2, next_y2);
				}

			}

		} else { /* gap right-alignment */

			int row_offset = ((r * n_col_)<<4) - st;

			for (int t = st; t <= en; t += SEGMENT_SIZE) {

				int shift = !over_shmem ? t : 0;

				if(over_shmem) { // Start issue data from global memory for the following portion, number of elements depends on the antidiagonal size
					// int no_elems2 = SEGMENT_SIZE; //  t + 2 * SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - (t + SEGMENT_SIZE) + 1;
					memcpy_to_shared(u, v, x, y, x2, y2, next_u, next_v, next_x, next_y, next_x2, next_y2, t + SEGMENT_SIZE);
				}

				for (int i = 0; i < SEGMENT_SIZE; i += blockDim.x){

					int shmem_idx = tid + shift + i;
					int global_idx = tid + t + i;

					int idx = i / BLOCK_DIM;

					int8_t	q_char = q_char_local[idx];
					int8_t	t_char = t_char_local[idx];
					int32_t	H_val = H_local[idx];
					
					int8_t z = s_local;

					int8_t x_val = curr_x[shmem_idx]; 		
					int8_t x2_val = curr_x2[shmem_idx];
					int8_t v_val = curr_v[shmem_idx];
					int8_t y_val = curr_y[shmem_idx];
					int8_t y2_val = curr_y2[shmem_idx];
					int8_t ut = curr_u[shmem_idx];	
					
					if (global_idx >= st0 && global_idx < en0_rounded){
						if (!(flag & KSW_EZ_GENERIC_SC)) {
							z = t_char == q_char ? sc_mch : sc_mis;
							z = t_char == m1 || q_char == m1 ? sc_N : z;
							if(t == st) s_local = z;
						} else {
							z = mat[t_char * m + q_char]; // ((uint8_t*)s)[t] = mat[sf[t] * m + qrr[t]];
							if(t == st) s_local = z;
						}
					}

					int8_t xt1 = __shfl_up(x_val, 1);
					int8_t vt1 = __shfl_up(v_val, 1);
					int8_t x2t1 = __shfl_up(x2_val, 1);

					int8_t broadcast_x1 = __shfl(x_val, blockDim.x - 1);
					int8_t broadcast_x2 = __shfl(x2_val, blockDim.x - 1);
					int8_t broadcast_v1 = __shfl(v_val, blockDim.x - 1);

					if(tid == 0){
						xt1 = x1;
						x1 = broadcast_x1; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x1 : x1_local;
						x2t1 = x21;
						x21 = broadcast_x2; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_x2 : x21_local;
						vt1 = v1;
						v1 = broadcast_v1; // (tid + blockDim.x - 1) < (tlen_*16) ? broadcast_v1 : v1_local;
					}

					int8_t a = xt1 + vt1;										 									
					int8_t b = y_val + ut; 												
					
					int8_t a2 = x2t1 + vt1; 							
					int8_t b2 = y2_val + ut;
				
					int8_t d;

					d = z > a ? 0 : 1; 		
					z = z > a ? z : a;
					d = z > b ? d : 2; 	
					z = z > b ? z : b;
					d = z > a2 ? d : 3; 	
					z = z > a2 ? z : a2;
					d = z > b2 ? d : 4; 	
					z = z > b2 ? z : b2;
					z = z < sc_mch ? z : sc_mch;

					a = a - (z - q);   									
					b = b - (z - q);   													
					a2 = a2 - (z - q2);   						
					b2 = b2 - (z - q2);   		
					
					d |= a > 0 ? 0x08 : 0;
					d |= b > 0 ? 0x10 : 0;
					d |= a2 > 0 ? 0x20 : 0;
					d |= b2 > 0 ? 0x40 : 0;

					H_val += z - ut;
					H_local[idx] = H_val;
					int32_t tmp = H_val > max_H_local ? 1: 0; 		
					max_H_local = tmp ? H_val : max_H_local;
					max_t_local = tmp ? global_idx : max_t_local;
					
					p_local[idx] = (global_idx <= en) ? d : 0; 

					if (global_idx <= en){
						curr_u[shmem_idx] = z - vt1; 
						curr_v[shmem_idx] = z - ut; 
						curr_x[shmem_idx] = (a > 0 ? a : 0)  - (qe); 
						curr_y[shmem_idx] = (b > 0 ? b : 0) - (qe); 
						curr_x2[shmem_idx] = (a2 > 0 ? a2 : 0) - (qe2); 
						curr_y2[shmem_idx] = (b2 > 0 ? b2 : 0) - (qe2); 
						// p_local[idx] = d; 
					}
					
				}

				for(int i = 0; i < NUM_SEGMENTS; i++){
					int id = t + tid + i*blockDim.x;
					if (id >= st0 && id < en0_rounded) H[id] = H_local[i];
					p[row_offset + id] = p_local[i];
					t_char_local[i] = target[id + SEGMENT_SIZE];
					q_char_local[i] = query[q_start + id + SEGMENT_SIZE];
					H_local[i] = H[id + SEGMENT_SIZE];
				}

				if(over_shmem) {
					int no_elems = t + SEGMENT_SIZE <= en ? SEGMENT_SIZE : en - t + 1;
					__syncthreads();
					memcpy_to_global(u, v, x, y, x2, y2, curr_u, curr_v, curr_x, curr_y, curr_x2, curr_y2, t, no_elems);

					swap_pointers(curr_u, next_u);
					swap_pointers(curr_v, next_v);
					swap_pointers(curr_x, next_x);
					swap_pointers(curr_y, next_y);
					swap_pointers(curr_x2, next_x2);
					swap_pointers(curr_y2, next_y2);
				}
			
			}

		}

		__syncthreads();

#ifdef DEBUG_GPU_KERNEL
		if(blockIdx.x == 2) printf("%d ", max_H_local);
#endif
			__syncthreads();
#ifdef DEBUG_GPU_KERNEL
		if(blockIdx.x == 2 && threadIdx.x == 0) printf("\n");
#endif

		if (!(flag&KSW_EZ_APPROX_MAX)) { /* find the exact max with a 32-bit score array */

			int32_t max_t = en0;
			/* compute H[], max_H and max_t */
			if (r > 0) {

				int8_t u_en0 = over_shmem ? u[en0] : u_shmem[en0];
				int8_t v_en0 = over_shmem ? v[en0] : v_shmem[en0];

				max_H = en0 > 0? max_H + u_en0 : max_H + v_en0; /* special casing the last element */
				H[en0] = max_H; 

				for(int offset = blockDim.x/2; offset > 0; offset /= 2){
					int tmp_H = __shfl_down(max_H_local, offset);
					int tmp_t = __shfl_down(max_t_local, offset);
					if (tmp_H > max_H_local) max_H_local = tmp_H, max_t_local = tmp_t;
					__syncthreads();
				}
				
				int tmp_H = __shfl(max_H_local, 0);
				int tmp_t = __shfl(max_t_local, 0);

				if(tmp_H > max_H) max_H = tmp_H, max_t = tmp_t;

				/*for (t = en1; t < en0; ++t) {  // for the rest of values that haven't been computed with SSE 
					H[t] += (int32_t)v[t];
					if (H[t] > max_H)
						max_H = H[t], max_t = t;
				}*/

			} else H[0] = v_shmem[0] - (qe), max_H = H[0], max_t = 0; /* special casing r==0 */

			/* update ez */
			if (en0 == tlen - 1 && H[en0] > ez_local.mte)
				ez_local.mte = H[en0], ez_local.mte_q = r - en0;
			if (r - st0 == qlen - 1 && H[st0] > ez_local.mqe)
				ez_local.mqe = H[st0], ez_local.mqe_t = st0;
			if (ksw_apply_zdrop_gpu(&ez_local, max_H, r, max_t, zdrop, e2)) break; // if score drops too fast, interrupt alignment
			if (r == qlen + tlen - 2 && en0 == tlen - 1)
				ez_local.score = H[tlen - 1];
			

		} else { /* find approximate max; Z-drop might be inaccurate, too. */

			if (r > 0) {

				int8_t* u_ptr = over_shmem ? u : u_shmem;
				int8_t* v_ptr = over_shmem ? v : v_shmem;
			
				if (last_H0_t >= st0 && last_H0_t <= en0 && last_H0_t + 1 >= st0 && last_H0_t + 1 <= en0) {
					int32_t d0 = v_ptr[last_H0_t];
					int32_t d1 = u_ptr[last_H0_t + 1];
					if (d0 > d1) H0 += d0;
					else H0 += d1, ++last_H0_t;
				} else if (last_H0_t >= st0 && last_H0_t <= en0) {
					H0 += v_ptr[last_H0_t];
				} else {
					++last_H0_t, H0 += u_ptr[last_H0_t];
				}
			} else H0 = v_shmem[0] - (qe), last_H0_t = 0;
			
			if ((flag & KSW_EZ_APPROX_DROP) && ksw_apply_zdrop_gpu(&ez_local, H0, r, last_H0_t, zdrop, e2)) break;
			if (r == qlen + tlen - 2 && en0 == tlen - 1)
				ez_local.score = H0;

		}
		
		last_st = st, last_en = en;

		if(en == SHMEM_SIZE - 1){ 
			memcpy_to_global(u, v, x, y, x2, y2, u_shmem, v_shmem, x_shmem, y_shmem, x2_shmem, y2_shmem, 0, SHMEM_SIZE);
		}
	
		//for (t = st0; t <= en0; ++t) printf("(%d,%d)\t(%d,%d,%d,%d)\t%d\n", r, t, ((int8_t*)u)[t], ((int8_t*)v)[t], ((int8_t*)x)[t], ((int8_t*)y)[t], H[t]); // for debugging
	}

	
	ez_d[bid] = ez_local;

	// long long int end_kernel = get_clock();
	// long long int duration = end_kernel - start_kernel;
	// if(threadIdx.x == 0) {printf("%d, %d, %d, %ld\n", blockIdx.x, tlen, qlen, duration);};
	
	// kfree(km, mem);
	// if (!approx_max) kfree(km, H);
	// if (with_cigar) { // backtrack
	// 	int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
	// 	if (!ez->zdropped && !(flag&KSW_EZ_EXTZ_ONLY)) {
	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, tlen-1, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	// 	} else if (!ez->zdropped && (flag&KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
	// 		ez->reach_end = 1;
	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, ez->mqe_t, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	// 	} else if (ez->max_t >= 0 && ez->max_q >= 0) {
	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	// 	}
	// 
	// 	// // @todo: check whether we can remove it 
	// 	// if (flag & KSW_EZ_EQX) {
	// 	// 	int32_t nc0 = ez->n_cigar;
	// 	// 	uint32_t *ci0;
	// 	// 	ci0 = (uint32_t*)kmalloc(km, nc0 * sizeof(uint32_t));
	// 	// 	memcpy(ci0, ez->cigar, nc0 * sizeof(uint32_t));
	// 	// 	ksw_cigar2eqx(km, query, target, nc0, ci0, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
	// 	// 	kfree(km, ci0);
	// 	// }
	// 	kfree(km, mem2); kfree(km, off);
	// }
}


// __global__ void ksw_extd2_gpu_multialign(// void *km, 
// 					int8_t* __restrict__ const u_d, 
// 					int8_t* __restrict__ const v_d, 
// 					int8_t* __restrict__ const x_d, 
// 					int8_t* __restrict__ const y_d, 
// 					int8_t* __restrict__ const x2_d, 
// 					int8_t* __restrict__ const y2_d, 
// 					int8_t* __restrict__ const s_d, 
// 					uint8_t* __restrict__ const p_d, 
// 					int32_t* __restrict__ const H_d, 
// 					int* __restrict__ const off_d, 
// 					int* __restrict__ const off_end_d, 
// 					const int* __restrict__ const qlen_d, 
// 					const uint8_t* __restrict__ const query_d, 
// 					const int* __restrict__ const tlen_d, 
// 					const uint8_t* __restrict__ const target_d, 
// 					const int8_t m, 
// 					const int8_t* __restrict__ const mat,
// 					int8_t q, int8_t e, int8_t q2, int8_t e2, const int w_d, const int zdrop, const int end_bonus, const int flag, 
// 					ksw_extz_t* __restrict__ const ez_d,
// 					const uint64_t* __restrict__ const tlen_ps_d, 
// 					const uint64_t* __restrict__ const qlen_ps_d, 
// 					const uint64_t* __restrict__ const p_ps_d,
// 					const uint64_t* __restrict__ const off_ps_d)
// {
// 	const int qlen = qlen_d[blockIdx.x];
// 	const int tlen = tlen_d[blockIdx.x];
// 	const uint8_t* const target = target_d + tlen_ps_d[blockIdx.x];
// 	const uint8_t* const query = query_d + qlen_ps_d[blockIdx.x];
// 	uint8_t* const p = p_d + p_ps_d[blockIdx.x];
// 	int8_t* const u = u_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const v = v_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const x = x_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const y = y_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const x2 = x2_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const y2 = y2_d + tlen_ps_d[blockIdx.x];
// 	int8_t* const s = s_d + tlen_ps_d[blockIdx.x];
// 	int32_t* const H = H_d + tlen_ps_d[blockIdx.x];
// 
// 	int* const off = !(flag&KSW_EZ_SCORE_ONLY) ? off_d + off_ps_d[blockIdx.x] : 0;
// 	int* const off_end = !(flag&KSW_EZ_SCORE_ONLY) ? off_end_d + off_ps_d[blockIdx.x] : 0;
// 	
// 	ksw_extz_t ez_local;
// 
// 	if (m <= 1 || qlen <= 0 || tlen <= 0) return; // end due to invalid alignment
// 
// 	int n_col_;
// 	const int with_cigar = !(flag&KSW_EZ_SCORE_ONLY), approx_max = !!(flag&KSW_EZ_APPROX_MAX);
// 	
// 	int32_t H0 = 0, last_H0_t = 0;
// 
// 	ez_local.max_q = ez_local.max_t = ez_local.mqe_t = ez_local.mte_q = -1;
// 	ez_local.max = 0, ez_local.score = ez_local.mqe = ez_local.mte = KSW_NEG_INF;
// 	ez_local.n_cigar = 0, ez_local.zdropped = 0, ez_local.reach_end = 0;
// 
// 	int tmp;
// 	if (q2 + e2 < q + e) tmp = q, q = q2, q2 = tmp, tmp = e, e = e2, e2 = tmp; // make sure q+e no larger than q2+e2
// 	
// 	const int8_t qe = q + e;
// 	const int8_t qe2 = q2 + e2;
// 	const int8_t m1 = m-1; 
// 
// 	int w = w_d;
// 	if (w < 0) w = tlen > qlen? tlen : qlen; // set bandwidth in case it is negative (non-banded alignment)
// 	const int wl = w; 
// 	const int wr = w;
// 	const int tlen_ = (tlen + 15) / 16;										// round to multiple of 16
// 	n_col_ = qlen < tlen? qlen : tlen;
//     n_col_ = ((n_col_ < w + 1? n_col_ : w + 1) + 15) / 16 + 1;              // round to multiple of 16
// 	const int qlen_ = (qlen + 15) / 16;                                     // round to multiple of 16
// 
// 	const int8_t sc_mch = mat[0];
// 	const int8_t sc_mis = mat[1];
// 	const int8_t sc_N = mat[m*m-1] == 0? -e2 : mat[m*m-1];
// 
// 	int8_t max_sc = mat[0];
// 	int8_t min_sc = mat[1];
// 
// 	for (int t = 1; t < m * m; ++t) {					// set max_sc to maximum score in mat, and min_sc to minimum score in mat
// 		max_sc = max_sc > mat[t] ? max_sc : mat[t];
// 		min_sc = min_sc < mat[t] ? min_sc : mat[t];
// 	}
// 	
// 	if (-min_sc > 2 * (q + e)) return; /* otherwise, we won't see any mismatches */ 
// 
// 	int long_thres = e != e2? (q2 - q) / (e - e2) - 1 : 0; // if double affine, set the threshold for long gaps(?) to ((q2 - q) / (e - e2) - 1), otherwise 0
// 	if (q2 + e2 + long_thres * e2 > q + e + long_thres * e)
// 		++long_thres;
// 	const int long_diff = long_thres * (e - e2) - (q2 - q) - e2;
// 	
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16) 
// 			u[threadIdx.x + i] = -q - e; 
// 	__syncthreads();
// 	 
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16) 
// 			v[threadIdx.x + i] = -q - e; 
// 	__syncthreads();
// 	 
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16)
// 			x[threadIdx.x + i] = -q - e; 
// 	__syncthreads();
// 	 
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16) 
// 			y[threadIdx.x + i] = -q - e; 
// 	__syncthreads();
// 	 
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16) 
// 			x2[threadIdx.x + i] = -q2 - e2; 
// 	__syncthreads();
// 	 
// 	for(size_t i = 0; i < tlen_*16; i += blockDim.x) 
// 		if(threadIdx.x + i < tlen_*16) 
// 			y2[threadIdx.x + i] = -q2 - e2; 
// 	__syncthreads();
// 	
// 	if (!approx_max) { // if !approximated alignment 
// 		for (size_t t = 0; t < tlen_*16; t += blockDim.x) {
// 			const int tid = threadIdx.x + t;
// 			if (tid < tlen_*16)
// 				H[tid] = KSW_NEG_INF; // initialize to -inf (gmem)
// 		}
// 		__syncthreads();
// 	}
// 
// 	// if(threadIdx.x == 0 && blockIdx.x == 58){
// 	// 	printf("qlen: %d\n", qlen);
// 	// 	for(int i = 0; i < qlen; i++){
// 	// 		printf("%c", query[i] + '0');
// 	// 	}
// 	// 	printf("\n");
// 	// 	printf("tlen: %d\n", tlen);
// 	// 	for(int i = 0; i < tlen; i++){
// 	// 		printf("%c", target[i] + '0');
// 	// 	}
// 	// 	printf("\n");
// 	// 	printf("%d %d %d %d %d\n", w_d, p_ps_d[blockIdx.x], tlen_ps_d[blockIdx.x], qlen_ps_d[blockIdx.x], off_ps_d[blockIdx.x]);
// 	// }
// 	// 
// 	// __syncthreads();
// 
// 
// 	int last_st = -1;
// 	int last_en = -1;
// 	
// 	// alignment main loop 
// 	for (int r = 0; r < qlen + tlen - 1; ++r) {
// 
// 		int st = 0;
// 		int en = tlen - 1;
// 		int st0;
// 		int en0; 
// 		int st_; 
// 		int en_;
// 		int8_t x1, x21, v1;
// 		// const uint8_t* const qrr = query + (qlen - 1 - r);
// 
// 		/* find the boundaries */
// 		if (st < r - qlen + 1) st = r - qlen + 1;
// 		if (en > r) en = r;
// 		if (st < (r-wr+1)>>1) st = (r-wr+1)>>1; 	/* take the ceil */
// 		if (en > (r+wl)>>1) en = (r+wl)>>1; 		/* take the floor */
// 		if (st > en) {
// 			ez_local.zdropped = 1;
// 			break;
// 		}
// 
// 		st0 = st, en0 = en;
// 		st = st / 16 * 16, en = (en + 16) / 16 * 16 - 1;
// 		
// 		/* set boundary conditions */
// 		if (st > 0) {
// 			if (st - 1 >= last_st && st - 1 <= last_en) {
// 				x1 = x[st - 1], x21 = x2[st - 1], v1 = v[st - 1];	/* (r-1,s-1) calculated in the last round */
// 			} else {
// 				x1 = -q - e, x21 = -q2 - e2;
// 				v1 = -q - e;
// 			}
// 		} else {
// 			x1 = -q - e, x21 = -q2 - e2;
// 			v1 = r == 0? -q - e : r < long_thres? -e : r == long_thres? long_diff : -e2;
// 		}
// 
// 		if (en >= r) {
// 			y[r] = - q - e, y2[r] = -q2 - e2; 	// ((int8_t*)y)[r] = -q - e, ((int8_t*)y2)[r] = -q2 - e2;
// 			u[r] = r == 0? -q - e : r < long_thres? -e : r == long_thres? long_diff : -e2;
// 		}
// 
// 		/* loop fission: set scores first */
// 		if (!(flag & KSW_EZ_GENERIC_SC)) {
// 
// 			const int iter = ((en0 - st0)/16 + 1)*16 + st0;
// 
// 			assert(((en0 - st0)/16 + 1)*16 + st0 <= (tlen_ + 1) * 16);
// 			
// 			for (int t = st0; t < iter; t += blockDim.x) {
// 				const int tid = t + threadIdx.x;
// 				if (tid < iter){
// 					const uint8_t tmp = target[tid] == query[qlen - 1 - r + tid] ? sc_mch : sc_mis;
// 					uint8_t mask = target[tid] == m1 ? 1 : 0;
// 					mask *= (query[qlen - 1 - r + tid] == m1 ? 1 : 0);
// 					s[tid] = mask ? sc_N : tmp;
// 				}
// 				
// 			}
// 			__syncthreads();
// 			
// 		} else {
// 
// 			for (int t = st0; t <= en0; t += blockDim.x){
// 				const int tid = threadIdx.x + t;
// 				if (tid <= en0){
// 					s[tid] = mat[target[tid] * m + query[qlen - 1 - r + tid]]; // ((uint8_t*)s)[t] = mat[sf[t] * m + qrr[t]];
// 				}
// 			}
// 			__syncthreads();
// 		}							
// 
// 		st_ = st / 16, en_ = en / 16;
// 
// 		assert(en_ - st_ + 1 <= n_col_);
// 
// 		if (!with_cigar) { // score only
// 			
// 			int8_t x1_local = x1, x21_local = x21, v1_local = v1;
// 
// 			for (int t = st; t <= en; t += blockDim.x) {
// 
// 				const int tid = threadIdx.x + t;
// 				
// 				if (tid <= en){
// 
// 					int8_t x_val = x[tid];
// 					int8_t x2_val = x2[tid];
// 					int8_t v_val = v[tid];
// 
// 					int8_t xt1 = __shfl_up(x_val, 1);
// 					int8_t vt1 = __shfl_up(v_val, 1);
// 					int8_t x2t1 = __shfl_up(x2_val, 1);
// 
// 					if(threadIdx.x == 0){
// 						xt1 = x1_local;
// 						x1_local = (tid + blockDim.x - 1) < (tlen_*16) ? x[tid + blockDim.x - 1] : x1_local;
// 						x2t1 = x21_local;
// 						x21_local = (tid + blockDim.x - 1) < (tlen_*16) ? x2[tid + blockDim.x - 1] : x21_local;
// 						vt1 = v1_local;
// 						v1_local = (tid + blockDim.x - 1) < (tlen_*16) ? v[tid + blockDim.x - 1] : v1_local;
// 					}
// 						
// 					int8_t a = xt1 + vt1;										
// 					int8_t ut = u[tid]; 									
// 					int8_t b = y[tid] + ut; 							
// 					
// 					int8_t z = s[tid];							
// 					
// 					int8_t a2 = x2t1 + vt1; 							
// 					int8_t b2 = y2[tid] + ut;				
// 					z = z > a ? z : a;
// 					z = z > b ? z : b;
// 					z = z > a2 ? z : a2;
// 					z = z > b2 ? z : b2;
// 					z = z < sc_mch ? z : sc_mch;
// 					u[tid] = z - vt1; 		
// 					v[tid] = z - ut;  		
// 					a = a - (z - q);   		
// 					b = b - (z - q);   		
// 					a2 = a2 - (z - q2);   	
// 					b2 = b2 - (z - q2);   	
// 					x[tid]  = (a > 0 ? a : 0) - qe;
// 					y[tid]  = (b > 0 ? b : 0) - qe;
// 					x2[tid] = (a2 > 0 ? a2 : 0) - qe2;
// 					y2[tid] = (b2 > 0 ? b2 : 0) - qe2;
// 					
// 				}
// 				
// 			}
// 
// 			__syncthreads();
// 
// 		} else if (!(flag&KSW_EZ_RIGHT)) { /* gap left-alignment */
// 			
// 			// int8_t* const pr = p + ((size_t)r * n_col_ - st_)*16; // __m128i *pr = p + (size_t)r * n_col_ - st_;
// 			const uint64_t size = (uint64_t)r * n_col_ * 16 - st;
// 			off[r] = st, off_end[r] = en;
// 
// 			int8_t x1_local = x1;
// 			int8_t x21_local = x21;
// 			int8_t v1_local = v1;
// 			
// 			for (int t = st; t <= en; t += blockDim.x) {
// 
// 				const int tid = threadIdx.x + t;
// 
// 				if (tid <= en){
// 
// 					int8_t x_val = x[tid];
// 					int8_t x2_val = x2[tid];
// 					int8_t v_val = v[tid];
// 
// 					int8_t xt1 = __shfl_up(x_val, 1);
// 					int8_t vt1 = __shfl_up(v_val, 1);
// 					int8_t x2t1 = __shfl_up(x2_val, 1);
// 
// 					if(threadIdx.x == 0){
// 						// const int idx = (tid + blockDim.x - 1) <= en ? (tid + blockDim.x - 1) : tid;
// 						xt1 = x1_local;
// 						x1_local = (tid + blockDim.x - 1) < (tlen_*16) ? x[tid + blockDim.x - 1] : x1_local;
// 						x2t1 = x21_local;
// 						x21_local = (tid + blockDim.x - 1) < (tlen_*16) ? x2[tid + blockDim.x - 1] : x21_local;
// 						vt1 = v1_local;
// 						v1_local = (tid + blockDim.x - 1) < (tlen_*16) ? v[tid + blockDim.x - 1] : v1_local;
// 					}
// 				
// 					int8_t a = xt1 + vt1;										
// 					int8_t ut = u[tid]; 									
// 					int8_t b = y[tid] + ut; 							
// 					
// 					int8_t z = s[tid];							
// 					
// 					int8_t a2 = x2t1 + vt1; 							
// 					int8_t b2 = y2[tid] + ut;
// 				
// 					int8_t d = a > z ? 1 : 0; 		
// 					
// 					z = z > a ? z : a;
// 					d = b > z ? 2 : d; 	
// 					z = z > b ? z : b;
// 					d = a2 > z ? 3 : d; 	
// 					z = z > a2 ? z : a2;
// 					d = b2 > z ? 4 : d; 	
// 					z = z > b2 ? z : b2;
// 					z = z < sc_mch ? z : sc_mch;
// 
// 					u[tid] = z - vt1;
// 					v[tid] = z - ut; 
// 
// 					a = a - (z - q);   									
// 					b = b - (z - q);   
// 					a2 = a2 - (z - q2);   						
// 					b2 = b2 - (z - q2);   						
// 
// 					x[tid] = (a > 0 ? a : 0)  - qe;
// 					d = a > 0 ? 0x08 : 0;
// 					y[tid] = (b > 0 ? b : 0) - qe;
// 					d = b > 0 ? 0x10 : 0;
// 					x2[tid] = (a2 > 0 ? a2 : 0) - qe2;
// 					d = a2 > 0 ? 0x20 : 0;
// 					y2[tid] = (b2 > 0 ? b2 : 0) - qe2;
// 					d = b2 > 0 ? 0x40 : 0;
// 
// 					p[size + tid] = d; 
// 				}
// 				
// 			}
// 
// 			__syncthreads();
// 
// 		} else { /* gap right-alignment */
// 			
// 			const uint64_t size = (uint64_t)r * (n_col_*16) - st;
// 			off[r] = st, off_end[r] = en;
// 
// 			int8_t x1_local = x1, x21_local = x21, v1_local = v1;
// 
// 			for (int t = st; t <= en; t += blockDim.x) {
// 
// 				const int tid = threadIdx.x + t;
// 
// 				if (tid <= en){
// 
// 					const int8_t x_val = x[tid];
// 					const int8_t x2_val = x2[tid];
// 					const int8_t v_val = v[tid];
// 
// 					int8_t xt1 = __shfl_up(x_val, 1);
// 					int8_t vt1 = __shfl_up(v_val, 1);
// 					int8_t x2t1 = __shfl_up(x2_val, 1);
// 
// 					if(threadIdx.x == 0){
// 						xt1 = x1_local;
// 						x1_local = (tid + blockDim.x - 1) < (tlen_*16) ? x[tid + blockDim.x - 1] : x1_local;
// 						x2t1 = x21_local;
// 						x21_local = (tid + blockDim.x - 1) < (tlen_*16) ? x2[tid + blockDim.x - 1] : x21_local;
// 						vt1 = v1_local;
// 						v1_local = (tid + blockDim.x - 1) < (tlen_*16) ? v[tid + blockDim.x - 1] : v1_local;
// 					}
// 
// 					int8_t a = xt1 + vt1;										
// 					int8_t ut = u[tid]; 									
// 					int8_t b = y[tid] + ut; 							
// 					
// 					int8_t z = s[tid];							
// 					
// 					int8_t a2 = x2t1 + vt1; 							
// 					int8_t b2 = y2[tid] + ut;
// 				
// 					int8_t d;
// 
// 					d = z > a ? 0 : 1; 		
// 					z = z > a ? z : a;
// 					d = z > b ? d : 2; 	
// 					z = z > b ? z : b;
// 					d = z > a2 ? d : 3; 	
// 					z = z > a2 ? z : a2;
// 					d = z > b2 ? d : 4; 	
// 					z = z > b2 ? z : b2;
// 					z = z < sc_mch ? z : sc_mch;
// 
// 					u[tid] = z - vt1;
// 					v[tid] = z - ut; 
// 
// 					a = a - (z - q);   									
// 					b = b - (z - q);   													
// 					a2 = a2 - (z - q2);   						
// 					b2 = b2 - (z - q2);   						
// 
// 					x[tid] = (a > 0 ? a : 0)  - qe;
// 					d = a > 0 ? 0x08 : 0;
// 					y[tid] = (b > 0 ? b : 0) - qe;
// 					d = b > 0 ? 0x10 : 0;
// 					x2[tid] = (a2 > 0 ? a2 : 0) - qe2;
// 					d = a2 > 0 ? 0x20 : 0;
// 					y2[tid] = (b2 > 0 ? b2 : 0) - qe2;
// 					d = b2 > 0 ? 0x40 : 0;
// 
// 					p[size + tid] = d; 
// 				}
// 			}
// 
// 			__syncthreads();
// 
// 		}
// 
// 		if (!approx_max) { /* find the exact max with a 32-bit score array */
// 
// 			int32_t max_H, max_t;
// 			/* compute H[], max_H and max_t */
// 			if (r > 0) {
// 
// 				int32_t max_H_local, max_t_local;
// 				
// 				max_H = en0 > 0? H[en0-1] + u[en0] : H[en0] + v[en0]; /* special casing the last element */
// 				max_H_local = max_H;
// 				H[en0] = en0 > 0? H[en0-1] + u[en0] : H[en0] + v[en0];
// 				max_t = en0;
// 				max_t_local = en0;
// 
// 				for (int t = st0; t < en0; t+=blockDim.x) {			/* this implements: H[t]+=v8[t]-qe; if(H[t]>max_H) max_H=H[t],max_t=t; */
// 					const int tid = threadIdx.x + t;
// 					if (tid < en0) {
// 						H[tid] += v[tid];									
// 						const int32_t tmp = H[tid] > max_H_local ? 1: 0; 		
// 						max_H_local = tmp ? H[tid] : max_H_local;
// 						max_t_local = tmp ? tid : max_t_local;
// 					} 
// 				} 
// 				__syncthreads();
// 				
// 				if (max_H_local <= max_H) max_H_local = INT32_MIN, max_t_local = -1;
// 				for(int offset = blockDim.x/2; offset > 0; offset /= 2){
// 					int tmp_H = __shfl_down(max_H_local, offset);
// 					int tmp_t = __shfl_down(max_t_local, offset);
// 
// 					if (tmp_H > max_H_local) max_H_local = tmp_H, max_t_local = tmp_t;
// 				}
// 
// 				__syncthreads();
// 				
// 
// 				max_H = __shfl(max_H_local, 0);
// 				max_t = __shfl(max_t_local, 0);
// 
// 				__syncthreads();
// 
// 				/*for (t = en1; t < en0; ++t) {  // for the rest of values that haven't been computed with SSE 
// 					H[t] += (int32_t)v[t];
// 					if (H[t] > max_H)
// 						max_H = H[t], max_t = t;
// 				}*/
// 
// 			} else H[0] = v[0] - qe, max_H = H[0], max_t = 0; /* special casing r==0 */
// 
// 			/* update ez */
// 			if (en0 == tlen - 1 && H[en0] > ez_local.mte)
// 				ez_local.mte = H[en0], ez_local.mte_q = r - en0;
// 			if (r - st0 == qlen - 1 && H[st0] > ez_local.mqe)
// 				ez_local.mqe = H[st0], ez_local.mqe_t = st0;
// 			if (ksw_apply_zdrop_gpu(&ez_local, 1, max_H, r, max_t, zdrop, e2)) break; // if score drops too fast, interrupt alignment
// 			if (r == qlen + tlen - 2 && en0 == tlen - 1)
// 				ez_local.score = H[tlen - 1];
// 
// 		} else { /* find approximate max; Z-drop might be inaccurate, too. */
// 
// 			if (r > 0) {
// 				if (last_H0_t >= st0 && last_H0_t <= en0 && last_H0_t + 1 >= st0 && last_H0_t + 1 <= en0) {
// 					int32_t d0 = v[last_H0_t];
// 					int32_t d1 = u[last_H0_t + 1];
// 					if (d0 > d1) H0 += d0;
// 					else H0 += d1, ++last_H0_t;
// 				} else if (last_H0_t >= st0 && last_H0_t <= en0) {
// 					H0 += v[last_H0_t];
// 				} else {
// 					++last_H0_t, H0 += u[last_H0_t];
// 				}
// 			} else H0 = v[0] - qe, last_H0_t = 0;
// 			if ((flag & KSW_EZ_APPROX_DROP) && ksw_apply_zdrop_gpu(&ez_local, 1, H0, r, last_H0_t, zdrop, e2)) break;
// 			if (r == qlen + tlen - 2 && en0 == tlen - 1)
// 				ez_local.score = H0;
// 
// 		}
// 		
// 		last_st = st, last_en = en;
// 	
// 		//for (t = st0; t <= en0; ++t) printf("(%d,%d)\t(%d,%d,%d,%d)\t%d\n", r, t, ((int8_t*)u)[t], ((int8_t*)v)[t], ((int8_t*)x)[t], ((int8_t*)y)[t], H[t]); // for debugging
// 	}
// 
// 	
// 	ez_d[blockIdx.x] = ez_local;
// 
// 	
// 	// kfree(km, mem);
// 	// if (!approx_max) kfree(km, H);
// 	// if (with_cigar) { // backtrack
// 	// 	int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
// 	// 	if (!ez->zdropped && !(flag&KSW_EZ_EXTZ_ONLY)) {
// 	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, tlen-1, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
// 	// 	} else if (!ez->zdropped && (flag&KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
// 	// 		ez->reach_end = 1;
// 	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, ez->mqe_t, qlen-1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
// 	// 	} else if (ez->max_t >= 0 && ez->max_q >= 0) {
// 	// 		ksw_backtrack(km, 1, rev_cigar, 0, (uint8_t*)p, off, off_end, n_col_*16, ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
// 	// 	}
// 	// 
// 	// 	// // @todo: check whether we can remove it 
// 	// 	// if (flag & KSW_EZ_EQX) {
// 	// 	// 	int32_t nc0 = ez->n_cigar;
// 	// 	// 	uint32_t *ci0;
// 	// 	// 	ci0 = (uint32_t*)kmalloc(km, nc0 * sizeof(uint32_t));
// 	// 	// 	memcpy(ci0, ez->cigar, nc0 * sizeof(uint32_t));
// 	// 	// 	ksw_cigar2eqx(km, query, target, nc0, ci0, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
// 	// 	// 	kfree(km, ci0);
// 	// 	// }
// 	// 	kfree(km, mem2); kfree(km, off);
// 	// }
// }