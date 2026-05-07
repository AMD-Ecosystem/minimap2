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
#include <memory>
#include <vector>

#ifdef HAVE_KALLOC
#include "kalloc.h"
#endif

#include "ksw2.h"
#include "ksw2_gpu_wrapper.h"
#include "mm_profiler.h"
#include "mm_log.h"

/* Forward declarations of GPU kernels (defined in separate .cpp files) */
__global__ void ksw_extd2_gpu(
    int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y,
    int8_t* const x2, int8_t* const y2, int8_t* const s, int8_t* p,
    int32_t* H, int* off, int* const off_end,
    int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t q, int8_t e, int8_t q2, int8_t e2, int w, int zdrop,
    int end_bonus, int flag, ksw_extz_t* ez);

__global__ void ksw_extz2_gpu(
    int8_t* const u, int8_t* const v, int8_t* const x, int8_t* const y,
    int8_t* const s, int8_t* p, int32_t* H, int* off, int* const off_end,
    int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t q, int8_t e, int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);

/* Custom deleter for device memory allocated with hipMallocAsync.
 * Calls hipFreeAsync on destruction; safe to call with nullptr. */
struct HipAsyncDeleter {
	hipStream_t stream;
	void operator()(void* p) const { hipFreeAsync(p, stream); }
};

template <typename T>
using gpu_ptr = std::unique_ptr<T, HipAsyncDeleter>;

/* Allocate device memory via hipMallocAsync and wrap in a gpu_ptr. */
template <typename T>
hipError_t gpu_alloc(gpu_ptr<T>& out, size_t bytes, const HipAsyncDeleter& del)
{
	T* raw = nullptr;
	hipError_t err = hipMallocAsync((void**)&raw, bytes, del.stream);
	if (err == hipSuccess)
		out.reset(raw);
	return err;
}

/* RAII guard for a HIP stream.  Syncs and destroys the stream on destruction.
 * Declare before gpu_ptr locals so it outlives them (reverse destruction order). */
struct StreamGuard {
	hipStream_t stream = nullptr;
	~StreamGuard()
	{
		if (stream) {
			hipStreamSynchronize(stream);
			hipStreamDestroy(stream);
		}
	}
};

/* Debug trace — define KSW_GPU_DEBUG to enable verbose GPU wrapper logging. */
#ifdef KSW_GPU_DEBUG
#define KSW_GPU_TRACE(...) fprintf(stderr, __VA_ARGS__)
static void print_cigar_debug(const char* tag, int call_id, int qlen, int tlen,
    int score, int flag, int n_cigar, const uint32_t* cigar)
{
	fprintf(stderr, "[GPU %s #%d] qlen=%d tlen=%d score=%d flag=0x%x CIGAR(%d ops): ",
	    tag, call_id, qlen, tlen, score, flag, n_cigar);
	for (int i = 0; i < n_cigar; ++i)
		fprintf(stderr, "%u%c", cigar[i] >> 4, "MIDNSHP=XB"[cigar[i] & 0xf]);
	fprintf(stderr, "\n");
}
#else
#define KSW_GPU_TRACE(...) ((void)0)
#endif

#define CHECK_HIP(call) \
	do { \
		const hipError_t err = call; \
		if (err != hipSuccess) { \
			mm_log_error("GPU Error: {}", hipGetErrorString(err)); \
			return; \
		} \
	} while (0)

