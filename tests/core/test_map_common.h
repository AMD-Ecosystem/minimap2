/**
 * Common test fixture and helpers for mm_map_* tests.
 * 
 * This header provides:
 * - MapTestFixture: Base fixture that creates index from test case reference sequence
 * - MapParamTestFixture: Parameterized fixture for testing against all test cases
 * - Helper functions for reading/writing FASTA files
 * - Utility functions for chain data extraction
 * 
 * Test case data (inputs and expected values) is defined in test_cases.h.
 */
#ifndef TEST_MAP_COMMON_H
#define TEST_MAP_COMMON_H

#include <gtest/gtest.h>
#include "mmpriv.h"
#include "bseq.h"
#include "kalloc.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include "test_cases.h"

// ============================================================================
// Default test case reference (for non-parameterized tests)
// ============================================================================

static const MappingTestCase& DEFAULT_TEST_CASE = *ALL_TEST_CASES[0];

// ============================================================================
// Utility functions for chain data extraction
// ============================================================================

// Extract chain score from u array element (upper 32 bits)
inline int32_t getChainScore(uint64_t u) {
    return (int32_t)(u >> 32);
}

// Extract chain length from u array element (lower 32 bits)
inline int32_t getChainLen(uint64_t u) {
    return (int32_t)(u & 0xFFFFFFFF);
}

// Extract query position from anchor y field (lower 32 bits)
inline uint32_t getAnchorQPos(uint64_t y) {
    return (uint32_t)(y & 0xFFFFFFFF);
}

// Extract q_span from anchor y field (upper 32 bits)
inline uint32_t getAnchorQSpan(uint64_t y) {
    return (uint32_t)(y >> 32);
}

