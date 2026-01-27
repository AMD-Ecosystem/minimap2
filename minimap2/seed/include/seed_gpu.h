#ifndef SEED_GPU_H
#define SEED_GPU_H

#include "minimap.h"  /* for mm128_t */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Copy minimizers to array with index tracking (GPU version)
 * Equivalent to: for (i = 0; i < n; ++i) { a[i].x = mv_a[i].x; a[i].y = i; }
 * 
 * @param a      Output array (host memory, pre-allocated)
 * @param mv_a   Input minimizer array (host memory)
 * @param n      Number of elements
 */
void mm_copy_mz_gpu(mm128_t* a, const mm128_t* mv_a, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* SEED_GPU_H */
