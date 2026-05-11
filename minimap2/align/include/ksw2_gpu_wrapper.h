#ifndef KSW2_GPU_WRAPPER_H_
#define KSW2_GPU_WRAPPER_H_

#include <stdint.h>

#include "ksw2.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Standalone per-call GPU wrappers (ksw2_gpu_wrapper.cpp).
 *
 * Each call allocates device memory, transfers data, launches a single kernel,
 * synchronises, and frees.  These are useful for testing and debugging but are
 * NOT used on the main alignment hot-path — the worker-pool / multialign APIs
 * declared in gpu/align_gpu.h are used there instead.
 *
 * GPU-only header: include only from translation units that are part of the
 * GPU build, or from CPU-side code wrapped in #ifdef HAVE_GPU_ALIGNMENT.
 */
void ksw_extz2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t q, int8_t e, int w, int zdrop,
    int end_bonus, int flag, ksw_extz_t* ez);
void ksw_extd2_gpu_wrapper(void* km, int qlen, const uint8_t* query, int tlen, const uint8_t* target,
    int8_t m, const int8_t* mat, int8_t gapo, int8_t gape, int8_t gapo2, int8_t gape2,
    int w, int zdrop, int end_bonus, int flag, ksw_extz_t* ez);

#ifdef __cplusplus
}
#endif

#endif /* KSW2_GPU_WRAPPER_H_ */
