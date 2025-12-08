/**
 * Common test fixture and helpers for mm_map_seed and mm_map_chain tests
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
#include "embedded_mt_sequences.h"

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

/**
 * Common test fixture for mapping tests.
 * Creates index from embedded MT-human sequence and provides helpers.
 */
class MapTestFixture : public ::testing::Test {
protected:
    mm_idx_t* mi = nullptr;
    mm_mapopt_t opt;
    mm_idxopt_t iopt;
    mm_tbuf_t* tbuf = nullptr;
    
    // Subclasses can override these for different temp file paths
    virtual const char* getRefPath() const { return "/tmp/mt_human_test.fa"; }
    virtual const char* getQueryPath() const { return "/tmp/mt_orang_test.fa"; }

    void SetUp() override {
        // Initialize index options
        mm_idxopt_init(&iopt);
        mm_mapopt_init(&opt);
        
        // Build index from embedded MT-human sequence
        ASSERT_TRUE(writeFasta(getRefPath(), MT_HUMAN_NAME, MT_HUMAN_SEQ))
            << "Failed to create temp reference file";
        ASSERT_TRUE(writeFasta(getQueryPath(), MT_ORANG_NAME, MT_ORANG_SEQ))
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
};

#endif // TEST_MAP_COMMON_H
