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
 * GPU wrapper functions for KSW2 alignment kernels
 * 
 * These functions provide a C-callable interface to the HIP GPU kernels,
 * handling memory allocation, data transfer, and kernel invocation.
 */

#include <hip/hip_runtime.h>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <vector>

#ifdef HAVE_KALLOC
#include "kalloc.h"
#endif

#include "ksw2.h"
#include "mm_profiler.h"

/* Forward declarations of GPU kernels (defined in separate .cpp files) */
__global__ void ksw_extd2_gpu(
    int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y, 
    int8_t* const x2, int8_t* const y2, int8_t* const s, int8_t* p, 
    int32_t* H, int* off, int* const off_end,
    int qlen, const uint8_t *query, int tlen, const uint8_t *target, 
    int8_t m, const int8_t *mat,
    int8_t q, int8_t e, int8_t q2, int8_t e2, int w, int zdrop, 
    int end_bonus, int flag, ksw_extz_t *ez);

__global__ void ksw_extz2_gpu(
    int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y, 
    int8_t* const s, int8_t* p, int32_t* H, int* off, int* const off_end,
    int qlen, const uint8_t *query, int tlen, const uint8_t *target, 
    int8_t m, const int8_t *mat,
    int8_t q, int8_t e, int w, int zdrop, int end_bonus, int flag, ksw_extz_t *ez);

#define CHECK_HIP(call)                                                         \
{                                                                               \
    const hipError_t err = call;                                                \
    if (err != hipSuccess) {                                                    \
        fprintf(stderr, "GPU Error - %s:%d '%s'\n", __FILE__, __LINE__,         \
                hipGetErrorString(err));                                        \
        return;                                                                 \
    }                                                                           \
}

#define CHECK_HIP_RET(call, retval)                                             \
{                                                                               \
    const hipError_t err = call;                                                \
    if (err != hipSuccess) {                                                    \
        fprintf(stderr, "GPU Error - %s:%d '%s'\n", __FILE__, __LINE__,         \
                hipGetErrorString(err));                                        \
        return retval;                                                          \
    }                                                                           \
}

