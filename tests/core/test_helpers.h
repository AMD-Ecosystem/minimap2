/**
 * Test helper utilities for mm_map_* tests.
 * 
 * This header provides:
 * - RAII helpers for memory management (ScopedMemPool, ScopedAlignments)
 * - Utility functions for chain/anchor data extraction
 * - CIGAR validation helpers
 * - File I/O helpers
 * 
 * These are standalone utilities that don't depend on test fixtures.
 */
#ifndef TEST_HELPERS_H
#define TEST_HELPERS_H

#include <gtest/gtest.h>
#include "mmpriv.h"
#include "bseq.h"
#include "kalloc.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <utility>

// ============================================================================
// RAII Helpers for Memory Management
// ============================================================================

/**
 * RAII wrapper for kalloc memory pool.
 * Automatically destroys the pool when going out of scope.
 */
class ScopedMemPool {
public:
    ScopedMemPool() : km_(km_init()) {}
    ~ScopedMemPool() { if (km_) km_destroy(km_); }
    
    // Non-copyable
    ScopedMemPool(const ScopedMemPool&) = delete;
    ScopedMemPool& operator=(const ScopedMemPool&) = delete;
    
    // Move semantics
    ScopedMemPool(ScopedMemPool&& other) noexcept : km_(other.km_) { other.km_ = nullptr; }
    ScopedMemPool& operator=(ScopedMemPool&& other) noexcept {
        if (this != &other) {
            if (km_) km_destroy(km_);
            km_ = other.km_;
            other.km_ = nullptr;
        }
        return *this;
    }
    
    void* get() const { return km_; }
    operator void*() const { return km_; }
    
    // Helper to allocate within this pool
    template<typename T>
    T* alloc(size_t count = 1) { return (T*)kmalloc(km_, count * sizeof(T)); }
    
    template<typename T>
    void free(T* ptr) { kfree(km_, ptr); }
    
private:
    void* km_;
};

/**
 * RAII wrapper for alignment results.
 * Automatically frees results when going out of scope.
 */
class ScopedAlignments {
public:
    ScopedAlignments() : regs_(nullptr), n_regs_(0) {}
    ~ScopedAlignments() { free_results(); }
    
    // Non-copyable
    ScopedAlignments(const ScopedAlignments&) = delete;
    ScopedAlignments& operator=(const ScopedAlignments&) = delete;
    
    mm_reg1_t*& regs() { return regs_; }
    int& count() { return n_regs_; }
    
    mm_reg1_t* operator->() { return regs_; }
    mm_reg1_t& operator[](int i) { return regs_[i]; }
    const mm_reg1_t& operator[](int i) const { return regs_[i]; }
    
    bool empty() const { return n_regs_ == 0 || regs_ == nullptr; }
    int size() const { return n_regs_; }
    
private:
    void free_results() {
        if (regs_) {
            for (int i = 0; i < n_regs_; i++) {
                if (regs_[i].p) free(regs_[i].p);
            }
            free(regs_);
            regs_ = nullptr;
            n_regs_ = 0;
        }
    }
    
    mm_reg1_t* regs_;
    int n_regs_;
};

// ============================================================================
// Chain/Anchor Data Extraction Utilities
// ============================================================================

// Extract chain score from u array element (upper 32 bits)
inline int32_t getChainScore(uint64_t u)
{
    return (int32_t)(u >> 32);
}

// Extract chain length from u array element (lower 32 bits)
inline int32_t getChainLen(uint64_t u)
{
    return (int32_t)(u & 0xFFFFFFFF);
}

// Extract query position from anchor y field (lower 32 bits)
inline uint32_t getAnchorQPos(uint64_t y)
{
    return (uint32_t)(y & 0xFFFFFFFF);
}

// Extract q_span from anchor y field (upper 32 bits)
inline uint32_t getAnchorQSpan(uint64_t y)
{
    return (uint32_t)(y >> 32);
}

// ============================================================================
// CIGAR Validation Utilities
// ============================================================================

// CIGAR statistics structure
struct CigarStats {
    uint32_t qlen = 0;    // Query length from CIGAR
    uint32_t rlen = 0;    // Reference length from CIGAR
    uint32_t n_match = 0; // Match operations
    uint32_t n_ins = 0;   // Insertions
    uint32_t n_del = 0;   // Deletions
    bool valid = true;    // Whether all operations are valid
};

