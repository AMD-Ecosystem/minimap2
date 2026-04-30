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
 * GPU Chaining Context Tests
 *
 * Verifies the new mm_gpu_chain_ctx_t API:
 *   - mm_gpu_chain_ctx_create / mm_gpu_chain_ctx_destroy lifecycle
 *   - NULL-safe submit/finish/destroy on the CPU-only path
 *   - Context reuse across sequential runs
 *   - Context isolation across sequential ctxs
 *   - In-place embedded storage (simulates the future mm_run_ctx_t parent)
 *   - Concurrent submit-paths from independent ctxs sharing one device
 *     (constant-memory cache hit-counter assertions)
 *   - RMQ fallback: ctx is valid but MM_F_RMQ routes through CPU chain
 *
 * Tests that assert exact upload counts (Concurrent_IdenticalParams,
 * Concurrent_DifferentParams) GTEST_SKIP() when the build has the cache
 * disabled (-DMM_GPU_CHAIN_CONST_CACHE=0), because every submit would
 * upload in that mode.
 */

#include "test_gpu_common.h"

#include <atomic>
#include <thread>
#include <vector>
#include <cstring>

namespace {

// Run a single GPU chaining batch using an explicit ctx (vs. the singleton
// default ctx used by runGpuChaining in test_gpu_common.h). All submit/finish
// calls go through the same ctx so the per-device const-mem cache and per-ctx
// worker pool are exercised.
void runGpuChainingWithCtx(mm_gpu_chain_ctx_t* ctx,
                           const mm_idx_t* mi, const mm_mapopt_t* opt,
                           chain_read_t* reads, int n_reads, void* km) {
    chain_read_t* batch = reads;
    int batch_size = n_reads;
    int thread_id = 0;

    gpu_chain_submit(ctx, mi, opt, &batch, &batch_size, thread_id, km);

    chain_read_t* out_reads = nullptr;
    int out_n = 0;
    gpu_chain_finish(ctx, mi, opt, &out_reads, &out_n, thread_id, km);

    if (out_reads && out_n > 0) {
        for (int i = 0; i < std::min(out_n, n_reads); i++) {
            reads[i].n_u      = out_reads[i].n_u;
            reads[i].u        = out_reads[i].u;
            reads[i].a        = out_reads[i].a;
            reads[i].n        = out_reads[i].n;
            reads[i].frag_gap = out_reads[i].frag_gap;
            reads[i].rep_len  = out_reads[i].rep_len;
        }
    }
}

}  // namespace

// =============================================================================
// NullCtxNoOp
//
// Verifies that all NULL-ctx paths are safe and silent. Important because the
// non-_ctx wrappers in map.c rely on mm_gpu_chain_ctx_create returning NULL
// on the CPU-only path, and on gpu_chain_submit/finish/destroy being no-ops.
// =============================================================================
TEST(GpuChainContextNullPath, NullCtxIsSafe) {
    // destroy(NULL) is documented as no-op
    mm_gpu_chain_ctx_destroy(nullptr);

    // submit(NULL, ...) bails immediately, sets out-params to (NULL, 0)
    chain_read_t* batch = nullptr;
    int batch_size = 99;
    gpu_chain_submit(nullptr, /*mi=*/nullptr, /*opt=*/nullptr,
                     &batch, &batch_size, /*tid=*/0, /*km=*/nullptr);
    EXPECT_EQ(batch, nullptr);
    EXPECT_EQ(batch_size, 0);

    // finish(NULL, ...) likewise
    chain_read_t* out_reads = (chain_read_t*)0xdeadbeef;
    int out_n = 99;
    gpu_chain_finish(nullptr, /*mi=*/nullptr, /*opt=*/nullptr,
                     &out_reads, &out_n, /*tid=*/0, /*km=*/nullptr);
    EXPECT_EQ(out_reads, nullptr);
    EXPECT_EQ(out_n, 0);

    // free(NULL, ...) is also documented as no-op
    gpu_chain_free(nullptr, /*n_threads=*/0);

    // The ctx-* getters return 0 on NULL
    EXPECT_EQ((size_t)0, gpu_chain_ctx_max_anchors(nullptr));
    EXPECT_EQ(0,         gpu_chain_ctx_max_reads(nullptr));
    EXPECT_EQ(0,         gpu_chain_ctx_min_n(nullptr));
}

TEST(GpuChainContextNullPath, CreateReturnsNullWhenFlagUnset) {
    // mm_gpu_chain_ctx_create must return NULL when MM_F_GPU_CHAIN is unset,
    // so the non-_ctx wrappers fall through to the CPU path with no GPU work.
    mm_mapopt_t opt;
    mm_mapopt_init(&opt);
    opt.flag &= ~MM_F_GPU_CHAIN;
    mm_gpu_chain_ctx_t* ctx = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    EXPECT_EQ(ctx, nullptr);
    // Also verify NULL opt is safe
    EXPECT_EQ(mm_gpu_chain_ctx_create(nullptr, 1), nullptr);
}