extern "C" {

/**
 * GPU-accelerated double-affine gap alignment (wrapper for ksw_extd2_gpu kernel)
 * 
 * This function has the same signature as ksw_extd2_sse and can be used as a
 * drop-in replacement when GPU acceleration is desired.
 */
void ksw_extd2_gpu_wrapper(void *km, int qlen, const uint8_t *query, int tlen, const uint8_t *target,
                           int8_t m, const int8_t *mat, int8_t gapo, int8_t gape, int8_t gapo2, int8_t gape2,
                           int w, int zdrop, int end_bonus, int flag, ksw_extz_t *ez)
{
    MM_PROFILE_SCOPE_ALIGN("ksw_extd2_gpu");
    
    if (m <= 1 || qlen <= 0 || tlen <= 0) return;
    
    // Initialize output structure
    ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
    ez->max = 0, ez->mqe = ez->mte = KSW_NEG_INF;
    ez->n_cigar = 0, ez->zdropped = 0, ez->reach_end = 0;
    ez->score = KSW_NEG_INF;

    // Create reversed query sequence (GPU kernel expects reversed query)
    std::vector<uint8_t> rev_qseq(qlen);
    for (int i = 0; i < qlen; i++) {
        rev_qseq[i] = query[qlen - 1 - i];
    }

    // Calculate memory sizes
    if (w < 0) w = (tlen > qlen) ? tlen : qlen;
    int tlen_ = (tlen + 15) / 16;
    int n_col_ = (qlen < tlen) ? qlen : tlen;
    n_col_ = ((n_col_ < w + 1 ? n_col_ : w + 1) + 15) / 16 + 1;
    int qlen_ = (qlen + 15) / 16;

    
    uint8_t *qseq_d = nullptr, *tseq_d = nullptr;
    int8_t *mat_d = nullptr;
    ksw_extz_t *ez_d = nullptr;
    int32_t *H = nullptr;
    int8_t *p = nullptr;
    int *off_d = nullptr, *off_r_d = nullptr;
    int8_t *u = nullptr, *v = nullptr, *x = nullptr, *y = nullptr, *x2 = nullptr, *y2 = nullptr, *s = nullptr;

    
    CHECK_HIP(hipMalloc((void**)&qseq_d, qlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMalloc((void**)&tseq_d, tlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));
    CHECK_HIP(hipMalloc((void**)&u, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&v, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&x, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&y, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&x2, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&y2, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&s, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&H, tlen_ * 16 * sizeof(int32_t)));
    
    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        CHECK_HIP(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int)));
        CHECK_HIP(hipMalloc((void**)&off_r_d, (qlen + tlen - 1) * sizeof(int)));
    }

    
    CHECK_HIP(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
    CHECK_HIP(hipMemset(s, 0, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMemset(qseq_d, 0, qlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMemset(tseq_d, 0, tlen_ * 16 * sizeof(uint8_t)));

    
    CHECK_HIP(hipMemcpy(qseq_d, rev_qseq.data(), qlen * sizeof(uint8_t), hipMemcpyHostToDevice));
    CHECK_HIP(hipMemcpy(tseq_d, target, tlen * sizeof(uint8_t), hipMemcpyHostToDevice));
    CHECK_HIP(hipMemcpy(mat_d, mat, 25 * sizeof(int8_t), hipMemcpyHostToDevice));

    
    ksw_extd2_gpu<<<1, 64>>>(u, v, x, y, x2, y2, s, p, H, off_d, off_r_d,
                             qlen, qseq_d, tlen, tseq_d, m, mat_d,
                             gapo, gape, gapo2, gape2, w, zdrop, end_bonus, flag, ez_d);

    CHECK_HIP(hipGetLastError());
    CHECK_HIP(hipDeviceSynchronize());

    // Copy only GPU-computed fields (not cigar/m_cigar/n_cigar which are host memory management)
    ksw_extz_t ez_tmp;
    CHECK_HIP(hipMemcpy(&ez_tmp, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
    ez->max = ez_tmp.max;
    ez->zdropped = ez_tmp.zdropped;
    ez->max_q = ez_tmp.max_q;
    ez->max_t = ez_tmp.max_t;
    ez->mqe = ez_tmp.mqe;
    ez->mqe_t = ez_tmp.mqe_t;
    ez->mte = ez_tmp.mte;
    ez->mte_q = ez_tmp.mte_q;
    ez->score = ez_tmp.score;
    ez->reach_end = ez_tmp.reach_end;
    ez->n_cigar = 0;  // Reset for new backtracking

    // backtracking if CIGAR is needed
    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        int8_t *p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t));
        int *off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
        int *off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));

        CHECK_HIP(hipMemcpy(p_host, p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));
        CHECK_HIP(hipMemcpy(off, off_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
        CHECK_HIP(hipMemcpy(off_end, off_r_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));

        int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);
        
        static int call_count = 0;
        call_count++;
        
        // Debug: print values used for backtracking
        // printf("[GPU extd2 #%d] qlen=%d tlen=%d score=%d zdropped=%d reach_end=%d mqe=%d mqe_t=%d max=%d max_t=%d max_q=%d end_bonus=%d flag=0x%x\n",
        //        call_count, qlen, tlen, ez->score, ez->zdropped, ez->reach_end, ez->mqe, ez->mqe_t, (int)ez->max, ez->max_t, ez->max_q, end_bonus, flag);
        
        
        // if (flag & KSW_EZ_EXTZ_ONLY) {
        //     printf("[GPU] EXTZ_ONLY check: mqe(%d) + end_bonus(%d) = %d vs max(%d) => %s\n",
        //            ez->mqe, end_bonus, ez->mqe + end_bonus, (int)ez->max,
        //            (ez->mqe + end_bonus > (int)ez->max) ? "REACH_END" : "ZDROP");
        // }
        
        if (!ez->zdropped && !(flag & KSW_EZ_EXTZ_ONLY)) {
            // printf("[GPU] Using tlen-1=%d, qlen-1=%d for backtrack\n", tlen-1, qlen-1);
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          tlen - 1, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
            // printf("[GPU extd2 #%d] qlen=%d tlen=%d score=%d flag=0x%x CIGAR(%d ops): ", 
            //        call_count, qlen, tlen, ez->score, flag, ez->n_cigar);
            // for (int i = 0; i < ez->n_cigar; ++i) {
            //     printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);
            // }
            // printf("\n");
        } else if (!ez->zdropped && (flag & KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
            ez->reach_end = 1;
            // printf("[GPU EXTZ_ONLY reach_end] Using mqe_t=%d, qlen-1=%d for backtrack\n", ez->mqe_t, qlen-1);
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          ez->mqe_t, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
            // printf("[GPU extd2 #%d EXTZ_ONLY] qlen=%d tlen=%d score=%d flag=0x%x CIGAR(%d ops): ", 
            //        call_count, qlen, tlen, ez->score, flag, ez->n_cigar);
            // for (int i = 0; i < ez->n_cigar; ++i) {
            //     printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);
            // }
            // printf("\n");
        } else if (ez->max_t >= 0 && ez->max_q >= 0) {
            // printf("[GPU zdrop] Using max_t=%d, max_q=%d for backtrack\n", ez->max_t, ez->max_q);
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
            // printf("[GPU extd2 #%d zdrop] qlen=%d tlen=%d score=%d flag=0x%x CIGAR(%d ops): ", 
            //        call_count, qlen, tlen, ez->score, flag, ez->n_cigar);
            // for (int i = 0; i < ez->n_cigar; ++i) {
            //     printf("%u%c", ez->cigar[i] >> 4, "MIDNSHP=XB"[ez->cigar[i] & 0xf]);
            // }
            // printf("\n");
        } 

        free(p_host);
        free(off);
        free(off_end);
    }

    // Free device memory
    hipFree(qseq_d);
    hipFree(tseq_d);
    hipFree(mat_d);
    hipFree(ez_d);
    hipFree(u);
    hipFree(v);
    hipFree(x);
    hipFree(y);
    hipFree(x2);
    hipFree(y2);
    hipFree(s);
    hipFree(p);
    hipFree(H);
    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        hipFree(off_d);
        hipFree(off_r_d);
    }
}

