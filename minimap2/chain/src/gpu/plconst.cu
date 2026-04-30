// MIT License
//
// Copyright (c) 2023-2026 Advanced Micro Devices, Inc. All rights reserved.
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
 * @file plconst.cu
 * @brief Per-device __constant__ memory upload cache + serialization.
 *
 * Background. The GPU chaining pipeline pushes a small set of parameters
 * into device __constant__ memory before each batch:
 *   - misc (Misc struct: max_dist_x, max_iter, max_skip, bw, ...) [plscore]
 *   - long_seg_cutoff, mid_seg_cutoff                              [plscore]
 *   - d_max_dist_x, d_max_iter, d_cut_check_anchors                [plrange]
 *
 * __constant__ memory is one physical copy per CUDA/HIP device; if two
 * concurrent gpu_chain_ctx_t's on the same device upload different values
 * back-to-back, the kernel they each launch could observe the OTHER ctx's
 * constants. We need to:
 *
 *   1. Serialize cudaMemcpyToSymbol for any given device when the values
 *      actually change.
 *   2. Skip the upload entirely (and not contend) when the values already
 *      match what's resident on the device.
 *
 * Strategy: a per-device mutex + per-device "last known good" cache keyed
 * by the six fields above. On cache hit, drop the lock immediately. On
 * cache miss, upload and leave the lock held; the caller releases it after
 * all kernel launches in this submit have been queued (through the final
 * cudaEventRecord on the worker's stop event). That keeps the lock window
 * tiny on the fast path while still ensuring correctness on the slow path,
 * because GPU kernel launches are queued asynchronously -- a second
 * mismatched submitter can race in and overwrite __constant__ memory before
 * the first submit's kernels actually execute.
 *
 * The cache is a process-wide singleton (keyed by device id), NOT a member
 * of gpu_chain_ctx_t, because the device-side __constant__ memory itself is
 * a process/device singleton; multiple ctxs on the same device must
 * coordinate on that single physical copy.
 *
 * Disable via -DMM_GPU_CHAIN_CONST_CACHE=0 (every submit uploads under the
 * lock). Tests inspect mm_gpu_chain_const_upload_count() to assert
 * cache-hit behaviour.
 */

#include "plchain.h"
#include "plutils.h"
#include "plmem.cuh"
#include "plscore.cuh"
#include "plrange.cuh"
#include "mm_log.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace {

struct gpu_const_cache_t {
    bool valid = false;
    Misc misc;
    int  long_seg_cutoff   = 0;
    int  mid_seg_cutoff    = 0;
    int  max_dist_x        = 0;
    int  max_iter          = 0;
    int  cut_check_anchors = 0;
};

// Per-device mutex + cache. MM_MAX_DEVICES (16 by default) is enough for any
// single-node setup; gpu_chain_init asserts ctx->device_id is in range.
std::mutex          g_const_mu[MM_MAX_DEVICES];
gpu_const_cache_t   g_const_cache[MM_MAX_DEVICES];

// Process-wide atomic counter of miss-path uploads. Exposed via
// mm_gpu_chain_const_upload_count() for tests; cheap on the fast path because
// it is only incremented on the upload branch.
std::atomic<uint64_t> g_const_upload_count{0};

inline bool cache_matches(const gpu_const_cache_t &c,
                          const Misc &misc,
                          int long_seg_cutoff,
                          int mid_seg_cutoff,
                          int cut_check_anchors) {
    if (!c.valid) return false;
    if (c.long_seg_cutoff   != long_seg_cutoff)   return false;
    if (c.mid_seg_cutoff    != mid_seg_cutoff)    return false;
    if (c.cut_check_anchors != cut_check_anchors) return false;
    if (c.max_dist_x        != misc.max_dist_x)   return false;
    if (c.max_iter          != misc.max_iter)     return false;
    // Misc has additional fields (bw, min_cnt, min_score, chn_pen_*, etc.) that
    // are also pushed via the misc symbol; compare by value to catch them all.
    if (std::memcmp(&c.misc, &misc, sizeof(Misc)) != 0) return false;
    return true;
}

inline void cache_store(gpu_const_cache_t &c,
                        const Misc &misc,
                        int long_seg_cutoff,
                        int mid_seg_cutoff,
                        int cut_check_anchors) {
    c.valid = true;
    c.misc  = misc;
    c.long_seg_cutoff   = long_seg_cutoff;
    c.mid_seg_cutoff    = mid_seg_cutoff;
    c.cut_check_anchors = cut_check_anchors;
    c.max_dist_x = misc.max_dist_x;
    c.max_iter   = misc.max_iter;
}

}  // anonymous namespace

extern "C" {

bool gpu_chain_apply_constants(const gpu_chain_ctx_t *ctx, Misc misc) {
    if (ctx == NULL) return false;
    const int dev = ctx->device_id;
    if (dev < 0 || dev >= MM_MAX_DEVICES) {
        mm_log_error("gpu_chain_apply_constants: device_id {} out of range [0, {})",
                     dev, MM_MAX_DEVICES);
        std::abort();
    }

    const int long_seg_cutoff   = ctx->score_config.long_seg_cutoff;
    const int mid_seg_cutoff    = ctx->score_config.mid_seg_cutoff;
    const int cut_check_anchors = ctx->range_config.cut_check_anchors;

    g_const_mu[dev].lock();

#if MM_GPU_CHAIN_CONST_CACHE
    if (cache_matches(g_const_cache[dev], misc, long_seg_cutoff,
                      mid_seg_cutoff, cut_check_anchors)) {
        // Fast path: identical constants are already resident. Drop the lock
        // immediately; concurrent cache-hit submits can run in parallel.
        g_const_mu[dev].unlock();
        return false;
    }
#endif

    // Slow path: upload all six fields under the lock. The lock STAYS HELD
    // on return; the caller (gpu_chain_submit) releases it after the kernel
    // launches that read these constants have been queued.
    plscore_upload_misc(ctx, misc);
    plrange_upload_misc(ctx, misc);

    cache_store(g_const_cache[dev], misc, long_seg_cutoff,
                mid_seg_cutoff, cut_check_anchors);
    g_const_upload_count.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void gpu_chain_release_constants(const gpu_chain_ctx_t *ctx) {
    if (ctx == NULL) return;
    const int dev = ctx->device_id;
    if (dev < 0 || dev >= MM_MAX_DEVICES) return;
    g_const_mu[dev].unlock();
}

uint64_t mm_gpu_chain_const_upload_count(void) {
    return g_const_upload_count.load(std::memory_order_relaxed);
}

}  // extern "C"
