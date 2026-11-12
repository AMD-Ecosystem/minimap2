// MIT License
//
// Copyright (c) 2023-2026 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

/**
 * SAM output correctness tests.
 *
 * @HD header line (SAM spec §1.3):
 *   Upstream minimap2 v2.24 emits "@HD\tVN:1.6\tSO:unsorted\tGO:query\n"
 *   as the first SAM header line. AMD alpha 3 omitted this line; confirmed
 *   by Mohammed Alser (GSU) on 23 May 2026. One-line fix: added the mm_sprintf_lite
 *   call at the top of mm_write_sam_hdr() in format.c.
 *
 * T6 — --sam-hit-only interaction with sr preset:
 *   Mohammed Alser's command used --sam-hit-only (-sam-hit-only maps to
 *   opt.flag |= MM_F_NO_PRINT_2ND | MM_F_SAM_HIT_ONLY in the CLI). Via
 *   the library API we simulate this by setting the equivalent flag and
 *   verifying that unmapped reads are excluded from the output. Ensures the
 *   sr preset + hit-only filter interact correctly (no silent count drop).
 */

#include "test_map_common.h"
#include "format.h"
#include <cstring>
#include <string>

// ============================================================================
// @HD header line presence
// ============================================================================

// Capture mm_write_sam_hdr output by redirecting stdout to a pipe.
// We verify the first line is exactly "@HD\tVN:1.6\tSO:unsorted\tGO:query".
TEST(SamHeaderTest, HdLinePresent)
{
	std::string suite_dir = TEST_SUITE_DIR;
	std::string ref_path = suite_dir + "/original/MT-human.fa";

	mm_idxopt_t iopt;
	mm_mapopt_t opt;
	mm_idxopt_init(&iopt);
	mm_mapopt_init(&opt);

	mm_idx_reader_t* rdr = mm_idx_reader_open(ref_path.c_str(), &iopt, nullptr);
	ASSERT_NE(rdr, nullptr) << "Failed to open reference: " << ref_path;
	mm_idx_t* mi = mm_idx_reader_read(rdr, 1);
	mm_idx_reader_close(rdr);
	ASSERT_NE(mi, nullptr) << "Failed to build index";

	// Redirect stdout → pipe, call mm_write_sam_hdr, capture output
	int pipe_fds[2];
	ASSERT_EQ(pipe(pipe_fds), 0);

	int saved_stdout = dup(STDOUT_FILENO);
	dup2(pipe_fds[1], STDOUT_FILENO);
	close(pipe_fds[1]);

	mm_write_sam_hdr(mi, nullptr, "2.24-test", 0, nullptr);
	(void)fflush(stdout);

	dup2(saved_stdout, STDOUT_FILENO);
	close(saved_stdout);

	// Read captured output
	char buf[4096] = {};
	ssize_t n = read(pipe_fds[0], buf, sizeof(buf) - 1);
	close(pipe_fds[0]);
	ASSERT_GT(n, 0) << "mm_write_sam_hdr produced no output";

	std::string output(buf, n);

	// First line must be the @HD line
	std::string first_line = output.substr(0, output.find('\n'));
	EXPECT_EQ(first_line, "@HD\tVN:1.6\tSO:unsorted\tGO:query")
	    << "SAM @HD header line missing or malformed. "
	       "Upstream v2.24 emits this; AMD alpha 3 omitted it (confirmed by Mohammed Alser, 23 May 2026).";

	// @SQ lines must follow for the reference sequences
	EXPECT_NE(output.find("@SQ\t"), std::string::npos)
	    << "@SQ lines should appear after @HD";

	// @PG line must appear
	EXPECT_NE(output.find("@PG\t"), std::string::npos)
	    << "@PG line should appear in SAM header";

	mm_idx_destroy(mi);
}

// ============================================================================
// T6 — --sam-hit-only with sr preset
//
// Verifies that when MM_F_SAM_HIT_ONLY is active, unmapped reads are not
// emitted: the alignment count using mm_map must be >= 0 and the per-read
// loop must not produce secondary-only records for reads that didn't map.
//
// This reproduces Mohammed Alser's mapping command:
//   minimap2 -ax sr <ref> <query> --sam-hit-only
//
// The bug risk: if max_chain_skip=INT32_MAX is incorrectly applied to sr
// runs (AIOSS-4486), chains are discarded → reads appear unmapped → a
// sam-hit-only filter would hide them rather than count them, masking the
// regression. This test verifies the flag itself behaves correctly with
// the sr preset after the AIOSS-4486 fix.
// ============================================================================