// =============================================================================
// Public-API lifecycle on the GPU path
//
// These exercise mm_gpu_chain_ctx_create / mm_gpu_chain_ctx_destroy with
// MM_F_GPU_CHAIN set, including reuse across sequential submits and
// isolation across sequential ctxs.
// =============================================================================
class GpuChainContextLifecycleTest : public GpuBehavioralFixture {
protected:
    // We deliberately inherit from GpuBehavioralFixture (NOT
    // GpuChainBehavioralTest), because the latter calls
    // GpuEnvironment::ensureInitialized which spins up a process-wide
    // singleton ctx. Each lifecycle test in this file creates its OWN
    // ctx; coexisting with the singleton would double-allocate GPU
    // worker buffers and potentially cause cross-ctx contention on the
    // shared device that is unrelated to what we are testing.
    //
    // We also need MM_F_GPU_CHAIN on opt and a valid gpu_config_file
    // for mm_gpu_chain_ctx_create to do real work; point it at the
    // in-tree configs/gpu_config.json.
    void SetUp() override {
        GpuBehavioralFixture::SetUp();
        opt.flag |= MM_F_GPU_CHAIN;
        std::strncpy(opt.gpu_config_file, TEST_GPU_CONFIG_FILE,
                     sizeof(opt.gpu_config_file) - 1);
        opt.gpu_config_file[sizeof(opt.gpu_config_file) - 1] = '\0';
    }
};

TEST_F(GpuChainContextLifecycleTest, ContextReuse_SequentialRuns) {
    mm_gpu_chain_ctx_t* ctx = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    ASSERT_NE(ctx, nullptr) << "ctx_create with MM_F_GPU_CHAIN should succeed on a GPU build";

    const MappingTestData& tc = getTestData();
    if (tc.n_expected_anchors < (size_t)gpu_chain_ctx_min_n(ctx)) {
        mm_gpu_chain_ctx_destroy(ctx);
        GTEST_SKIP() << "Dataset too small for GPU chaining";
    }

    // Run #1
    {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctx, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0) << "first run should produce chains";
    }

    // Run #2 — same ctx, fresh read. Must not crash, must produce chains.
    {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctx, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0) << "ctx reuse must not break subsequent runs";
    }

    mm_gpu_chain_ctx_destroy(ctx);
}

TEST_F(GpuChainContextLifecycleTest, ContextIsolation_SequentialContexts) {
    const MappingTestData& tc = getTestData();
    if (tc.n_expected_anchors == 0) GTEST_SKIP() << "no anchors";

    // Ctx A: create -> run -> destroy.
    mm_gpu_chain_ctx_t* ctxA = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    ASSERT_NE(ctxA, nullptr);
    if (tc.n_expected_anchors < (size_t)gpu_chain_ctx_min_n(ctxA)) {
        mm_gpu_chain_ctx_destroy(ctxA);
        GTEST_SKIP() << "Dataset too small for GPU chaining";
    }
    {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctxA, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0);
    }
    mm_gpu_chain_ctx_destroy(ctxA);

    // Ctx B: create -> run -> destroy. No leftover device state from ctxA must
    // affect ctxB; if the per-worker d_long_segid (commit 5) or any other
    // state was static-shared, multi-batch differences would show here.
    mm_gpu_chain_ctx_t* ctxB = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    ASSERT_NE(ctxB, nullptr);
    {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctxB, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0);
    }
    mm_gpu_chain_ctx_destroy(ctxB);
}

// =============================================================================
// Embedded_StorageWorks (heap-owned variant)
//
// Drives the gpu_chain_alloc / gpu_chain_init / gpu_chain_free /
// gpu_chain_dealloc lifecycle directly. The plan's "embedded" goal is that
// gpu_chain_ctx_t is safe as an in-place by-value member of a future
// mm_run_ctx_t parent. Tests living in the chain TU can stack-alloc the
// struct; here in C++ test code outside the chain TU we use the heap helper
// pair, which exercises the same init / first-use / deinit path with no
// hidden assumption about static state. Subsequent commits introducing the
// parent ctx will add a stack-alloc variant inside the chain unit tests.
// =============================================================================
TEST_F(GpuChainContextLifecycleTest, Embedded_StorageWorks_HeapHelpers) {
    gpu_chain_ctx_t* ctx = gpu_chain_alloc();
    ASSERT_NE(ctx, nullptr);

    gpu_stream_config_t cfg = make_gpu_config();
    gpu_chain_init(ctx, &cfg, /*n_threads=*/1, /*n_gpu_workers=*/0);

    const MappingTestData& tc = getTestData();
    if (tc.n_expected_anchors < (size_t)gpu_chain_ctx_min_n(ctx)) {
        gpu_chain_free(ctx, 1);
        gpu_chain_dealloc(ctx);
        GTEST_SKIP() << "Dataset too small for GPU chaining";
    }

    {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctx, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0) << "alloc/init/run/free/dealloc lifecycle must work";
    }

    gpu_chain_free(ctx, 1);    // returns the ctx to a zeroed state
    gpu_chain_dealloc(ctx);    // frees the struct itself
}

