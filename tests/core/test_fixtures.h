/**
 * Test fixtures for mm_map_* tests.
 * 
 * This header provides:
 * - MapTestFixture: Base fixture that creates index from test data reference sequence
 * - MapParamTestFixture: Parameterized fixture for testing against all test datas
 * - Helper methods for creating chain_read_t structures
 * 
 * Test data (inputs and expected values) is defined in test_data.h.
 * Utility functions are in test_helpers.h.
 */
#ifndef TEST_FIXTURES_H
#define TEST_FIXTURES_H

#include <gtest/gtest.h>
#include "map_priv.h"
#include "mmpriv.h"
#include "bseq.h"
#include "kalloc.h"
#include <cstdio>
#include <cstring>
#include <string>

#include "test_data.h"
#include "test_helpers.h"

// ============================================================================
// Default test data reference (for non-parameterized tests)
// ============================================================================

static const MappingTestData& DEFAULT_TEST_DATA = *ALL_TEST_DATA[0];

// ============================================================================
// Test name generator for parameterized tests
// ============================================================================

inline std::string testDataNameGenerator(
    const ::testing::TestParamInfo<const MappingTestData*>& info)
{
    std::string name = info.param->name;
    std::replace(name.begin(), name.end(), ' ', '_');
    std::replace(name.begin(), name.end(), '-', '_');
    return name;
}

// ============================================================================
// Base test fixture (non-parameterized, uses DEFAULT_TEST_DATA)
// ============================================================================

/**
 * Common test fixture for mapping tests.
 * Creates index from test data reference sequence and provides helpers.
 */
class MapTestFixture : public ::testing::Test
{
protected:
    mm_idx_t* mi = nullptr;
    mm_mapopt_t opt;
    mm_idxopt_t iopt;
    mm_tbuf_t* tbuf = nullptr;
    mutable std::string ref_path_;
    mutable std::string query_path_;

    // Override to customize path prefix (e.g., "seed", "chain", "align")
    virtual const char* getPathPrefix() const { return "test"; }

    const char* getRefPath() const {
        if (ref_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_ref_%s_%p.fa", getPathPrefix(), (void*)this);
            ref_path_ = buf;
        }
        return ref_path_.c_str();
    }

    const char* getQueryPath() const {
        if (query_path_.empty()) {
            char buf[256];
            snprintf(buf, sizeof(buf), "/tmp/test_query_%s_%p.fa", getPathPrefix(), (void*)this);
            query_path_ = buf;
        }
        return query_path_.c_str();
    }

    // Get test data (override in parameterized tests)
    virtual const MappingTestData& getTestData() const { return DEFAULT_TEST_DATA; }

    void SetUp() override
    {
        const MappingTestData& tc = getTestData();

        // Initialize index options
        mm_idxopt_init(&iopt);
        mm_mapopt_init(&opt);

        // Build index from test data reference sequence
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

    void TearDown() override
    {
        if (mi) mm_idx_destroy(mi);
        if (tbuf) mm_tbuf_destroy(tbuf);
        std::remove(getRefPath());
        std::remove(getQueryPath());
    }

    // ========================================================================
    // chain_read_t Creation Helpers
    // ========================================================================

    /**
     * Create chain_read_t from sequence string.
     */
    chain_read_t createRead(const char* name, const char* seq, void* km, int qlen = -1)
    {
        chain_read_t read;
        memset(&read, 0, sizeof(chain_read_t));

        read.n_seg = 1;
        read.qlens = (int*)kmalloc(km, sizeof(int));
        read.qlens[0] = (qlen >= 0) ? qlen : strlen(seq);

        read.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read.qseqs[0] = seq;

        if (name) {
            strncpy(read.seq.name, name, 199);
            read.seq.name[199] = '\0';
        }
        read.seq.qlen_sum = read.qlens[0];

        return read;
    }

    /**
     * Create chain_read_t from test data with full sequence info.
     * Common pattern for chaining and alignment tests.
     */
    chain_read_t createReadFromTestData(void* km, const MappingTestData& tc)
    {
        chain_read_t read;
        memset(&read, 0, sizeof(read));
        read.n_seg = 1;
        read.qlens = (int*)kmalloc(km, sizeof(int));
        read.qseqs = (const char**)kmalloc(km, sizeof(char*));
        read.qlens[0] = tc.query_len;
        read.qseqs[0] = tc.query_seq;
        read.seq.qlen_sum = tc.query_len;
        strncpy(read.seq.name, tc.query_name, 199);
        read.seq.name[199] = '\0';
        return read;
    }

    /**
     * Create minimal chain_read_t for chaining tests (no sequence data).
     */
    chain_read_t createMinimalRead(const char* name, int qlen, void* km)
    {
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

    // ========================================================================
    // Anchor/Chain Population Helpers
    // ========================================================================

    /**
     * Populate chain_read_t with constant anchor data from test data.
     * Allows skipping mm_map_seed and testing mm_map_chain in isolation.
     */
    void populateAnchorsFromConstants(chain_read_t& read, void* km,
        const MappingTestData& tc, uint32_t q_span = 0)
    {
        if (q_span == 0) q_span = tc.getKmerSize();

        read.n = tc.n_expected_anchors;
        read.a = (mm128_t*)kmalloc(km, read.n * sizeof(mm128_t));

        for (size_t i = 0; i < tc.n_expected_anchors; i++) {
            read.a[i].x = tc.expected_anchors[i].x;
            read.a[i].y = ((uint64_t)q_span << 32) | tc.expected_anchors[i].y;
        }

        read.n_mini_pos = tc.n_expected_anchors;
        read.rep_len = 0;
        read.frag_gap = 0; // Will be set by mm_map_chain
    }

    /**
     * Create chain_read_t with constant chain data for testing mm_map_align.
     * Skips both seeding and chaining, using pre-computed chain anchors.
     */
    void createReadWithConstantChain(chain_read_t& read, void* km, const MappingTestData& tc)
    {
        const ExpectedChain* chain = tc.getPrimaryChain();

        memset(&read, 0, sizeof(chain_read_t));

        // Set up sequence info from test data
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
        const int chain_start = 4; // First anchor at position 651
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

    // ========================================================================
    // File I/O Helpers
    // ========================================================================

    /**
     * Read query sequences from temp file.
     */
    mm_bseq1_t* readQuerySeqs(int& n_seq, int chunk_size = 1024)
    {
        mm_bseq_file_t* fp = mm_bseq_open(getQueryPath());
        if (!fp) return nullptr;
        mm_bseq1_t* seqs = mm_bseq_read(fp, chunk_size, 0, &n_seq);
        mm_bseq_close(fp);
        return seqs;
    }

    // ========================================================================
    // Cleanup Helpers
    // ========================================================================

    /**
     * Free alignment results (including CIGAR).
     */
    void freeAlignments(mm_reg1_t* regs, int n_regs)
    {
        if (!regs) return;
        for (int i = 0; i < n_regs; i++) {
            free(regs[i].p);
        }
        free(regs);
    }
};

// ============================================================================
// Parameterized test fixture - tests run against ALL_TEST_DATA
// ============================================================================

/**
 * Parameterized test fixture for mapping tests.
 * Runs each test against all test datas in ALL_TEST_DATA.
 */
class MapParamTestFixture : public MapTestFixture,
                            public ::testing::WithParamInterface<const MappingTestData*>
{
protected:
    const MappingTestData& getTestData() const override
    {
        return *GetParam();
    }
};

#endif // TEST_FIXTURES_H