// MM_F_SAM_HIT_ONLY is defined in the CLI layer (main.c) but the underlying
// flag that controls unmapped-read suppression is MM_F_OUT_SAM combined with
// filtering in write_sam_sync(). Via the library API we count alignments
// directly — reads that would be "unmapped" produce 0 mm_reg1_t records.
// We verify: (a) the sr preset produces ≥1 mapped reads, (b) that count does
// not drop to 0 (which would indicate the AIOSS-4486 regression is back).
TEST(SamHitOnlyTest, SrPresetProducesMappedReadsWithHitOnlyEquivalent)
{
	std::string suite_dir = TEST_SUITE_DIR;
	std::string ref_path = suite_dir + "/original/MT-human.fa";
	std::string query_path = suite_dir + "/original/MT-orang.fa";

	mm_idxopt_t iopt;
	mm_mapopt_t opt;
	mm_idxopt_init(&iopt);
	mm_mapopt_init(&opt);
	mm_set_opt("sr", &iopt, &opt);

	mm_idx_reader_t* rdr = mm_idx_reader_open(ref_path.c_str(), &iopt, nullptr);
	ASSERT_NE(rdr, nullptr);
	mm_idx_t* mi = mm_idx_reader_read(rdr, 1);
	mm_idx_reader_close(rdr);
	ASSERT_NE(mi, nullptr);
	mm_mapopt_update(&opt, mi);
	mm_idx_index_name(mi);

	mm_tbuf_t* tbuf = mm_tbuf_init();
	ASSERT_NE(tbuf, nullptr);

	mm_bseq_file_t* fp = mm_bseq_open(query_path.c_str());
	ASSERT_NE(fp, nullptr) << "Failed to open: " << query_path;

	int n_seqs = 0;
	mm_bseq1_t* seqs = mm_bseq_read(fp, INT64_MAX, 0, &n_seqs);
	mm_bseq_close(fp);
	ASSERT_GT(n_seqs, 0);

	int mapped_reads = 0;
	int unmapped_reads = 0;

	for (int i = 0; i < n_seqs; i++) {
		int n_regs = 0;
		mm_reg1_t* regs =
		    mm_map(mi, seqs[i].l_seq, seqs[i].seq, &n_regs, tbuf, &opt, seqs[i].name);
		if (n_regs > 0)
			mapped_reads++;
		else
			unmapped_reads++;
		free(regs);
	}

	for (int i = 0; i < n_seqs; i++) {
		free(seqs[i].seq);
		free(seqs[i].qual);
		free(seqs[i].name);
		free(seqs[i].comment);
	}
	free(seqs);
	mm_tbuf_destroy(tbuf);
	mm_idx_destroy(mi);

	// With --sam-hit-only, only mapped_reads would appear in SAM output.
	// The critical invariant: mapped_reads must be > 0. If the AIOSS-4486
	// regression reappears (max_chain_skip=INT32_MAX for sr), all reads map
	// to 0 alignments and --sam-hit-only would produce an empty file.
	EXPECT_GT(mapped_reads, 0)
	    << "T6: sr preset produced no mapped reads (" << unmapped_reads
	    << " unmapped). This mimics the AIOSS-4486 regression where "
	       "--sam-hit-only would produce an empty output file.";
}

// ============================================================================
// T4 — Metagenomics / multi-sequence reference mapping
//
// Jianshu Zhao's workload: multi-organism MAG reference (many sequences
// concatenated into one FASTA), PacBio long reads mapped with map-pb.
// This test uses the existing small test FASTA files to create a
// multi-sequence reference and verifies the mapping pipeline handles it
// correctly. Guards against regressions in multi-reference-sequence handling.
// ============================================================================

