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
 *   2. Skip the upload entirely when the values already match what's resident
 *      on the device.
 *   3. Allow multiple concurrent submits with matching constants to queue
 *      their kernels in parallel (the multi-worker single-ctx case is the
 *      hot path on real workloads).
 *
 * Strategy: per-device READER-WRITER lock + per-device "last known good"
 * cache keyed by the six fields above. Cache HIT takes the read lock; cache
 * MISS takes the write lock + uploads. In BOTH cases the lock is held across
 * the caller's kernel-queueing window (until gpu_chain_submit calls
 * gpu_chain_release_constants after plchain_cal_score_async returns).
 *
 * Why hold the lock through the queue window even on HIT?
 *   gpu_chain_submit -> plchain_cal_score_async asynchronously enqueues many
 *   ops onto the worker stream and includes two host-blocking
 *   cudaStreamSynchronize calls in the middle (it has to read num_long_seg
 *   off the device before sizing the next copy). During those blocking syncs
 *   another host thread can drive a MISS upload from a different ctx with
 *   different params; legacy-default-stream sync ensures any kernels we have
 *   ALREADY queued drain before the upload runs (those are correct), but
 *   kernels we queue AFTERWARD -- specifically plscore_async_long_forward_dp
 *   at the tail of plchain_cal_score_async -- would read the just-uploaded
 *   constants instead of ours. Holding a read lock for the duration of our
 *   queueing window blocks any concurrent writer from racing in.
 *
 * Why a reader-writer lock and not a plain mutex?
 *   In the common case (single ctx, multiple GPU workers, identical Misc
 *   across all submits) every call HITs and proceeds in parallel with the
 *   others under the read lock. A plain mutex would serialize all those
 *   concurrent same-params HITs and undo the multi-worker pool.
 *
 * The cache is a process-wide singleton (keyed by device id), NOT a member
 * of gpu_chain_ctx_t, because the device-side __constant__ memory itself is
 * a process/device singleton; multiple ctxs on the same device must
 * coordinate on that single physical copy.
 *
 * Disable via -DMM_GPU_CHAIN_CONST_CACHE=0 (every submit takes the write
 * path under the rwlock, with no fast-path read-lock branch). Tests inspect
 * mm_gpu_chain_const_upload_count() to assert miss-path upload behaviour.
 */

#include "plchain.h"
#include "plutils.h"
#include "plmem.cuh"
#include "plscore.cuh"
#include "plrange.cuh"
#include "mm_log.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>  // std::abort
#include <cstring>
#include <pthread.h>

namespace {

struct gpu_const_cache_t {
    bool valid = false;
    Misc misc;                         // covers max_dist_x / max_iter / etc.
    int  long_seg_cutoff   = 0;        // plscore __constant__
    int  mid_seg_cutoff    = 0;        // plscore __constant__
    int  cut_check_anchors = 0;        // plrange __constant__
};

// Per-device reader-writer lock + cache. MM_MAX_DEVICES (16 by default) is
// enough for any single-node setup; gpu_chain_init asserts ctx->device_id is
// in range. PTHREAD_RWLOCK_INITIALIZER gives us static init with no setup
// hook needed; pthread is already pulled in by plmem.cuh for the worker pool
// mutex, so this introduces no new dependency.
pthread_rwlock_t    g_const_rwlock[MM_MAX_DEVICES] = {
    /* 16 * */ PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
    PTHREAD_RWLOCK_INITIALIZER, PTHREAD_RWLOCK_INITIALIZER,
};
static_assert(MM_MAX_DEVICES == 16,
              "g_const_rwlock initializer assumes MM_MAX_DEVICES == 16; "
              "extend the brace-init list if you change this.");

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
    // misc.max_dist_x / max_iter are part of Misc and covered by memcmp,
    // so we don't compare them separately.
    return std::memcmp(&c.misc, &misc, sizeof(Misc)) == 0;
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

#if MM_GPU_CHAIN_CONST_CACHE
    // Fast path: try a read lock first. If the cache matches, KEEP the read
    // lock held and return; concurrent same-params readers all hold the read
    // lock simultaneously and queue their kernels in parallel. The caller
    // (gpu_chain_submit) releases the read lock after plchain_cal_score_async
    // finishes queueing.
    pthread_rwlock_rdlock(&g_const_rwlock[dev]);
    if (cache_matches(g_const_cache[dev], misc, long_seg_cutoff,
                      mid_seg_cutoff, cut_check_anchors)) {
        return true;  // read lock held; caller must release
    }
    // Cache miss under read lock. pthread does NOT support atomic
    // shared->exclusive upgrade, so we drop the read lock and re-acquire as
    // writer. Another thread may upload our exact params during the gap; we
    // re-check under the write lock to avoid a redundant upload.
    pthread_rwlock_unlock(&g_const_rwlock[dev]);
#endif

    // Slow path: take the write lock, optionally re-check, upload if still
    // mismatched. The write lock STAYS HELD on return; caller releases after
    // queueing kernels. Concurrent readers/writers block until that release.
    pthread_rwlock_wrlock(&g_const_rwlock[dev]);

#if MM_GPU_CHAIN_CONST_CACHE
    if (cache_matches(g_const_cache[dev], misc, long_seg_cutoff,
                      mid_seg_cutoff, cut_check_anchors)) {
        // Another thread uploaded our exact params during the read->write
        // gap. No upload needed; keep the write lock held so the caller's
        // kernel-queueing window is still protected from the next writer.
        return true;
    }
#endif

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
    // pthread_rwlock_unlock works for both read and write holders, so we do
    // not need to track which kind of lock we acquired in apply_constants.
    pthread_rwlock_unlock(&g_const_rwlock[dev]);
}

uint64_t mm_gpu_chain_const_upload_count(void) {
    return g_const_upload_count.load(std::memory_order_relaxed);
}

}  // extern "C"