extern "C" {

/**
 * GPU-accelerated double-affine gap alignment (wrapper for ksw_extd2_gpu kernel)
 * 
 * This function has the same signature as ksw_extd2_sse and can be used as a
 * drop-in replacement when GPU acceleration is desired.
 */
void ksw_extd2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t gapo, int8_t gape, int8_t gapo2, int8_t gape2,
    int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez)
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
	for (int i = 0; i < qlen; i++)
		rev_qseq[i] = query[qlen - 1 - i];

	// Calculate memory sizes
	if (w < 0) w = (tlen > qlen) ? tlen : qlen;
	int tlen_ = (tlen + 15) / 16;
	int n_col_ = (qlen < tlen) ? qlen : tlen;
	n_col_ = ((n_col_ < w + 1 ? n_col_ : w + 1) + 15) / 16 + 1;
	int qlen_ = (qlen + 15) / 16;

	// Create stream + RAII guard (declared first so it is destroyed last)
	hipStream_t stream = nullptr;
	CHECK_HIP(hipStreamCreate(&stream));
	StreamGuard stream_guard{stream};
	HipAsyncDeleter del{stream};

	// Allocate device memory — each pointer wrapped in gpu_ptr for automatic cleanup.
	// gpu_ptr destructors run before StreamGuard, so hipFreeAsync calls are
	// enqueued on the stream before it is synchronized and destroyed.
	gpu_ptr<uint8_t> qseq_d(nullptr, del);
	CHECK_HIP(gpu_alloc(qseq_d, qlen_ * 16 * sizeof(uint8_t), del));
	gpu_ptr<uint8_t> tseq_d(nullptr, del);
	CHECK_HIP(gpu_alloc(tseq_d, tlen_ * 16 * sizeof(uint8_t), del));
	gpu_ptr<int8_t> mat_d(nullptr, del);
	CHECK_HIP(gpu_alloc(mat_d, 25 * sizeof(int8_t), del));
	gpu_ptr<ksw_extz_t> ez_d(nullptr, del);
	CHECK_HIP(gpu_alloc(ez_d, sizeof(ksw_extz_t), del));
	gpu_ptr<int8_t> u(nullptr, del);
	CHECK_HIP(gpu_alloc(u, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> v(nullptr, del);
	CHECK_HIP(gpu_alloc(v, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> x(nullptr, del);
	CHECK_HIP(gpu_alloc(x, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> y(nullptr, del);
	CHECK_HIP(gpu_alloc(y, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> x2(nullptr, del);
	CHECK_HIP(gpu_alloc(x2, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> y2(nullptr, del);
	CHECK_HIP(gpu_alloc(y2, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> s(nullptr, del);
	CHECK_HIP(gpu_alloc(s, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> p(nullptr, del);
	CHECK_HIP(gpu_alloc(p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), del));
	gpu_ptr<int32_t> H(nullptr, del);
	CHECK_HIP(gpu_alloc(H, tlen_ * 16 * sizeof(int32_t), del));

	// off/off_end only needed when CIGAR is requested
	gpu_ptr<int> off_d(nullptr, del);
	gpu_ptr<int> off_r_d(nullptr, del);
	if (!(flag & KSW_EZ_SCORE_ONLY)) {
		CHECK_HIP(gpu_alloc(off_d, (qlen + tlen - 1) * sizeof(int), del));
		CHECK_HIP(gpu_alloc(off_r_d, (qlen + tlen - 1) * sizeof(int), del));
	}

	// Initialize device memory
	CHECK_HIP(hipMemsetAsync(ez_d.get(), 0, sizeof(ksw_extz_t), stream));
	CHECK_HIP(hipMemsetAsync(s.get(), 0, tlen_ * 16 * sizeof(int8_t), stream));
	CHECK_HIP(hipMemsetAsync(qseq_d.get(), 0, qlen_ * 16 * sizeof(uint8_t), stream));
	CHECK_HIP(hipMemsetAsync(tseq_d.get(), 0, tlen_ * 16 * sizeof(uint8_t), stream));

	// Copy data to device
	CHECK_HIP(hipMemcpyAsync(qseq_d.get(), rev_qseq.data(), qlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream));
	CHECK_HIP(hipMemcpyAsync(tseq_d.get(), target, tlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream));
	CHECK_HIP(hipMemcpyAsync(mat_d.get(), mat, 25 * sizeof(int8_t), hipMemcpyHostToDevice, stream));

	// Launch kernel
	ksw_extd2_gpu<<<1, 64, 0, stream>>>(u.get(), v.get(), x.get(), y.get(),
	    x2.get(), y2.get(), s.get(), p.get(), H.get(), off_d.get(), off_r_d.get(),
	    qlen, qseq_d.get(), tlen, tseq_d.get(), m, mat_d.get(),
	    gapo, gape, gapo2, gape2, w, zdrop, end_bonus, flag, ez_d.get());

	CHECK_HIP(hipGetLastError());
	CHECK_HIP(hipStreamSynchronize(stream));

	// Copy only GPU-computed fields (not cigar/m_cigar/n_cigar which are host memory management)
	{
		ksw_extz_t ez_tmp;
		CHECK_HIP(hipMemcpy(&ez_tmp, ez_d.get(), sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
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
		ez->n_cigar = 0; // Reset for new backtracking
	}

#ifdef KSW_GPU_DEBUG
	thread_local int extd2_call_count = 0;
	extd2_call_count++;
	KSW_GPU_TRACE("[GPU extd2 #%d] qlen=%d tlen=%d score=%d zdropped=%d reach_end=%d "
		      "mqe=%d mqe_t=%d max=%d max_t=%d max_q=%d end_bonus=%d flag=0x%x\n",
	    extd2_call_count, qlen, tlen, ez->score, ez->zdropped, ez->reach_end,
	    ez->mqe, ez->mqe_t, (int)ez->max, ez->max_t, ez->max_q, end_bonus, flag);
	if (flag & KSW_EZ_EXTZ_ONLY) {
		KSW_GPU_TRACE("[GPU] EXTZ_ONLY check: mqe(%d) + end_bonus(%d) = %d vs max(%d) => %s\n",
		    ez->mqe, end_bonus, ez->mqe + end_bonus, (int)ez->max,
		    (ez->mqe + end_bonus > (int)ez->max) ? "REACH_END" : "ZDROP");
	}
#endif

	// Backtracking if CIGAR is needed
	if (!(flag & KSW_EZ_SCORE_ONLY)) {
		int8_t* p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t));
		int* off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
		int* off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));

		CHECK_HIP(hipMemcpy(p_host, p.get(), (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));
		CHECK_HIP(hipMemcpy(off, off_d.get(), (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
		CHECK_HIP(hipMemcpy(off_end, off_r_d.get(), (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));

		int rev_cigar = !!(flag & KSW_EZ_REV_CIGAR);

		if (!ez->zdropped && !(flag & KSW_EZ_EXTZ_ONLY)) {
			KSW_GPU_TRACE("[GPU] Using tlen-1=%d, qlen-1=%d for backtrack\n", tlen - 1, qlen - 1);
			ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
			    tlen - 1, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
#ifdef KSW_GPU_DEBUG
			print_cigar_debug("extd2", extd2_call_count, qlen, tlen, ez->score, flag,
			    ez->n_cigar, ez->cigar);
#endif
		} else if (!ez->zdropped && (flag & KSW_EZ_EXTZ_ONLY) && ez->mqe + end_bonus > (int)ez->max) {
			ez->reach_end = 1;
			KSW_GPU_TRACE("[GPU EXTZ_ONLY reach_end] Using mqe_t=%d, qlen-1=%d for backtrack\n",
			    ez->mqe_t, qlen - 1);
			ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
			    ez->mqe_t, qlen - 1, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
#ifdef KSW_GPU_DEBUG
			print_cigar_debug("extd2 EXTZ_ONLY", extd2_call_count, qlen, tlen, ez->score, flag,
			    ez->n_cigar, ez->cigar);
#endif
		} else if (ez->max_t >= 0 && ez->max_q >= 0) {
			KSW_GPU_TRACE("[GPU zdrop] Using max_t=%d, max_q=%d for backtrack\n", ez->max_t, ez->max_q);
			ksw_backtrack_with_gpu(km, 1, rev_cigar, 0, (uint8_t*)p_host, off, off_end, n_col_ * 16,
			    ez->max_t, ez->max_q, &ez->m_cigar, &ez->n_cigar, &ez->cigar);
#ifdef KSW_GPU_DEBUG
			print_cigar_debug("extd2 zdrop", extd2_call_count, qlen, tlen, ez->score, flag,
			    ez->n_cigar, ez->cigar);
#endif
		}

		free(p_host);
		free(off);
		free(off_end);
	}
	// Device memory freed automatically by gpu_ptr destructors;
	// stream synced and destroyed by StreamGuard.
}

/**
 * GPU-accelerated single-affine gap alignment (wrapper for ksw_extz2_gpu kernel)
 */
void ksw_extz2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t q, int8_t e, int w, int zdrop,
    int end_bonus, int flag, ksw_extz_t* ez)
{
	if (m <= 1 || qlen <= 0 || tlen <= 0) return;

	// Initialize output structure
	ez->max_q = ez->max_t = ez->mqe_t = ez->mte_q = -1;
	ez->max = 0, ez->mqe = ez->mte = KSW_NEG_INF;
	ez->n_cigar = 0, ez->zdropped = 0, ez->reach_end = 0;
	ez->score = KSW_NEG_INF;

	// Create reversed query sequence (GPU kernel expects reversed query)
	std::vector<uint8_t> rev_qseq(qlen);
	for (int i = 0; i < qlen; i++)
		rev_qseq[i] = query[qlen - 1 - i];

	// Calculate memory sizes
	if (w < 0) w = (tlen > qlen) ? tlen : qlen;
	int tlen_ = (tlen + 15) / 16;
	int n_col_ = (qlen < tlen) ? qlen : tlen;
	n_col_ = ((n_col_ < w + 1 ? n_col_ : w + 1) + 15) / 16 + 1;
	int qlen_ = (qlen + 15) / 16;

	// Create stream + RAII guard (declared first so it is destroyed last)
	hipStream_t stream = nullptr;
	CHECK_HIP(hipStreamCreate(&stream));
	StreamGuard stream_guard{stream};
	HipAsyncDeleter del{stream};

	// Allocate device memory — each pointer wrapped in gpu_ptr for automatic cleanup
	gpu_ptr<uint8_t> qseq_d(nullptr, del);
	CHECK_HIP(gpu_alloc(qseq_d, qlen_ * 16 * sizeof(uint8_t), del));
	gpu_ptr<uint8_t> tseq_d(nullptr, del);
	CHECK_HIP(gpu_alloc(tseq_d, tlen_ * 16 * sizeof(uint8_t), del));
	gpu_ptr<int8_t> mat_d(nullptr, del);
	CHECK_HIP(gpu_alloc(mat_d, 25 * sizeof(int8_t), del));
	gpu_ptr<ksw_extz_t> ez_d(nullptr, del);
	CHECK_HIP(gpu_alloc(ez_d, sizeof(ksw_extz_t), del));
	gpu_ptr<int8_t> u(nullptr, del);
	CHECK_HIP(gpu_alloc(u, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> v(nullptr, del);
	CHECK_HIP(gpu_alloc(v, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> x(nullptr, del);
	CHECK_HIP(gpu_alloc(x, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> y(nullptr, del);
	CHECK_HIP(gpu_alloc(y, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> s(nullptr, del);
	CHECK_HIP(gpu_alloc(s, tlen_ * 16 * sizeof(int8_t), del));
	gpu_ptr<int8_t> p(nullptr, del);
	CHECK_HIP(gpu_alloc(p, (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), del));
	gpu_ptr<int32_t> H(nullptr, del);
	CHECK_HIP(gpu_alloc(H, tlen_ * 16 * sizeof(int32_t), del));

	// off/off_end only needed when CIGAR is requested
	gpu_ptr<int> off_d(nullptr, del);
	gpu_ptr<int> off_r_d(nullptr, del);
	if (!(flag & KSW_EZ_SCORE_ONLY)) {
		CHECK_HIP(gpu_alloc(off_d, (qlen + tlen - 1) * sizeof(int), del));
		CHECK_HIP(gpu_alloc(off_r_d, (qlen + tlen - 1) * sizeof(int), del));
	}

	// Initialize device memory
	CHECK_HIP(hipMemsetAsync(ez_d.get(), 0, sizeof(ksw_extz_t), stream));
	CHECK_HIP(hipMemsetAsync(s.get(), 0, tlen_ * 16 * sizeof(int8_t), stream));
	CHECK_HIP(hipMemsetAsync(qseq_d.get(), 0, qlen_ * 16 * sizeof(uint8_t), stream));
	CHECK_HIP(hipMemsetAsync(tseq_d.get(), 0, tlen_ * 16 * sizeof(uint8_t), stream));

	// Copy data to device
	CHECK_HIP(hipMemcpyAsync(qseq_d.get(), rev_qseq.data(), qlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream));
	CHECK_HIP(hipMemcpyAsync(tseq_d.get(), target, tlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream));
	CHECK_HIP(hipMemcpyAsync(mat_d.get(), mat, 25 * sizeof(int8_t), hipMemcpyHostToDevice, stream));

	// Launch kernel
	ksw_extz2_gpu<<<1, 64, 0, stream>>>(u.get(), v.get(), x.get(), y.get(),
	    s.get(), p.get(), H.get(), off_d.get(), off_r_d.get(),
	    qlen, qseq_d.get(), tlen, tseq_d.get(), m, mat_d.get(),
	    q, e, w, zdrop, end_bonus, flag, ez_d.get());

	CHECK_HIP(hipGetLastError());
	CHECK_HIP(hipStreamSynchronize(stream));

	// Copy only GPU-computed fields (not cigar/m_cigar/n_cigar which are host memory management)
	{
		ksw_extz_t ez_tmp;
		CHECK_HIP(hipMemcpy(&ez_tmp, ez_d.get(), sizeof(ksw_extz_t), hipMemcpyDeviceToHost));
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
		ez->n_cigar = 0; // Reset for new backtracking
	}

	// Handle backtracking if CIGAR is needed
	if (!(flag & KSW_EZ_SCORE_ONLY)) {
		int8_t* p_host = (int8_t*)malloc((((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t));
		int* off = (int*)malloc((qlen + tlen - 1) * sizeof(int));
		int* off_end = (int*)malloc((qlen + tlen - 1) * sizeof(int));

		CHECK_HIP(hipMemcpy(p_host, p.get(), (((size_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(int8_t), hipMemcpyDeviceToHost));
		CHECK_HIP(hipMemcpy(off, off_d.get(), (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));
		CHECK_HIP(hipMemcpy(off_end, off_r_d.get(), (qlen + tlen - 1) * sizeof(int), hipMemcpyDeviceToHost));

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
	// Device memory freed automatically by gpu_ptr destructors;
	// stream synced and destroyed by StreamGuard.
}

} // extern "C"
