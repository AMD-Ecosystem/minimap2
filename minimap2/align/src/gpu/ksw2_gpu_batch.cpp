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
 * @file ksw2_gpu_batch.cpp
 * @brief Implementation of GPU batch alignment interface
 */

#include <hip/hip_runtime.h>
#include <vector>
#include <algorithm>
#include <numeric>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <memory>

#include "gpu/ksw2_gpu_batch.h"
#include "gpu/hip_raii.h"
#include "mm_log.h"
#include "ksw2.h"

extern "C" void ksw_gen_simple_mat(int m, int8_t* mat, int8_t a, int8_t b, int8_t sc_ambi);

/* External kernel declaration (defined in ksw2_extd2_gpu_multialign.cpp) */
__global__ void ksw_extd2_gpu_multialign(
    int8_t* u, int8_t* v, int8_t* x, int8_t* y, int8_t* x2, int8_t* y2,
    uint8_t* p, int32_t* H, int* off, int* off_end,
    const int* qlen, const uint8_t* qseq, const int* tlen, const uint8_t* tseq,
    const int8_t* mat,
    int8_t q, int8_t e, int8_t q2, int8_t e2,
    const int* w, int zdrop, int end_bonus, int flag,
    ksw_extz_t* ez,
    const uint32_t* tlen_ps, const uint32_t* qlen_ps, const uint32_t* p_ps, const uint32_t* off_ps,
    int8_t min_sc);

/* External backtracking kernel declaration */
__global__ void ksw_backtrack_batch_kernel(
    const uint8_t* p,
    const int* off,
    const int* off_end,
    const uint32_t* p_ps,
    const uint32_t* off_ps,
    const ksw_extz_t* ez,
    const int* qlen,
    const int* tlen,
    const int* w,
    int flag,
    int end_bonus,
    uint32_t* cigar_buf,
    const uint32_t* cigar_off,
    int* n_cigar_out,
    int* reach_end_out,
    int num_align);

#define CHECK_HIP(x) \
	do { \
		hipError_t err_ = (x); \
		if (err_ != hipSuccess) { \
			mm_log_error("[GPU Batch] HIP error {} at {}:{}: {}", \
			    (int)err_, __FILE__, __LINE__, hipGetErrorString(err_)); \
			return -1; \
		} \
	} while (0)

#define CHECK_HIP_VOID(x) \
	do { \
		hipError_t err_ = (x); \
		if (err_ != hipSuccess) { \
			mm_log_error("[GPU Batch] HIP error {} at {}:{}: {}", \
			    (int)err_, __FILE__, __LINE__, hipGetErrorString(err_)); \
			return; \
		} \
	} while (0)

/**
 * Per-alignment task stored in the batch
 */
struct batch_task_t {
	std::vector<uint8_t> qseq;
	std::vector<uint8_t> tseq;
	int qlen;
	int tlen;
	int w;
	int end_bonus;
	int zdrop;
	int flag;
	ksw_extz_t* ez;
};

/**
 * Internal batch state structure (opaque from C side)
 */
struct gpu_batch_s {
	int8_t q, e, q2, e2;
	int w, zdrop;
	int8_t mat[25];

	hip_stream stream;
	hipMemPool_t mem_pool = nullptr;

	hip_device_buf<int8_t> mat_d;
	hip_device_buf<ksw_extz_t> ez_d;
	hip_device_buf<int> qlen_d;
	hip_device_buf<int> tlen_d;
	hip_device_buf<int> w_d;
	hip_device_buf<uint32_t> qlen_ps_d;
	hip_device_buf<uint32_t> tlen_ps_d;
	hip_device_buf<uint32_t> p_ps_d;
	hip_device_buf<uint8_t> qseq_d;
	hip_device_buf<uint8_t> tseq_d;
	hip_device_buf<uint8_t> p_d;
	hip_device_buf<int32_t> H_d;
	hip_device_buf<int> off_d;
	hip_device_buf<int8_t> u_d, v_d, x_d, y_d, x2_d, y2_d;
	hip_device_buf<int> off_r_d;
	hip_device_buf<uint32_t> off_ps_d;