/**
 * GPU-accelerated single-affine gap alignment (wrapper for ksw_extz2_gpu kernel)
 */
void ksw_extz2_gpu_wrapper(void *km, int qlen, const uint8_t *query, int tlen, const uint8_t *target,
                           int8_t m, const int8_t *mat, int8_t q, int8_t e, int w, int zdrop,
                           int end_bonus, int flag, ksw_extz_t *ez)
{
    if (m <= 1 || qlen <= 0 || tlen <= 0) return;

    // Initialize output structure
    ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
    ez->max = 0, ez->mqe = ez->mte = KSW_NEG_INF;
    ez->n_cigar = 0, ez->zdropped = 0, ez->reach_end = 0;
    ez->score = KSW_NEG_INF;

    // Create reversed query sequence
    std::vector<uint8_t> rev_qseq(qlen);
    for (int i = 0; i < qlen; i++) {
        rev_qseq[i] = query[qlen - 1 - i];
    }

    // Calculate memory sizes
    if (w < 0) w = (tlen > qlen) ? tlen : qlen;
    int tlen_ = (tlen + 15) / 16;
    int n_col_ = (qlen < tlen) ? qlen : tlen;
    n_col_ = ((n_col_ < w + 1 ? n_col_ : w + 1) + 15) / 16 + 1;
    int qlen_ = (qlen + 15) / 16;

    // Device pointers
    uint8_t *qseq_d = nullptr, *tseq_d = nullptr;
    int8_t *mat_d = nullptr;
    ksw_extz_t *ez_d = nullptr;
    int32_t *H = nullptr;
    int8_t *p = nullptr;
    int *off_d = nullptr, *off_r_d = nullptr;
    int8_t *u = nullptr, *v = nullptr, *x = nullptr, *y = nullptr, *s = nullptr;

    // Allocate device memory
    CHECK_HIP(hipMalloc((void**)&qseq_d, qlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMalloc((void**)&tseq_d, tlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMalloc((void**)&mat_d, 25 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&ez_d, sizeof(ksw_extz_t)));
    CHECK_HIP(hipMalloc((void**)&u, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&v, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&x, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&y, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&s, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMalloc((void**)&H, tlen_ * 16 * sizeof(int32_t)));

    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        CHECK_HIP(hipMalloc((void**)&off_d, (qlen + tlen - 1) * sizeof(int)));
        CHECK_HIP(hipMalloc((void**)&off_r_d, (qlen + tlen - 1) * sizeof(int)));
    }

    // Initialize device memory
    CHECK_HIP(hipMemset(ez_d, 0, sizeof(ksw_extz_t)));
    CHECK_HIP(hipMemset(s, 0, tlen_ * 16 * sizeof(int8_t)));
    CHECK_HIP(hipMemset(qseq_d, 0, qlen_ * 16 * sizeof(uint8_t)));
    CHECK_HIP(hipMemset(tseq_d, 0, tlen_ * 16 * sizeof(uint8_t)));

    // Copy data to device
    CHECK_HIP(hipMemcpy(qseq_d, rev_qseq.data(), qlen * sizeof(uint8_t), hipMemcpyHostToDevice));
    CHECK_HIP(hipMemcpy(tseq_d, target, tlen * sizeof(uint8_t), hipMemcpyHostToDevice));
    CHECK_HIP(hipMemcpy(mat_d, mat, 25 * sizeof(int8_t), hipMemcpyHostToDevice));

    // Launch kernel
    ksw_extz2_gpu<<<1, 64>>>(u, v, x, y, s, p, H, off_d, off_r_d,
                             qlen, qseq_d, tlen, tseq_d, m, mat_d,
                             q, e, w, zdrop, end_bonus, flag, ez_d);

    CHECK_HIP(hipGetLastError());
    CHECK_HIP(hipDeviceSynchronize());

    // Copy only GPU-computed fields (not cigar/m_cigar/n_cigar which are host memory management)
    ksw_extz_t ez_tmp;
    CHECK_HIP(hipMemcpy(&ez_tmp, ez_d, sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
    ez->max = ez_tmp.max;
    ez->zdropped = ez_tmp.zdropped;
    ez->max_q = ez_tmp.max_q;
    ez->max_t = ez_tmp.max_t;
    ez->mqe = ez_tmp.mqe;
    ez->mqe_t = ez_tmp.mqe_t;
    ez->mte = ez_tmp.mte;
    ez->mte_q = ez_tmp.mte_q;
    ez->score = ez_tmp.score;
    ez->reach_end = ez_tmp.reach_end;
    ez->n_cigar = 0;  // Reset for new backtracking

    // Handle backtracking if CIGAR is needed
    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        int8_t *p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t));
        int *off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
        int *off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));

        CHECK_HIP(hipMemcpy(p_host, p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));
        CHECK_HIP(hipMemcpy(off, off_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
        CHECK_HIP(hipMemcpy(off_end, off_r_d, (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));

        int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);

        if (!ez->zdropped && !(flag & KSW_EZ_EXTZ_ONLY)) {
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          tlen - 1, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
        } else if (!ez->zdropped && (flag & KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
            ez->reach_end = 1;
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          ez->mqe_t, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
        } else if (ez->max_t >= 0 && ez->max_q >= 0) {
            ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
                          ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
        }

        free(p_host);
        free(off);
        free(off_end);
    }

    // Free device memory
    hipFree(qseq_d);
    hipFree(tseq_d);
    hipFree(mat_d);
    hipFree(ez_d);
    hipFree(u);
    hipFree(v);
    hipFree(x);
    hipFree(y);
    hipFree(s);
    hipFree(p);
    hipFree(H);
    if (!(flag & KSW_EZ_SCORE_ONLY)) {
        hipFree(off_d);
        hipFree(off_r_d);
    }
}

} // extern "C"