// Helper: write sequence to FASTA file with 70bp line wrapping
inline bool writeFasta(const char* path, const char* name, const char* seq) {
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

// Helper to free mm_bseq1_t array
inline void freeSeqs(mm_bseq1_t* seqs, int n_seq) {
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
// Generate sanitized test name from test case name
// ============================================================================

inline std::string testCaseNameGenerator(
    const ::testing::TestParamInfo<const MappingTestCase*>& info) {
    std::string name = info.param->name;
    std::replace(name.begin(), name.end(), ' ', '_');
    std::replace(name.begin(), name.end(), '-', '_');
    return name;
}

// ============================================================================
// Base test fixture (non-parameterized, uses DEFAULT_TEST_CASE)
// ============================================================================

/**
 * Common test fixture for mapping tests.
 * Creates index from DEFAULT_TEST_CASE reference sequence and provides helpers.
 */
class MapTestFixture : public ::testing::Test {
protected:
    mm_idx_t* mi = nullptr;
    mm_mapopt_t opt;
    mm_idxopt_t iopt;
    mm_tbuf_t* tbuf = nullptr;
    
    // Subclasses can override these for different temp file paths
    virtual const char* getRefPath() const { return "/tmp/test_ref.fa"; }
    virtual const char* getQueryPath() const { return "/tmp/test_query.fa"; }
    
    // Get test case (override in parameterized tests)
    virtual const MappingTestCase& getTestCase() const { return DEFAULT_TEST_CASE; }

    void SetUp() override {
        const MappingTestCase& tc = getTestCase();
        
        // Initialize index options
        mm_idxopt_init(&iopt);
        mm_mapopt_init(&opt);
        
        // Build index from test case reference sequence
        ASSERT_TRUE(writeFasta(getRefPath(), tc.ref_name, tc.ref_seq))
            << "Failed to create temp reference file";
        ASSERT_TRUE(writeFasta(getQueryPath(), tc.query_name, tc.query_seq))
            << "Failed to create temp query file";

        mm_idx_reader_t* idx_rdr = mm_idx_reader_open(getRefPath(), &iopt, nullptr);
        if (idx_rdr) {
            mi = mm_idx_reader_read(idx_rdr, 1);
            mm_idx_reader_close(idx_rdr);
        }
        
        // Update mapopt based on index
        if (mi) {
            mm_mapopt_update(&opt, mi);
            mm_idx_index_name(mi);
        }
        
        // Create thread buffer
        tbuf = mm_tbuf_init();
    }

    void TearDown() override {
        if (mi) mm_idx_destroy(mi);
        if (tbuf) mm_tbuf_destroy(tbuf);
        std::remove(getRefPath());
        std::remove(getQueryPath());
    }
    
    // Helper to create chain_read_t from sequence
    chain_read_t createRead(const char* name, const char* seq, void* km) {
        chain_read_t read;
        memset(&read, 0, sizeof(chain_read_t));
        
        read.n_seg = 1;
        read.qlens = (int*)kmalloc(km, sizeof(int));
        read.qlens[0] = strlen(seq);
        
        read.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read.qseqs[0] = seq;
        
        strncpy(read.seq.name, name, 199);
        read.seq.name[199] = '\0';
        read.seq.qlen_sum = read.qlens[0];
        
        return read;
    }
    
    // Helper to read query sequences from temp file
    mm_bseq1_t* readQuerySeqs(int& n_seq, int chunk_size = 1024) {
        mm_bseq_file_t* fp = mm_bseq_open(getQueryPath());
        if (!fp) return nullptr;
        mm_bseq1_t* seqs = mm_bseq_read(fp, chunk_size, 0, &n_seq);
        mm_bseq_close(fp);
        return seqs;
    }
    
    /**
     * Create a minimal chain_read_t structure for chaining tests.
     * Only sets fields needed by mm_map_chain (no sequence data).
     */
    chain_read_t createMinimalRead(const char* name, int qlen, void* km) {
        chain_read_t read;
        memset(&read, 0, sizeof(chain_read_t));
        read.n_seg = 1;
        read.qlens = (int*)kmalloc(km, sizeof(int));
        read.qlens[0] = qlen;
        read.seq.qlen_sum = qlen;
        strncpy(read.seq.name, name, 199);
        read.seq.name[199] = '\0';
        return read;
    }
    
    /**
     * Populate chain_read_t with constant anchor data from test case.
     * This allows skipping mm_map_seed and testing mm_map_chain in isolation.
     */
    void populateAnchorsFromConstants(chain_read_t& read, void* km, 
                                       const MappingTestCase& tc, uint32_t q_span = 0) {
        if (q_span == 0) q_span = tc.getKmerSize();
        
        read.n = tc.n_expected_anchors;
        read.a = (mm128_t*)kmalloc(km, read.n * sizeof(mm128_t));
        
        for (size_t i = 0; i < tc.n_expected_anchors; i++) {
            read.a[i].x = tc.expected_anchors[i].x;
            read.a[i].y = ((uint64_t)q_span << 32) | tc.expected_anchors[i].y;
        }
        
        read.n_mini_pos = tc.n_expected_anchors;
        read.rep_len = 0;
        read.frag_gap = 0;  // Will be set by mm_map_chain
    }
    
    /**
     * Create a chain_read_t with constant chain data for testing mm_map_align.
     * This skips both seeding and chaining, using pre-computed chain anchors.
     */
    void createReadWithConstantChain(chain_read_t& read, void* km, const MappingTestCase& tc) {
        const ExpectedChain* chain = tc.getPrimaryChain();
        
        memset(&read, 0, sizeof(chain_read_t));
        
        // Set up sequence info from test case
        read.n_seg = 1;
        read.qlens = (int*)kmalloc(km, sizeof(int));
        read.qlens[0] = tc.query_len;
        read.seq.qlen_sum = tc.query_len;
        strncpy(read.seq.name, tc.query_name, 199);
        
        // Set up sequence pointers (needed for DP alignment)
        read.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read.qseqs[0] = tc.query_seq;
        
        // Populate anchors from constants - use only the chain anchors (starting from index 4)
        // Anchors 0-3 are outside the main chain range
        const uint32_t q_span = tc.getKmerSize();
        const int chain_start = 4;  // First anchor at position 651
        const int chain_len = chain ? chain->length : 0;
        
        read.n = chain_len;
        read.a = (mm128_t*)kmalloc(km, read.n * sizeof(mm128_t));
        for (int i = 0; i < chain_len; i++) {
            const ExpectedAnchor* anchor = tc.getAnchor(chain_start + i);
            if (anchor) {
                read.a[i].x = anchor->x;
                read.a[i].y = ((uint64_t)q_span << 32) | anchor->y;
            }
        }
        
        // Set chain output (what mm_map_chain would produce)
        read.n_u = 1;
        read.u = (uint64_t*)kmalloc(km, sizeof(uint64_t));
        int32_t chain_score = chain ? chain->score : 0;
        read.u[0] = ((uint64_t)chain_score << 32) | chain_len;
        
        // mini_pos is needed but can be empty for alignment
        read.mini_pos = (uint64_t*)kmalloc(km, sizeof(uint64_t));
        read.mini_pos[0] = 0;
        
        read.n_mini_pos = chain_len;
        read.rep_len = 0;
        read.frag_gap = 5000;
    }
    
    // Helper: Cleanup alignment results
    void freeAlignments(mm_reg1_t* regs, int n_regs) {
        if (!regs) return;
        for (int i = 0; i < n_regs; i++) {
            free(regs[i].p);
        }
        free(regs);
    }
    
    // Helper: Reverse complement a sequence
    std::string reverseComplement(const char* seq) {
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
};

// ============================================================================
// Parameterized test fixture - tests run against ALL_TEST_CASES
// ============================================================================

/**
 * Parameterized test fixture for mapping tests.
 * Runs each test against all test cases in ALL_TEST_CASES.
 */
class MapParamTestFixture : public MapTestFixture,
                            public ::testing::WithParamInterface<const MappingTestCase*> {
protected:
    const MappingTestCase& getTestCase() const override {
        return *GetParam();
    }
};

#endif // TEST_MAP_COMMON_H