// Calculate CIGAR query and reference consumption
inline std::pair<int, int> calculateCigarConsumption(const mm_reg1_t* r)
{
    if (!r || !r->p) return {0, 0};
    int query_consumed = 0, ref_consumed = 0;
    for (uint32_t k = 0; k < r->p->n_cigar; k++) {
        int op = r->p->cigar[k] & 0xf;
        int len = r->p->cigar[k] >> 4;
        if (op == 0 || op == 7 || op == 8) query_consumed += len;
        if (op == 0 || op == 2 || op == 3) ref_consumed += len;
    }
    return {query_consumed, ref_consumed};
}

// Validate CIGAR operations and return statistics
inline CigarStats validateCigar(const mm_reg1_t* r)
{
    CigarStats stats;
    if (!r || !r->p || r->p->n_cigar == 0) {
        stats.valid = false;
        return stats;
    }
    
    for (uint32_t i = 0; i < r->p->n_cigar; i++) {
        uint32_t op = r->p->cigar[i] & 0xf;
        uint32_t len = r->p->cigar[i] >> 4;
        
        if (len == 0 || op > 8) {
            stats.valid = false;
            continue;
        }
        
        switch (op) {
            case 0: case 7:  // M, =
                stats.qlen += len;
                stats.rlen += len;
                stats.n_match += len;
                break;
            case 1:  // I
                stats.qlen += len;
                stats.n_ins += len;
                break;
            case 2:  // D
                stats.rlen += len;
                stats.n_del += len;
                break;
            case 3:  // N (intron)
                stats.rlen += len;
                break;
            case 4:  // S (soft clip)
                stats.qlen += len;
                break;
            case 8:  // X (mismatch)
                stats.qlen += len;
                stats.rlen += len;
                break;
        }
    }
    return stats;
}

// Validate mapping quality range (uses gtest EXPECT macros)
inline void validateMappingQuality(const mm_reg1_t* regs, int n_regs, const char* context = "")
{
    for (int i = 0; i < n_regs; i++) {
        EXPECT_GE(regs[i].mapq, 0) << "MAPQ should be >= 0 for alignment " << i << context;
        EXPECT_LE(regs[i].mapq, 60) << "MAPQ should be <= 60 for alignment " << i << context;
    }
}

// ============================================================================
// Memory Cleanup Utilities
// ============================================================================

// Free alignment results (including CIGAR)
inline void freeAlignmentResults(mm_reg1_t* regs, int n_regs)
{
    if (!regs) return;
    for (int i = 0; i < n_regs; i++) {
        if (regs[i].p) free(regs[i].p);
    }
    free(regs);
}

// Free mm_bseq1_t array
inline void freeSeqs(mm_bseq1_t* seqs, int n_seq)
{
    if (!seqs) return;
    for (int i = 0; i < n_seq; i++) {
        free(seqs[i].name);
        free(seqs[i].seq);
        if (seqs[i].qual) free(seqs[i].qual);
        if (seqs[i].comment) free(seqs[i].comment);
    }
    free(seqs);
}

// ============================================================================
// File I/O Utilities
// ============================================================================

// Write sequence to FASTA file with 70bp line wrapping
inline bool writeFasta(const char* path, const char* name, const char* seq)
{
    std::ofstream ofs(path);
    if (!ofs) return false;
    ofs << '>' << name << '\n';
    size_t n = strlen(seq);
    for (size_t i = 0; i < n; i += 70) {
        ofs.write(seq + i, std::min<size_t>(70, n - i));
        ofs << '\n';
    }
    return ofs.good();
}

// ============================================================================
// String Utilities
// ============================================================================

// Reverse complement a DNA sequence
inline std::string reverseComplement(const char* seq)
{
    std::string result;
    size_t len = strlen(seq);
    result.reserve(len);
    for (size_t i = len; i > 0; --i) {
        char c = seq[i - 1];
        switch (c) {
        case 'A': case 'a': result += 'T'; break;
        case 'T': case 't': result += 'A'; break;
        case 'G': case 'g': result += 'C'; break;
        case 'C': case 'c': result += 'G'; break;
        default: result += 'N'; break;
        }
    }
    return result;
}

#endif // TEST_HELPERS_H