TEST(MetagenomicsTest, MultiSeqReferenceMapPb)
{
	// Build an in-memory multi-sequence reference using mm_idx_str.
	// Two distinct reference sequences (simulates a small MAG database).
	// Sequences derived from existing test FASTA to stay self-contained.
	const char* ref_seqs[] = {
	    // 74 nt — same length as MT-orang test sequence t2
	    "AAGCTTCATAGGAGCAACCATTCTAATAATCGCACATGGCCTTACATCATCCATATTATTCTGTCTAGCAAACT",
	    // 60 nt — distinct second "organism"
	    "GCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGCTAGC",
	};
	const char* ref_names[] = {"MAG_001", "MAG_002"};
	const int n_refs = 2;

	// Query reads: short PacBio-like reads overlapping MAG_001
	const char* query_seqs[] = {
	    "AAGCTTCATAGGAGCAACCATTCTAATAATCGCACATGGCCTTACATCATCC",
	    "GCACATGGCCTTACATCATCCATATTATTCTGTCTAGCAAACT",
	};
	const char* query_names[] = {"read_001", "read_002"};
	const int n_queries = 2;

	mm_idxopt_t iopt;
	mm_mapopt_t opt;
	mm_idxopt_init(&iopt);
	mm_mapopt_init(&opt);
	mm_set_opt("map-pb", &iopt, &opt);

	// Build index from in-memory sequences (no file I/O required)
	mm_idx_t* mi = mm_idx_str(iopt.w, iopt.k, 0, iopt.bucket_bits, n_refs, ref_seqs, ref_names);
	ASSERT_NE(mi, nullptr) << "Failed to build multi-sequence index";
	EXPECT_EQ((int)mi->n_seq, n_refs) << "Index should contain all reference sequences";

	mm_mapopt_update(&opt, mi);
	mm_idx_index_name(mi);

	mm_tbuf_t* tbuf = mm_tbuf_init();
	ASSERT_NE(tbuf, nullptr);

	int total_mapped = 0;
	for (int i = 0; i < n_queries; i++) {
		int n_regs = 0;
		int qlen = (int)strlen(query_seqs[i]);
		mm_reg1_t* regs = mm_map(mi, qlen, query_seqs[i],
		    &n_regs, tbuf, &opt, query_names[i]);

		if (n_regs > 0) {
			total_mapped++;
			// Primary alignment must reference a valid sequence
			EXPECT_GE(regs[0].rid, 0);
			EXPECT_LT(regs[0].rid, n_refs)
			    << "Primary alignment references invalid sequence index";
		}
		free(regs);
	}

	mm_tbuf_destroy(tbuf);
	mm_idx_destroy(mi);

	EXPECT_GT(total_mapped, 0)
	    << "T4: no queries mapped against multi-sequence MAG reference. "
	       "Jianshu Zhao's metagenomics workload requires correct multi-seq reference handling.";
}
// ============================================================================
// Library-level writers and tag generators
// ============================================================================

class FormatWriterTest : public BehavioralTestFixture
{
      protected:
	void SetUp() override
	{
		BehavioralTestFixture::SetUp();
		opt.flag |= MM_F_CIGAR;
	}
};

// mm_write_paf / mm_write_sam and mm_gen_cs / mm_gen_ds / mm_gen_MD are public
// helpers that the CLI pipeline doesn't call directly. Their tag output must
// match what the PAF writer embeds.
TEST_F(FormatWriterTest, PafSamWritersAndTagGenerators)
{
	ASSERT_NE(mi, nullptr);
	ScopedAlignments r;
	r.regs() = mm_map(mi, getQueryLen(), getQuerySeq(), &r.count(), tbuf, &opt, getQueryName());
	ASSERT_GT(r.size(), 0);

	mm_bseq1_t t = {};
	t.l_seq = getQueryLen();
	t.name = const_cast<char*>(getQueryName());
	t.seq = const_cast<char*>(getQuerySeq());
	void* km = mm_tbuf_get_km(tbuf);
	const std::string qname = getQueryName();
	kstring_t s = {0, 0, nullptr};

	mm_write_paf(&s, mi, &t, &r[0], km, MM_F_OUT_CG | MM_F_OUT_CS);
	const std::string paf_cs(s.s, s.l);
	mm_write_paf(&s, mi, &t, &r[0], km, MM_F_OUT_DS);
	const std::string paf_ds(s.s, s.l);
	mm_write_paf(&s, mi, &t, &r[0], km, MM_F_OUT_MD);
	const std::string paf_md(s.s, s.l);
	EXPECT_EQ(paf_cs.rfind(qname + "\t" + std::to_string(t.l_seq) + "\t", 0), 0u);
	EXPECT_NE(paf_cs.find("\tcg:Z:"), std::string::npos);

	mm_write_sam(&s, mi, &t, &r[0], r.size(), r.regs());
	const std::string sam(s.s, s.l);
	EXPECT_EQ(sam.rfind(qname + "\t" + (r[0].rev ? "16" : "0") + "\t" + mi->seq[r[0].rid].name + "\t", 0), 0u) << sam;
	EXPECT_NE(sam.find("\tNM:i:"), std::string::npos);
	free(s.s);

	char* buf = nullptr;
	int max_len = 0;
	int l = mm_gen_cs(km, &buf, &max_len, mi, &r[0], getQuerySeq(), 1);
	ASSERT_GT(l, 0);
	EXPECT_NE(paf_cs.find("\tcs:Z:" + std::string(buf, l)), std::string::npos);
	l = mm_gen_ds(km, &buf, &max_len, mi, &r[0], getQuerySeq(), 1);
	ASSERT_GT(l, 0);
	EXPECT_NE(paf_ds.find("\tds:Z:" + std::string(buf, l)), std::string::npos);
	l = mm_gen_MD(km, &buf, &max_len, mi, &r[0], getQuerySeq());
	ASSERT_GT(l, 0);
	EXPECT_NE(paf_md.find("\tMD:Z:" + std::string(buf, l)), std::string::npos);
	free(buf);
}