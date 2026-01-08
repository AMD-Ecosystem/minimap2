#ifndef SDUST_H
#define SDUST_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sdust_buf_s;
typedef struct sdust_buf_s sdust_buf_t;

/**
 * Wrapper for sdust_core that allocates and destroys its own buffer
 * Identifies low-complexity regions in a DNA sequence using the SDUST algorithm
 * @param km     Thread-local memory pool; using NULL falls back to malloc()
 * @param seq    DNA sequence as byte array
 * @param l_seq  Length of sequence; if negative, strlen() is used
 * @param T      Entropy threshold (default 20; higher = more aggressive masking)
 * @param W      Window size (default 64)
 * @param n      Output: number of masked regions found
 * @return       Heap-allocated array of n masked regions encoded as (start<<32)|finish; caller must free
 */
uint64_t *sdust(void *km, const uint8_t *seq, int l_seq, int T, int W, int *n);

// the following interface dramatically reduce heap allocations when sdust is frequently called.

/**
 * Initialize an SDUST buffer with empty structures for tracking masked regions
 * @param km  Thread-local memory pool; using NULL falls back to malloc()
 * @return    Pointer to initialized sdust_buf_t structure
 */
sdust_buf_t *sdust_buf_init(void *km);

/**
 * Free all memory associated with an SDUST buffer
 * @param buf  Pointer to sdust_buf_t structure to destroy
 */
void sdust_buf_destroy(sdust_buf_t *buf);

/**
 * Core SDUST algorithm to identify low-complexity (high-entropy) regions in a DNA sequence
 * Based on Morgulis et al. (2006) symmetric DUST algorithm
 * @param seq    DNA sequence as byte array (uses seq_nt4_table for conversion)
 * @param l_seq  Length of sequence; if negative, strlen() is used
 * @param T      Entropy threshold (default 20; higher = more aggressive masking)
 * @param W      Window size (default 64)
 * @param n      Output: number of masked regions found
 * @param buf    Reusable buffer for internal state (avoids repeated allocations)
 * @return       Array of n masked regions encoded as (start<<32)|finish
 */
const uint64_t *sdust_core(const uint8_t *seq, int l_seq, int T, int W, int *n, sdust_buf_t *buf);

#ifdef __cplusplus
}
#endif

#endif