	hip_pinned_buf<int> h_qlen, h_tlen, h_w;
	hip_pinned_buf<uint32_t> h_qlen_ps, h_tlen_ps;
	hip_pinned_buf<uint32_t> h_p_ps, h_off_ps;
	hip_pinned_buf<ksw_extz_t> h_ez;
	hip_pinned_buf<uint8_t> h_qseq, h_tseq;
	hip_pinned_buf<uint8_t> h_p;
	hip_pinned_buf<int> h_off, h_off_r;

	/* Pre-allocated per-flush vectors (reused across flushes) */
	std::vector<uint32_t> qlen_rounded_v;
	std::vector<uint32_t> tlen_rounded_v;
	std::vector<uint32_t> p_rounded;
	std::vector<uint32_t> off_v;
	std::vector<uint32_t> cigar_max;
	std::vector<uint32_t> cigar_offsets;
	std::vector<int> n_cigar_host;
	std::vector<int> reach_end_host;
	hip_pinned_buf<uint32_t> cigar_host;

	size_t avail_mem = 0;
	size_t current_mem = 0;
	int max_alignments = 0;

	std::vector<batch_task_t> tasks;

	void bind_all()
	{
		hipStream_t s = stream.get();
		hipMemPool_t p = mem_pool;
		mat_d.bind(s, p);
		ez_d.bind(s, p);
		qlen_d.bind(s, p);
		tlen_d.bind(s, p);
		w_d.bind(s, p);
		qlen_ps_d.bind(s, p);
		tlen_ps_d.bind(s, p);
		p_ps_d.bind(s, p);
		qseq_d.bind(s, p);
		tseq_d.bind(s, p);
		p_d.bind(s, p);
		H_d.bind(s, p);
		off_d.bind(s, p);
		u_d.bind(s, p);
		v_d.bind(s, p);
		x_d.bind(s, p);
		y_d.bind(s, p);
		x2_d.bind(s, p);
		y2_d.bind(s, p);
		off_r_d.bind(s, p);
		off_ps_d.bind(s, p);
	}
};

/**
 * Calculate GPU memory needed for one alignment
 */
static size_t estimate_alignment_memory(int qlen, int tlen, int w, int flag)
{
	int w_tmp = w;
	if (w < 0) w_tmp = (tlen > qlen) ? tlen : qlen;

	int tlen_ = (tlen + 15) / 16 + 1;
	int qlen_ = (qlen + 15) / 16 + 1;
	int n_col_ = (qlen < tlen) ? qlen : tlen;
	n_col_ = ((n_col_ < w_tmp + 1 ? n_col_ : w_tmp + 1) + 15) / 16 + 1;

	size_t mem = 0;
	mem += (tlen_ * 16) * sizeof(int32_t); // H
	mem += (qlen_ * 16) * sizeof(uint8_t); // qseq
	mem += (tlen_ * 16) * sizeof(uint8_t); // tseq
	mem += (tlen_ * 16) * 7 * sizeof(uint8_t); // u, v, x, y, x2, y2, s
	mem += (((uint64_t)(qlen + tlen - 1)) * n_col_ + 1) * 16 * sizeof(uint8_t); // p
	mem += 4 * sizeof(uint64_t); // prefix sums
	if (!(flag & KSW_EZ_SCORE_ONLY)) {
		mem += (qlen + tlen - 1) * 2 * sizeof(int); // off, off_end
	}

	return mem;
}

