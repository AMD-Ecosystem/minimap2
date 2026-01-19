#ifndef MM2_SPLITIDX_H
#define MM2_SPLITIDX_H

#include <stdio.h>
#include <stdint.h>
#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Split index functions - defined in splitidx.c */
FILE *mm_split_init(const char *prefix, const mm_idx_t *mi);
mm_idx_t *mm_split_merge_prep(const char *prefix, int n_splits, FILE **fp, uint32_t *n_seq_part);
int mm_split_merge(int n_segs, const char **fn, const mm_mapopt_t *opt, int n_split_idx);
void mm_split_rm_tmp(const char *prefix, int n_splits);

#ifdef __cplusplus
}
#endif

#endif /* MM2_SPLITIDX_H */
