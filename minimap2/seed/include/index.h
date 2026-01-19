#ifndef MM2_INDEX_H
#define MM2_INDEX_H

#include <stdio.h>
#include <stdint.h>
#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Index initialization/destruction (also in minimap.h public API) */
void mm_idxopt_init(mm_idxopt_t *opt);

/* Index query functions */
const uint64_t *mm_idx_get(const mm_idx_t *mi, uint64_t minier, int *n);
int32_t mm_idx_cal_max_occ(const mm_idx_t *mi, float f);

/* Sequence retrieval - mm_idx_getseq2 adds is_rev parameter for reverse complement */
int mm_idx_getseq2(const mm_idx_t *mi, int is_rev, uint32_t rid, uint32_t st, uint32_t en, uint8_t *seq);

#ifdef __cplusplus
}
#endif

#endif /* MM2_INDEX_H */