extern "C" {

gpu_batch_t* ksw_extd2_gpu_batch_init(size_t avail_mem, int max_alignments,
    int8_t q, int8_t e, int8_t q2, int8_t e2,
    int w, int zdrop, int8_t a, int8_t b, int8_t sc_ambi,
    void* stream, void* mem_pool)
{
	auto batch = std::make_unique<gpu_batch_t>();

	batch->q = q;
	batch->e = e;
	batch->q2 = q2;
	batch->e2 = e2;
	batch->w = w;
	batch->zdrop = zdrop;
	batch->mem_pool = (hipMemPool_t)mem_pool;
	batch->max_alignments = max_alignments;

	ksw_gen_simple_mat(5, batch->mat, a, b, sc_ambi);

	int ma = batch->max_alignments;
	batch->avail_mem = avail_mem;
	batch->current_mem = 25 * sizeof(int8_t) + ma * sizeof(ksw_extz_t);

	if (stream) {
		batch->stream.adopt((hipStream_t)stream);
	} else {
		if (batch->stream.create() != hipSuccess)
			return NULL;
	}

	if (!batch->mem_pool)
		hipDeviceGetDefaultMemPool(&batch->mem_pool, 0);

	batch->bind_all();
	batch->tasks.reserve(1024);

	/* Pre-allocate flush vectors */
	batch->qlen_rounded_v.reserve(ma);
	batch->tlen_rounded_v.reserve(ma);
	batch->p_rounded.reserve(ma);
	batch->off_v.reserve(ma);
	batch->cigar_max.reserve(ma);
	batch->cigar_offsets.reserve(ma + 1);
	batch->n_cigar_host.reserve(ma);
	batch->reach_end_host.reserve(ma);

	if (batch->mat_d.grow(25) != hipSuccess ||
	    batch->ez_d.grow(ma) != hipSuccess ||
	    batch->qlen_d.grow(ma) != hipSuccess ||
	    batch->tlen_d.grow(ma) != hipSuccess ||
	    batch->w_d.grow(ma) != hipSuccess ||
	    batch->qlen_ps_d.grow(ma) != hipSuccess ||
	    batch->tlen_ps_d.grow(ma) != hipSuccess ||
	    batch->p_ps_d.grow(ma) != hipSuccess)
		return NULL;

	if (hipMemcpyAsync(batch->mat_d.get(), batch->mat, 25 * sizeof(int8_t),
		hipMemcpyHostToDevice, batch->stream) != hipSuccess)
		return NULL;

	if (batch->h_qlen.alloc(ma) != hipSuccess ||
	    batch->h_tlen.alloc(ma) != hipSuccess ||
	    batch->h_w.alloc(ma) != hipSuccess ||
	    batch->h_qlen_ps.alloc(ma) != hipSuccess ||
	    batch->h_tlen_ps.alloc(ma) != hipSuccess ||
	    batch->h_p_ps.alloc(ma) != hipSuccess ||
	    batch->h_off_ps.alloc(ma) != hipSuccess ||
	    batch->h_ez.alloc(ma) != hipSuccess)
		return NULL;

	if (hipStreamSynchronize(batch->stream) != hipSuccess)
		return NULL;

	return batch.release();
}

int ksw_extd2_gpu_batch_add(gpu_batch_t* batch,
    int qlen, const uint8_t* qseq,
    int tlen, const uint8_t* tseq,
    int w, int end_bonus, int zdrop, int flag,
    ksw_extz_t* ez)
{
	if (!batch || !qseq || !tseq || !ez || qlen <= 0 || tlen <= 0) {
		return -1;
	}

	size_t task_mem = estimate_alignment_memory(qlen, tlen, w, flag);

	int flushed = 0;

	if (!batch->tasks.empty()) {
		const batch_task_t& first = batch->tasks.front();
		if (first.flag != flag || first.end_bonus != end_bonus || first.zdrop != zdrop) {
			int ret = ksw_extd2_gpu_batch_flush(batch);
			if (ret < 0) return -1;
			flushed = 1;
		}
	}

	if ((batch->current_mem + task_mem > batch->avail_mem ||
		(int)batch->tasks.size() >= batch->max_alignments) &&
	    !batch->tasks.empty()) {
		int ret = ksw_extd2_gpu_batch_flush(batch);
		if (ret < 0) return -1;
		flushed = 1;
	}

	batch_task_t task;
	task.qlen = qlen;
	task.tlen = tlen;
	task.w = w;
	task.end_bonus = end_bonus;
	task.zdrop = zdrop;
	task.flag = flag;
	task.ez = ez;
	task.qseq.assign(qseq, qseq + qlen);
	task.tseq.assign(tseq, tseq + tlen);

	batch->tasks.push_back(std::move(task));
	batch->current_mem += task_mem;

	return flushed ? 1 : 0;
}

int ksw_extd2_gpu_batch_flush(gpu_batch_t* batch)
{
	if (!batch || batch->tasks.empty()) {
		return 0;
	}

	uint32_t num_align = batch->tasks.size();
	int unified_flag = batch->tasks[0].flag;
	int unified_end_bonus = batch->tasks[0].end_bonus;
	int unified_zdrop = batch->tasks[0].zdrop;

	int* qlen_v = batch->h_qlen.get();
	int* tlen_v = batch->h_tlen.get();
	int* w_v = batch->h_w.get();

	batch->qlen_rounded_v.resize(num_align);
	batch->tlen_rounded_v.resize(num_align);

	uint32_t* qlen_rounded_ps = batch->h_qlen_ps.get();
	memset(qlen_rounded_ps, 0, num_align * sizeof(uint32_t));
	uint32_t* tlen_rounded_ps = batch->h_tlen_ps.get();
	memset(tlen_rounded_ps, 0, num_align * sizeof(uint32_t));

	batch->p_rounded.resize(num_align);
	uint32_t* p_rounded_ps = batch->h_p_ps.get();
	memset(p_rounded_ps, 0, num_align * sizeof(uint32_t));

	batch->off_v.resize(num_align);
	uint32_t* off_ps = batch->h_off_ps.get();
	memset(off_ps, 0, num_align * sizeof(uint32_t));

	ksw_extz_t* ez_v = batch->h_ez.get();
	memset(ez_v, 0, num_align * sizeof(ksw_extz_t));

	for (uint32_t i = 0; i < num_align; i++) {
		qlen_v[i] = batch->tasks[i].qlen;
		tlen_v[i] = batch->tasks[i].tlen;
		w_v[i] = batch->tasks[i].w;
		batch->qlen_rounded_v[i] = (uint32_t)std::floor((qlen_v[i] + 15) / 16 + 1) * 16;
		batch->tlen_rounded_v[i] = (uint32_t)std::floor((tlen_v[i] + 15) / 16 + 1) * 16;
	}

	uint64_t cumulative_qlen = std::accumulate(batch->qlen_rounded_v.begin(), batch->qlen_rounded_v.end(), (uint64_t)0);
	uint64_t cumulative_tlen = std::accumulate(batch->tlen_rounded_v.begin(), batch->tlen_rounded_v.end(), (uint64_t)0);

	const uint64_t KERNEL_PAD = 1024;
	uint64_t cumulative_qlen_padded = cumulative_qlen + KERNEL_PAD;
	uint64_t cumulative_tlen_padded = cumulative_tlen + KERNEL_PAD;

	if (batch->h_qseq.grow(cumulative_qlen) != hipSuccess)
		return -1;
	if (batch->h_tseq.grow(cumulative_tlen) != hipSuccess)
		return -1;
	uint8_t* contiguous_qseq = batch->h_qseq.get();
	uint8_t* contiguous_tseq = batch->h_tseq.get();
	memset(contiguous_qseq, 0, cumulative_qlen);
	memset(contiguous_tseq, 0, cumulative_tlen);

	uint64_t k = 0;
	for (uint32_t i = 0; i < num_align; i++) {
		memcpy(&contiguous_qseq[k], batch->tasks[i].qseq.data(), qlen_v[i]);
		k += batch->qlen_rounded_v[i];
	}

	k = 0;
	for (uint32_t i = 0; i < num_align; i++) {
		memcpy(&contiguous_tseq[k], batch->tasks[i].tseq.data(), tlen_v[i]);
		k += batch->tlen_rounded_v[i];
	}

	std::partial_sum(batch->tlen_rounded_v.begin(), batch->tlen_rounded_v.end() - 1, tlen_rounded_ps + 1);
	std::partial_sum(batch->qlen_rounded_v.begin(), batch->qlen_rounded_v.end() - 1, qlen_rounded_ps + 1);

	for (uint32_t i = 0; i < num_align; i++) {
		int wi = w_v[i];
		if (wi < 0) wi = (tlen_v[i] > qlen_v[i]) ? tlen_v[i] : qlen_v[i];
		int n_col_ = (qlen_v[i] < tlen_v[i]) ? qlen_v[i] : tlen_v[i];
		n_col_ = ((n_col_ < wi + 1 ? n_col_ : wi + 1) + 15) / 16 + 1;
		batch->p_rounded[i] = (uint32_t)(((uint64_t)(qlen_v[i] + tlen_v[i] - 1) * n_col_ + 1) * 16);
		batch->off_v[i] = qlen_v[i] + tlen_v[i] - 1;
	}

	uint64_t cumulative_p = std::accumulate(batch->p_rounded.begin(), batch->p_rounded.end(), (uint64_t)0) + KERNEL_PAD;
	uint64_t cumulative_off = std::accumulate(batch->off_v.begin(), batch->off_v.end(), (uint64_t)0);

	std::partial_sum(batch->p_rounded.begin(), batch->p_rounded.end() - 1, p_rounded_ps + 1);
	std::partial_sum(batch->off_v.begin(), batch->off_v.end() - 1, off_ps + 1);

	bool need_cigar = false;
	for (uint32_t i = 0; i < num_align && !need_cigar; i++) {
		if (!(batch->tasks[i].flag & KSW_EZ_SCORE_ONLY))
			need_cigar = true;
	}

	hipStream_t stream = batch->stream.get();
	hipError_t err;

#define FAIL_FLUSH() \
	do { \
		batch->tasks.clear(); \
		batch->current_mem = 25 * sizeof(int8_t) + batch->max_alignments * sizeof(ksw_extz_t); \
		return -1; \
	} while (0)

	if (batch->w_d.grow(num_align) != hipSuccess)
		FAIL_FLUSH();

	if (batch->qseq_d.grow(cumulative_qlen_padded) != hipSuccess ||
	    batch->tseq_d.grow(cumulative_tlen_padded) != hipSuccess)
		FAIL_FLUSH();

	if (batch->u_d.grow(cumulative_tlen_padded) != hipSuccess ||
	    batch->v_d.grow(cumulative_tlen_padded) != hipSuccess ||
	    batch->x_d.grow(cumulative_tlen_padded) != hipSuccess ||
	    batch->y_d.grow(cumulative_tlen_padded) != hipSuccess ||
	    batch->x2_d.grow(cumulative_tlen_padded) != hipSuccess ||
	    batch->y2_d.grow(cumulative_tlen_padded) != hipSuccess)
		FAIL_FLUSH();

	if (batch->p_d.grow(cumulative_p) != hipSuccess ||
	    batch->H_d.grow(cumulative_tlen_padded) != hipSuccess)
		FAIL_FLUSH();

	if (need_cigar) {
		if (batch->off_ps_d.grow(num_align) != hipSuccess ||
		    batch->off_d.grow(cumulative_off) != hipSuccess ||
		    batch->off_r_d.grow(cumulative_off) != hipSuccess)
			FAIL_FLUSH();
	}

	/* Zero ez_d and sequence buffers (data region + padding) */
	err = hipMemsetAsync(batch->ez_d.get(), 0, num_align * sizeof(ksw_extz_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->qseq_d.get(), 0, cumulative_qlen_padded * sizeof(uint8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->tseq_d.get(), 0, cumulative_tlen_padded * sizeof(uint8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();

	/* Only zero the KERNEL_PAD tail for scratch buffers — kernel overwrites the data region */
	err = hipMemsetAsync(batch->u_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->v_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->x_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->y_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->x2_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->y2_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->H_d.get() + cumulative_tlen, 0, KERNEL_PAD * sizeof(int32_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemsetAsync(batch->p_d.get() + (cumulative_p - KERNEL_PAD), 0, KERNEL_PAD * sizeof(uint8_t), stream);
	if (err != hipSuccess) FAIL_FLUSH();

	if (need_cigar) {
		err = hipMemsetAsync(batch->off_d.get(), 0, cumulative_off * sizeof(int), stream);
		if (err != hipSuccess) FAIL_FLUSH();
		err = hipMemsetAsync(batch->off_r_d.get(), 0, cumulative_off * sizeof(int), stream);
		if (err != hipSuccess) FAIL_FLUSH();
	}

	err = hipMemcpyAsync(batch->qseq_d.get(), contiguous_qseq, cumulative_qlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->tseq_d.get(), contiguous_tseq, cumulative_tlen * sizeof(uint8_t), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->qlen_d.get(), qlen_v, num_align * sizeof(int), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->tlen_d.get(), tlen_v, num_align * sizeof(int), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->w_d.get(), w_v, num_align * sizeof(int), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->qlen_ps_d.get(), qlen_rounded_ps, num_align * sizeof(uint32_t), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->tlen_ps_d.get(), tlen_rounded_ps, num_align * sizeof(uint32_t), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();
	err = hipMemcpyAsync(batch->p_ps_d.get(), p_rounded_ps, num_align * sizeof(uint32_t), hipMemcpyHostToDevice, stream);
	if (err != hipSuccess) FAIL_FLUSH();

	if (need_cigar) {
		err = hipMemcpyAsync(batch->off_ps_d.get(), off_ps, num_align * sizeof(uint32_t), hipMemcpyHostToDevice, stream);
		if (err != hipSuccess) FAIL_FLUSH();
	}

	/* Launch batched kernel */
	{
		int8_t min_sc = batch->mat[0];
		for (int mk = 0; mk < 25; mk++) {
			if (batch->mat[mk] < min_sc) min_sc = batch->mat[mk];
		}
		ksw_extd2_gpu_multialign<<<num_align, 512, 0, stream>>>(
		    batch->u_d.get(), batch->v_d.get(), batch->x_d.get(),
		    batch->y_d.get(), batch->x2_d.get(), batch->y2_d.get(),
		    batch->p_d.get(), batch->H_d.get(),
		    batch->off_d.get(), batch->off_r_d.get(),
		    batch->qlen_d.get(), batch->qseq_d.get(),
		    batch->tlen_d.get(), batch->tseq_d.get(),
		    batch->mat_d.get(),
		    batch->q, batch->e, batch->q2, batch->e2,
		    batch->w_d.get(), unified_zdrop, unified_end_bonus, unified_flag,
		    batch->ez_d.get(),
		    batch->tlen_ps_d.get(), batch->qlen_ps_d.get(),
		    batch->p_ps_d.get(), batch->off_ps_d.get(),
		    min_sc);

		err = hipGetLastError();
		if (err != hipSuccess) {
			mm_log_error("[GPU Batch] kernel launch failed: {}", hipGetErrorString(err));
			FAIL_FLUSH();
		}
	}

	/* Copy results back */
	if (need_cigar) {
		batch->cigar_max.resize(num_align);
		batch->cigar_offsets.resize(num_align + 1);
		batch->cigar_offsets[0] = 0;
		for (uint32_t i = 0; i < num_align; i++) {
			batch->cigar_max[i] = qlen_v[i] + tlen_v[i];
		}
		std::partial_sum(batch->cigar_max.begin(), batch->cigar_max.end(), batch->cigar_offsets.begin() + 1);
		uint64_t total_cigar_buf = batch->cigar_offsets[num_align];

		hip_device_buf<uint32_t> cigar_buf_d, cigar_off_d;
		hip_device_buf<int> n_cigar_d, reach_end_d;
		cigar_buf_d.bind(stream, batch->mem_pool);
		cigar_off_d.bind(stream, batch->mem_pool);
		n_cigar_d.bind(stream, batch->mem_pool);
		reach_end_d.bind(stream, batch->mem_pool);

		if (cigar_buf_d.grow(total_cigar_buf) != hipSuccess ||
		    cigar_off_d.grow(num_align + 1) != hipSuccess ||
		    n_cigar_d.grow(num_align) != hipSuccess ||
		    reach_end_d.grow(num_align) != hipSuccess)
			FAIL_FLUSH();

		hipMemcpyAsync(cigar_off_d.get(), batch->cigar_offsets.data(), (num_align + 1) * sizeof(uint32_t), hipMemcpyHostToDevice, stream);

		{
			int bt_threads = 256;
			int bt_blocks = (num_align + bt_threads - 1) / bt_threads;
			ksw_backtrack_batch_kernel<<<bt_blocks, bt_threads, 0, stream>>>(
			    batch->p_d.get(), batch->off_d.get(), batch->off_r_d.get(),
			    batch->p_ps_d.get(), batch->off_ps_d.get(),
			    batch->ez_d.get(),
			    batch->qlen_d.get(), batch->tlen_d.get(),
			    batch->w_d.get(),
			    unified_flag, unified_end_bonus,
			    cigar_buf_d.get(), cigar_off_d.get(),
			    n_cigar_d.get(), reach_end_d.get(),
			    num_align);

			err = hipGetLastError();
			if (err != hipSuccess) {
				mm_log_error("[GPU Batch] backtrack kernel launch failed: {}", hipGetErrorString(err));
				FAIL_FLUSH();
			}
		}

		hipMemcpyAsync(ez_v, batch->ez_d.get(), num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost, stream);

		batch->n_cigar_host.resize(num_align);
		batch->reach_end_host.resize(num_align);

		hipMemcpyAsync(batch->n_cigar_host.data(), n_cigar_d.get(), num_align * sizeof(int), hipMemcpyDeviceToHost, stream);
		hipMemcpyAsync(batch->reach_end_host.data(), reach_end_d.get(), num_align * sizeof(int), hipMemcpyDeviceToHost, stream);

		batch->cigar_host.grow(total_cigar_buf);
		hipMemcpyAsync(batch->cigar_host.get(), cigar_buf_d.get(), total_cigar_buf * sizeof(uint32_t), hipMemcpyDeviceToHost, stream);

		hipStreamSynchronize(stream);

		for (uint32_t i = 0; i < num_align; i++) {
			ksw_extz_t* ez = batch->tasks[i].ez;
			if (!ez) continue;
			ksw_extz_t* ez_gpu = &ez_v[i];

			ez->max = ez_gpu->max;
			ez->max_q = ez_gpu->max_q;
			ez->max_t = ez_gpu->max_t;
			ez->mqe = ez_gpu->mqe;
			ez->mqe_t = ez_gpu->mqe_t;
			ez->mte = ez_gpu->mte;
			ez->mte_q = ez_gpu->mte_q;
			ez->score = ez_gpu->score;
			ez->zdropped = ez_gpu->zdropped;
			ez->reach_end = batch->reach_end_host[i];

			int nc = batch->n_cigar_host[i];
			if (nc > 0) {
				ez->n_cigar = nc;
				ez->m_cigar = nc;
				ez->cigar = (uint32_t*)malloc(nc * sizeof(uint32_t));
				memcpy(ez->cigar, &batch->cigar_host.get()[batch->cigar_offsets[i]], nc * sizeof(uint32_t));
			} else {
				ez->n_cigar = 0;
				ez->m_cigar = 0;
				ez->cigar = NULL;
			}
		}

	} else {
		hipMemcpyAsync(ez_v, batch->ez_d.get(), num_align * sizeof(ksw_extz_t), hipMemcpyDeviceToHost, stream);
		hipStreamSynchronize(stream);
		for (uint32_t i = 0; i < num_align; i++) {
			ksw_extz_t* ez = batch->tasks[i].ez;
			ksw_extz_t* ez_gpu = &ez_v[i];

			ez->max = ez_gpu->max;
			ez->max_q = ez_gpu->max_q;
			ez->max_t = ez_gpu->max_t;
			ez->mqe = ez_gpu->mqe;
			ez->mqe_t = ez_gpu->mqe_t;
			ez->mte = ez_gpu->mte;
			ez->mte_q = ez_gpu->mte_q;
			ez->score = ez_gpu->score;
			ez->zdropped = ez_gpu->zdropped;
			ez->reach_end = ez_gpu->reach_end;
			ez->n_cigar = 0;
			ez->m_cigar = 0;
			ez->cigar = NULL;
		}
	}

	int result = (int)num_align;
	batch->tasks.clear();
	batch->current_mem = 25 * sizeof(int8_t) + batch->max_alignments * sizeof(ksw_extz_t);

#undef FAIL_FLUSH

	return result;
}

int ksw_extd2_gpu_batch_pending(gpu_batch_t* batch)
{
	if (!batch) return 0;
	return (int)batch->tasks.size();
}

void ksw_extd2_gpu_batch_destroy(gpu_batch_t* batch)
{
	delete batch;
}

} /* extern "C" */

extern "C" void ksw_gpu_warmup(void)
{
	void* dummy = NULL;
	if (hipMalloc(&dummy, 1) == hipSuccess)
		hipFree(dummy);
}
