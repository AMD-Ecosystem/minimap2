/**
 * @file option.h
 * @brief Minimap2 options initialization declarations
 * 
 * Contains function declarations for option initialization.
 * Implementations are in core/src/options.c
 */

#ifndef MM2_OPTION_H
#define MM2_OPTION_H

#include "minimap.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Option initialization functions */
void mm_idxopt_init(mm_idxopt_t *opt);
void mm_mapopt_init(mm_mapopt_t *opt);

/* Preset and validation functions */
int mm_set_opt(const char *preset, mm_idxopt_t *io, mm_mapopt_t *mo);
int mm_check_opt(const mm_idxopt_t *io, const mm_mapopt_t *mo);
void mm_mapopt_max_intron_len(mm_mapopt_t *opt, int max_intron_len);

#ifdef __cplusplus
}
#endif

#endif /* MM2_OPTION_H */