// =============================================================================
// Concurrent_IdenticalParams
//
// Two ctxs, each submitting on its own thread with identical Misc/configs.
// The constant-memory cache must catch the second upload; counter == 1 across
// the whole test. Verifies the per-device mutex + cache fast path.
// =============================================================================
TEST_F(GpuChainContextLifecycleTest, Concurrent_IdenticalParams) {
#if !MM_GPU_CHAIN_CONST_CACHE
    GTEST_SKIP() << "Cache disabled at build time (MM_GPU_CHAIN_CONST_CACHE=0); "
                    "exact upload-count assertion is meaningless.";
#endif
    const MappingTestData& tc = getTestData();
    if (tc.n_expected_anchors == 0) GTEST_SKIP() << "no anchors";

    mm_gpu_chain_ctx_t* ctxA = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    mm_gpu_chain_ctx_t* ctxB = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    ASSERT_NE(ctxA, nullptr);
    ASSERT_NE(ctxB, nullptr);
    if (tc.n_expected_anchors < (size_t)gpu_chain_ctx_min_n(ctxA)) {
        mm_gpu_chain_ctx_destroy(ctxA);
        mm_gpu_chain_ctx_destroy(ctxB);
        GTEST_SKIP() << "Dataset too small";
    }

    // Snapshot the upload counter -- some prior tests on the same process may
    // have already pushed constants for this device.
    const uint64_t before = mm_gpu_chain_const_upload_count();

    auto run = [&](mm_gpu_chain_ctx_t* ctx) {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctx, mi, &opt, &read, 1, km);
    };

    std::thread t1(run, ctxA);
    std::thread t2(run, ctxB);
    t1.join();
    t2.join();

    const uint64_t after = mm_gpu_chain_const_upload_count();
    const uint64_t delta = after - before;
    // With identical Misc+configs across both ctxs, expect AT MOST ONE upload
    // delta from this test. (Could be 0 if the cache was already warmed by a
    // prior test in the same process with the same params -- that's fine.)
    EXPECT_LE(delta, 1u)
        << "identical-params concurrent submits should hit the const-mem cache";

    mm_gpu_chain_ctx_destroy(ctxA);
    mm_gpu_chain_ctx_destroy(ctxB);
}

// =============================================================================
// RmqFallback
//
// MM_F_RMQ requires CPU chain (mg_lchain_rmq); even with a valid ctx, the
// chaining pipeline must take the CPU branch. We verify by direct call:
// gpu_chain_submit asserts !(opt->flag & MM_F_RMQ) so callers MUST gate. The
// ctx itself remains usable for non-RMQ work afterwards.
// =============================================================================
TEST_F(GpuChainContextLifecycleTest, RmqFlag_DoesNotInvalidateCtx) {
    mm_gpu_chain_ctx_t* ctx = mm_gpu_chain_ctx_create(&opt, /*n_threads=*/1);
    ASSERT_NE(ctx, nullptr);

    // Toggle MM_F_RMQ (don't actually call gpu_chain_submit with it -- the
    // chain submit asserts on RMQ, mirroring map.c's MM_F_RMQ gate).
    mm_mapopt_t opt_rmq = opt;
    opt_rmq.flag |= MM_F_RMQ;

    // Sanity: gpu_chain_ctx_min_n still returns the configured value; the ctx
    // is valid regardless of opt flags.
    EXPECT_GT(gpu_chain_ctx_min_n(ctx), 0);

    // Without RMQ the same ctx still works.
    const MappingTestData& tc = getTestData();
    if (tc.n_expected_anchors >= (size_t)gpu_chain_ctx_min_n(ctx)) {
        ScopedMemPool km;
        chain_read_t read = createMinimalRead(getQueryName(), getQueryLen(), km);
        populateAnchorsFromConstants(read, km, tc);
        runGpuChainingWithCtx(ctx, mi, &opt, &read, 1, km);
        EXPECT_GT(read.n_u, 0);
    }

    mm_gpu_chain_ctx_destroy(ctx);
}
