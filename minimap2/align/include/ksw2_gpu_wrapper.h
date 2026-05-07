#ifndef KSW2_GPU_WRAPPER_H_
#define KSW2_GPU_WRAPPER_H_

#include <stdint.h>

#include "ksw2.h"

#ifdef __cplusplus
extern "C" {
#endif

struct mm_gpu_align_ctx_s;
typedef struct mm_gpu_align_ctx_s mm_gpu_align_ctx_t;

/*
 * Standalone per-call GPU wrappers (ksw2_gpu_wrapper.cpp).
 *
 * Each call allocates device memory, transfers data, launches a single kernel,
 * synchronises, and frees.  These are useful for testing and debugging but are
 * NOT used on the main alignment hot-path — the worker-pool wrappers in
 * gpu_align_dispatch.cpp are used there instead.
 */
#ifdef HAVE_GPU_ALIGNMENT
void ksw_extz2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t q, int8_t e, int w, int zdrop,
    int end_bonus, int flag, ksw_extz_t* ez);
void ksw_extd2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t gapo, int8_t gape, int8_t gapo2, int8_t gape2,
    int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);

/*
 * Context-managed worker pool wrappers (gpu_align_dispatch.cpp).
 */
void ksw_extd2_gpu_worker_wrapper(mm_gpu_align_ctx_t* ctx,
    void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t gapo, int8_t gape, int8_t gapo2, int8_t gape2,
    int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);
void ksw_extz2_gpu_worker_wrapper(mm_gpu_align_ctx_t* ctx,
    void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat,
    int8_t gapo, int8_t gape,
    int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);

/*
 * Multialign batch API (gpu_align_dispatch.cpp).
 * Each thread uses its own batch indexed by tid.
 */
void ksw_extd2_gpu_multialign_init_batch(mm_gpu_align_ctx_t* ctx, int tid,
    int8_t q, int8_t e, int8_t q2, int8_t e2,
    const int8_t* mat, int zdrop, int end_bonus);
void ksw_extd2_gpu_multialign_submit(mm_gpu_align_ctx_t* ctx, int tid,
    void* km, int qlen, const uint8_t* query,
    int tlen, const uint8_t* target, int w, ksw_extz_t* ez);
int ksw_extd2_gpu_multialign_run(mm_gpu_align_ctx_t* ctx, int tid, int flag);
const ksw_extz_t* ksw_extd2_gpu_multialign_results(mm_gpu_align_ctx_t* ctx, int tid);
void ksw_extd2_gpu_multialign_reset(mm_gpu_align_ctx_t* ctx, int tid);

/* Context lifecycle. */
mm_gpu_align_ctx_t* mm_gpu_align_ctx_create(int n_workers, int n_threads);
void mm_gpu_align_ctx_destroy(mm_gpu_align_ctx_t* ctx);
#endif

#ifdef __cplusplus
}
#endif

#endif /* KSW2_GPU_WRAPPER_H_ */
