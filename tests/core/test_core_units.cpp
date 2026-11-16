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

/*
 * Function-level tests for library entry points that the mapping tests only
 * reach indirectly: option validation, index annotations (ALT, BED, junction
 * jumps, splice scores), index dump/load, hit splitting, sdust, multi-file
 * read input, small utilities, and the per-context mapping + intermediate dump
 * path (mm_map_ctx with JSON / FlatBuffers dumps).
 */

#include "test_map_common.h"
#include "align_internal.h"
#include "core_ctx.h"
#include "hit_priv.h"
#include "index.h"
#include "misc.h"
#include "mm_log.h"
#include "mm_dump.h"
#include "sdust.h"
#include "cJSON.h"
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <ftw.h>
#include <functional>
#include <random>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace
{

// POSIX instead of <filesystem>: SLES 15's GCC 7 does not ship it.
int removeEntry(const char* path, const struct stat*, int, struct FTW*) { return remove(path); }

long fileSize(const std::string& fn)
{
	struct stat st;
	return stat(fn.c_str(), &st) == 0 ? (long)st.st_size : -1;
}

bool dirIsEmpty(const std::string& dir)
{
	DIR* d = opendir(dir.c_str());
	if (!d) return false;
	int n = 0;
	while (readdir(d)) ++n;
	closedir(d);
	return n == 2;
}

class TempDir
{
      public:
	TempDir()
	{
		std::string tmpl = ::testing::TempDir() + "mm2_units_XXXXXX";
		std::vector<char> buf(tmpl.begin(), tmpl.end());
		buf.push_back('\0');
		path_ = mkdtemp(buf.data()) ? buf.data() : "";
	}
	~TempDir()
	{
		if (!path_.empty()) nftw(path_.c_str(), removeEntry, 16, FTW_DEPTH | FTW_PHYS);
	}
	const std::string& path() const { return path_; }
	std::string write(const std::string& name, const std::string& content) const
	{
		std::string fn = path_ + "/" + name;
		std::ofstream(fn) << content;
		return fn;
	}

      private:
	std::string path_;
};

cJSON* readJson(const std::string& fn)
{
	std::ifstream in(fn);
	std::stringstream ss;
	ss << in.rdbuf();
	return cJSON_Parse(ss.str().c_str());
}

std::string randomDna(std::mt19937& rng, int n)
{
	std::string s(n, 'A');
	for (auto& c : s) c = "ACGT"[rng() & 3];
	return s;
}

// ============================================================================
// Option validation
// ============================================================================

struct OptCase {
	const char* name;
	std::function<void(mm_idxopt_t&, mm_mapopt_t&)> mutate;
	int expected;
};

TEST(OptionCheckTest, ReturnsDocumentedCodeForEachInvalidCombination)
{
	const OptCase cases[] = {
	    {"defaults", [](mm_idxopt_t&, mm_mapopt_t&) {}, 0},
	    {"best_n_zero_warns_only", [](mm_idxopt_t&, mm_mapopt_t& m) { m.best_n = 0; }, 0},
	    {"bw_gt_bw_long", [](mm_idxopt_t&, mm_mapopt_t& m) { m.bw = m.bw_long + 1; }, -8},
	    {"rmq_with_sr", [](mm_idxopt_t&, mm_mapopt_t& m) { m.flag |= MM_F_RMQ | MM_F_SR; }, -7},
	    {"split_prefix_with_cs", [](mm_idxopt_t&, mm_mapopt_t& m) { m.split_prefix = (char*)"p", m.flag |= MM_F_OUT_CS; }, -6},
	    {"k_zero", [](mm_idxopt_t& i, mm_mapopt_t&) { i.k = 0; }, -5},
	    {"k_too_large", [](mm_idxopt_t& i, mm_mapopt_t&) { i.k = 29; }, -5},
	    {"w_too_large", [](mm_idxopt_t& i, mm_mapopt_t&) { i.w = 256; }, -5},
	    {"best_n_negative", [](mm_idxopt_t&, mm_mapopt_t& m) { m.best_n = -1; }, -4},
	    {"pri_ratio_above_one", [](mm_idxopt_t&, mm_mapopt_t& m) { m.pri_ratio = 1.5f; }, -4},
	    {"for_and_rev_only", [](mm_idxopt_t&, mm_mapopt_t& m) { m.flag |= MM_F_FOR_ONLY | MM_F_REV_ONLY; }, -3},
	    {"gap_ext_zero", [](mm_idxopt_t&, mm_mapopt_t& m) { m.e = 0; }, -1},
	    {"dual_affine_not_concave", [](mm_idxopt_t&, mm_mapopt_t& m) { m.e2 = m.e + 1; }, -2},
	    {"gap_costs_overflow", [](mm_idxopt_t&, mm_mapopt_t& m) { m.q2 = 127 - m.q - m.e - m.e2 + 1; }, -1},
	    {"score_n_ge_mismatch", [](mm_idxopt_t&, mm_mapopt_t& m) { m.sc_ambi = m.b; }, -1},
	    {"zdrop_lt_zdrop_inv", [](mm_idxopt_t&, mm_mapopt_t& m) { m.zdrop = m.zdrop_inv - 1; }, -5},
	    {"no_2nd_with_all_chains", [](mm_idxopt_t&, mm_mapopt_t& m) { m.flag |= MM_F_NO_PRINT_2ND | MM_F_ALL_CHAINS; }, -5},
	    {"qstrand_with_sam", [](mm_idxopt_t&, mm_mapopt_t& m) { m.flag |= MM_F_QSTRAND | MM_F_OUT_SAM; }, -5},
	    {"qstrand_with_hpc", [](mm_idxopt_t& i, mm_mapopt_t& m) { m.flag |= MM_F_QSTRAND, i.flag |= MM_I_HPC; }, -5},
	};
	for (const OptCase& c : cases) {
		mm_idxopt_t io;
		mm_mapopt_t mo;
		mm_set_opt(0, &io, &mo);
		mm_set_opt("map-ont", &io, &mo);
		c.mutate(io, mo);
		EXPECT_EQ(mm_check_opt(&io, &mo), c.expected) << c.name;
	}
}

TEST(OptionCheckTest, MaxSpliceScoreBonusIsLargerOfHalfQ2AndQ2MinusQ)
{
	mm_mapopt_t mo;
	memset(&mo, 0, sizeof(mo));
	mo.q = 4, mo.q2 = 24;
	EXPECT_EQ(mm_max_spsc_bonus(&mo), 20);
	mo.q = 8, mo.q2 = 10;
	EXPECT_EQ(mm_max_spsc_bonus(&mo), 4);
}

// ============================================================================
// Index annotations and serialization
// ============================================================================

class IndexAnnotationTest : public ::testing::Test
{
      protected:
	void SetUp() override
	{
		std::mt19937 rng(7);
		seqs_ = {randomDna(rng, 400), randomDna(rng, 300)};
		seqs_[0][37] = 'N';
		const char* s[2] = {seqs_[0].c_str(), seqs_[1].c_str()};
		const char* names[2] = {"ctgA", "ctgB"};
		mi_ = mm_idx_str(10, 15, 0, 14, 2, s, names);
		ASSERT_NE(mi_, nullptr);
	}
	void TearDown() override { mm_idx_destroy(mi_); }

	mm_idx_t* mi_ = nullptr;
	std::vector<std::string> seqs_;
	TempDir dir_;
};

TEST_F(IndexAnnotationTest, NameLookupAndReverseComplementFetch)
{
	EXPECT_EQ(mm_idx_name2id(mi_, "ctgA"), 0);
	EXPECT_EQ(mm_idx_name2id(mi_, "ctgB"), 1);
	EXPECT_EQ(mm_idx_name2id(mi_, "chr1"), -1);

	std::vector<uint8_t> fwd(400), rev(400);
	ASSERT_EQ(mm_idx_getseq(mi_, 0, 0, 400, fwd.data()), 400);
	ASSERT_EQ(mm_idx_getseq2(mi_, 1, 0, 0, 400, rev.data()), 400);
	for (int i = 0; i < 400; i++) {
		const uint8_t c = fwd[399 - i];
		EXPECT_EQ(rev[i], c < 4 ? 3 - c : c) << i;
	}
	EXPECT_EQ(rev[399 - 37], 4) << "N stays N";
	EXPECT_EQ(mm_idx_getseq2(mi_, 1, 0, 390, 1000, rev.data()), 10) << "end is clamped";
	EXPECT_EQ(mm_idx_getseq2(mi_, 1, 2, 0, 10, rev.data()), -1);
	EXPECT_EQ(mm_idx_getseq2(mi_, 1, 0, 400, 410, rev.data()), -1);
}

TEST_F(IndexAnnotationTest, DumpLoadRoundTrip)
{
	FILE* fp = tmpfile();
	ASSERT_NE(fp, nullptr);
	mm_idx_dump(fp, mi_);
	rewind(fp);
	mm_idx_t* mi2 = mm_idx_load(fp);
	fclose(fp);
	ASSERT_NE(mi2, nullptr);
	EXPECT_EQ(mi2->k, mi_->k);
	EXPECT_EQ(mi2->w, mi_->w);
	ASSERT_EQ(mi2->n_seq, mi_->n_seq);
	for (uint32_t i = 0; i < mi_->n_seq; i++) {
		EXPECT_STREQ(mi2->seq[i].name, mi_->seq[i].name);
		ASSERT_EQ(mi2->seq[i].len, mi_->seq[i].len);
		std::vector<uint8_t> a(mi_->seq[i].len), b(mi_->seq[i].len);
		mm_idx_getseq(mi_, i, 0, a.size(), a.data());
		mm_idx_getseq(mi2, i, 0, b.size(), b.data());
		EXPECT_EQ(a, b) << mi_->seq[i].name;
	}
	mm_idx_stat(mi2);
	mm_idx_destroy(mi2);
}

TEST_F(IndexAnnotationTest, AltContigsMarkRegions)
{
	EXPECT_EQ(mm_idx_alt_read(mi_, dir_.write("alt.txt", "ctgB extra columns\nchrUnknown\n").c_str()), 1);
	EXPECT_EQ(mi_->n_alt, 1);
	EXPECT_EQ(mi_->seq[0].is_alt, 0u);
	EXPECT_EQ(mi_->seq[1].is_alt, 1u);
	EXPECT_EQ(mm_idx_alt_read(mi_, (dir_.path() + "/missing.txt").c_str()), -1);

	mm_reg1_t r[2];
	memset(r, 0, sizeof(r));
	r[0].rid = 0, r[1].rid = 1;
	mm_mark_alt(mi_, 2, r);
	EXPECT_EQ(r[0].is_alt, 0u);
	EXPECT_EQ(r[1].is_alt, 1u);
}

// BED12 transcript on ctgA (+): exons [100,150) and [250,300) -> intron [150,250).
// BED6 interval on ctgB (-): [50,120).
const char* kBed =
    "ctgA\t100\t300\ttx1\t1000\t+\t100\t300\t0\t2\t50,50,\t0,150,\n"
    "ctgB\t50\t120\tiv1\t5\t-\n"
    "chrUnknown\t10\t20\tx\t0\t+\n"
    "ctgA\t90\t80\tbad\t0\t+\n";

TEST_F(IndexAnnotationTest, BedJunctionsAnnotateIntronEnds)
{
	std::vector<uint8_t> s(400);
	EXPECT_EQ(mm_idx_bed_junc(mi_, 0, 0, 400, s.data()), -1) << "no BED loaded";
	ASSERT_EQ(mm_idx_bed_read(mi_, dir_.write("a.bed", kBed).c_str(), 1), 0);
	ASSERT_NE(mi_->I, nullptr);

	EXPECT_GE(mm_idx_bed_junc(mi_, 0, 100, 300, s.data()), 0);
	for (int i = 0; i < 200; i++) {
		const uint8_t want = i == 50 ? 1 : i == 149 ? 2 : 0;
		EXPECT_EQ(s[i], want) << i;
	}
	EXPECT_GE(mm_idx_bed_junc(mi_, 1, 0, 300, s.data()), 0);
	EXPECT_EQ(s[50], 8);
	EXPECT_EQ(s[119], 4);
	EXPECT_EQ(mm_idx_bed_junc(mi_, -1, 0, 10, s.data()), -1);
	EXPECT_EQ(mm_idx_bed_junc(mi_, 2, 0, 10, s.data()), -1);
}

TEST_F(IndexAnnotationTest, JunctionJumpsMergeAcrossReads)
{
	int32_t n = -1;
	EXPECT_EQ(mm_idx_jump_get(mi_, 0, 0, 400, &n), nullptr) << "no jumps loaded";
	EXPECT_EQ(n, 0);
	const std::string bed = dir_.write("j.bed", kBed);
	ASSERT_EQ(mm_idx_jjump_read(mi_, bed.c_str(), MM_JUNC_ANNO, -1), 0);
	const mm_idx_jjump1_t* j = mm_idx_jump_get(mi_, 0, 0, 400, &n);
	ASSERT_EQ(n, 2);
	EXPECT_EQ(j[0].off, 150);
	EXPECT_EQ(j[0].off2, 250);
	EXPECT_EQ(j[1].off, 250);
	EXPECT_EQ(j[1].off2, 150);
	EXPECT_EQ(j[0].cnt, 1);

	ASSERT_EQ(mm_idx_jjump_read(mi_, bed.c_str(), 0, -1), 0);
	j = mm_idx_jump_get(mi_, 0, 0, -1, &n);
	ASSERT_EQ(n, 2) << "identical junctions are merged";
	EXPECT_EQ(j[0].cnt, 2);
	EXPECT_EQ(j[0].flag, MM_JUNC_ANNO);

	mm_idx_jump_get(mi_, 0, 200, 260, &n);
	EXPECT_EQ(n, 1);
	EXPECT_EQ(mm_idx_jump_get(mi_, 5, 0, 10, &n), nullptr);
	EXPECT_EQ(mm_idx_jjump_read(mi_, (dir_.path() + "/missing.bed").c_str(), 0, -1), -1);
}

TEST_F(IndexAnnotationTest, JunctionJumpsHonourMinScore)
{
	ASSERT_EQ(mm_idx_jjump_read(mi_, dir_.write("j.bed", kBed).c_str(), 0, 10), 0);
	int32_t n = -1;
	mm_idx_jump_get(mi_, 0, 0, 400, &n);
	EXPECT_EQ(n, 2) << "score 1000 passes";
	mm_idx_jump_get(mi_, 1, 0, 300, &n);
	EXPECT_EQ(n, 0) << "score 5 is filtered";
}

TEST_F(IndexAnnotationTest, SpliceScoresAreClampedAndStrandSpecific)
{
	const std::string fn = dir_.write("sc.tsv",
	    "ctgA\t100\t+\tD\t5\n"
	    "ctgA\t200\t+\tA\t-3\n"
	    "ctgA\t150\t-\tD\t70\n"
	    "ctgA\t0\t+\tD\t5\n"
	    "ctgA\t120\t+\tX\t5\n"
	    "chrUnknown\t10\t+\tD\t5\n"
	    "ctgA\t30\t+\n");
	std::vector<uint8_t> sc(400);
	EXPECT_EQ(mm_idx_spsc_get(mi_, 0, 0, 400, 0, sc.data()), -1) << "no scores loaded";
	ASSERT_EQ(mm_idx_spsc_read(mi_, fn.c_str(), 10), 0);
	ASSERT_EQ(mm_idx_spsc_get(mi_, 0, 50, 250, 0, sc.data()), 200);
	for (int i = 0; i < 200; i++) {
		const int pos = 50 + i;
		const int want = pos == 100 ? (5 + KSW_SPSC_OFFSET) << 1 : pos == 200 ? (-3 + KSW_SPSC_OFFSET) << 1 | 1 : 0xff;
		EXPECT_EQ(sc[i], want) << pos;
	}
	ASSERT_EQ(mm_idx_spsc_get(mi_, 0, 140, 1000, 1, sc.data()), 260) << "end clamps to contig length";
	EXPECT_EQ(sc[10], (10 + KSW_SPSC_OFFSET) << 1) << "70 is clamped to max_sc";
	EXPECT_EQ(mm_idx_spsc_get(mi_, 9, 0, 10, 0, sc.data()), -1);
	EXPECT_EQ(mm_idx_spsc_read(mi_, (dir_.path() + "/missing.tsv").c_str(), 10), -1);
}

// ============================================================================
// Hits, low-complexity masking, multi-file input, utilities
// ============================================================================

TEST(HitSplitTest, SplitRegionPartitionsAnchors)
{
	const int32_t q_span = 15;
	std::vector<mm128_t> a(6);
	for (int i = 0; i < 6; i++) {
		a[i].x = (uint64_t)0 << 32 | (uint32_t)(1000 + i * 10);
		a[i].y = (uint64_t)q_span << 32 | (uint32_t)(100 + i * 10);
	}
	mm_reg1_t r, r2;
	memset(&r, 0, sizeof(r));
	r.as = 0, r.cnt = 6, r.score = 60, r.id = 0, r.parent = 0;
	memset(&r2, 0, sizeof(r2));
	mm_split_reg(&r, &r2, 0, 500, a.data(), 0);
	mm_split_reg(&r, &r2, 6, 500, a.data(), 0);
	EXPECT_EQ(r.cnt, 6) << "out-of-range split is a no-op";

	mm_split_reg(&r, &r2, 2, 500, a.data(), 0);
	EXPECT_EQ(r.cnt, 2);
	EXPECT_EQ(r2.cnt, 4);
	EXPECT_EQ(r2.as, 2);
	EXPECT_EQ(r2.score, 40);
	EXPECT_EQ(r.score, 20);
	EXPECT_EQ(r2.id, -1);
	EXPECT_EQ(r2.parent, MM_PARENT_TMP_PRI);
	EXPECT_EQ(r.split, 1u);
	EXPECT_EQ(r2.split, 2u);
	EXPECT_EQ(r.qs, 100 + 1 - q_span);
	EXPECT_EQ(r.qe, 111);
	EXPECT_EQ(r2.qs, 120 + 1 - q_span);
	EXPECT_EQ(r2.qe, 151);
	EXPECT_EQ(r2.re, 1051);

	r.rev = 0;
	for (auto& x : a) x.x |= 1ULL << 63;
	mm_reg1_t r3;
	r.as = 0, r.cnt = 6;
	mm_split_reg(&r, &r3, 3, 500, a.data(), 0);
	EXPECT_EQ(r3.rev, 1u);
	EXPECT_EQ(r3.qs, 500 - 151) << "reverse-strand query coordinates are flipped";
}

TEST(SdustTest, MasksTandemRepeat)
{
	std::mt19937 rng(3);
	std::string s = randomDna(rng, 200);
	for (int i = 0; i < 50; i++) s += "AC";
	s += randomDna(rng, 200);
	int n = 0;
	uint64_t* r = sdust(0, (const uint8_t*)s.data(), (int)s.size(), 20, 64, &n);
	ASSERT_GE(n, 1);
	bool covers = false;
	for (int i = 0; i < n; i++) {
		const int st = (int)(r[i] >> 32), en = (int)r[i];
		EXPECT_LT(st, en);
		covers |= st <= 210 && en >= 290;
	}
	EXPECT_TRUE(covers);
	free(r);
}

TEST(BseqFragTest, InterleavesFilesAndStopsAtShortestFile)
{
	TempDir dir;
	const std::string f1 = dir.write("r1.fq", "@p1/1\nACGT\n+\nIIII\n@p2/1\nGGCC\n+\nJJJJ\n");
	const std::string f2 = dir.write("r2.fq", "@p1/2\nTTTT\n+\nKKKK\n@p2/2\nAAAA\n+\nLLLL\n@p3/2\nCC\n+\nMM\n");
	mm_bseq_file_t* fp[2] = {mm_bseq_open(f1.c_str()), mm_bseq_open(f2.c_str())};
	ASSERT_NE(fp[0], nullptr);
	ASSERT_NE(fp[1], nullptr);
	int n = 0;
	mm_bseq1_t* s = mm_bseq_read_frag(2, fp, INT64_MAX, 1, &n);
	ASSERT_EQ(n, 4);
	const char* names[] = {"p1/1", "p1/2", "p2/1", "p2/2"};
	const char* bases[] = {"ACGT", "TTTT", "GGCC", "AAAA"};
	for (int i = 0; i < n; i++) {
		EXPECT_STREQ(s[i].name, names[i]);
		EXPECT_STREQ(s[i].seq, bases[i]);
		EXPECT_NE(s[i].qual, nullptr);
		free(s[i].name), free(s[i].seq), free(s[i].qual), free(s[i].comment);
	}
	free(s);
	EXPECT_EQ(mm_bseq_read_frag(0, fp, INT64_MAX, 1, &n), nullptr);
	EXPECT_EQ(n, 0);
	mm_bseq_close(fp[0]);
	mm_bseq_close(fp[1]);
}

TEST(MiscUtilTest, VersionAndResourceCounters)
{
	const mm_version_t* v = mm_version_info();
	ASSERT_NE(v, nullptr);
	ASSERT_NE(v->full, nullptr);
	EXPECT_EQ(std::string(mm_version()).rfind(std::to_string(v->major) + "." + std::to_string(v->minor), 0), 0u);
	EXPECT_GE(cputime(), 0.0);
	EXPECT_GT(peakrss(), 0L);
}

TEST(MiscUtilTest, CheckedFileIoRoundTrip)
{
	FILE* fp = tmpfile();
	ASSERT_NE(fp, nullptr);
	const uint32_t out[4] = {1, 2, 3, 0xdeadbeef};
	mm_err_fwrite(out, sizeof(uint32_t), 4, fp);
	rewind(fp);
	uint32_t in[4] = {0, 0, 0, 0};
	mm_err_fread(in, sizeof(uint32_t), 4, fp);
	fclose(fp);
	EXPECT_EQ(memcmp(in, out, sizeof(out)), 0);
}

TEST(MiscUtilTest, LogFormatDoesNotTruncateLongMessages)
{
	EXPECT_STREQ(mm_log_format("%s=%d", "k", 15), "k=15");
	const std::string body(2000, 'x');
	const std::string got = mm_log_format("[%s] %s %d", "tag", body.c_str(), 42);
	EXPECT_EQ(got, "[tag] " + body + " 42") << "messages over the 512-byte stack buffer must not be cut";
}

TEST(KallocRelocateTest, MovesDataAndFreesSource)
{
	void* km = km_init();
	EXPECT_EQ(krelocate(NULL, (void*)&km, 8), (void*)&km) << "no pool: pointer is returned unchanged";
	EXPECT_EQ(krelocate(km, NULL, 8), nullptr);
	char* p = (char*)kmalloc(km, 64);
	for (int i = 0; i < 64; i++) p[i] = (char)i;
	km_stat_t before;
	km_stat(km, &before);
	char* q = (char*)krelocate(km, p, 64);
	ASSERT_NE(q, nullptr);
	for (int i = 0; i < 64; i++) EXPECT_EQ(q[i], (char)i);
	km_stat_print(km);
	kfree(km, q);
	km_destroy(km);
}

// ============================================================================
// Per-context mapping and intermediate dumps
// ============================================================================

class MapCtxDumpTest : public BehavioralTestFixture
{
      protected:
	void SetUp() override
	{
		BehavioralTestFixture::SetUp();
		opt.flag |= MM_F_CIGAR;
		ASSERT_NE(mi, nullptr);
		ASSERT_GT(n_query_seqs, 0);
		log_ = mm_logger_create(0, NULL);
		mapctx_ = mm_mapctx_create(log_, &opt, 1);
		ASSERT_NE(mapctx_, nullptr);
	}
	void TearDown() override
	{
		if (mapctx_) {
			mm_dump_cleanup(mapctx_->core_ctx);
			mm_mapctx_destroy(mapctx_);
		}
		if (log_) mm_logger_destroy(log_);
		BehavioralTestFixture::TearDown();
	}

	// Maps the first query through mm_map_ctx and checks it matches mm_map.
	int mapAndCompare()
	{
		const mm_bseq1_t& q = getQuerySeq(0);
		int n_ref = 0, n_ctx = 0;
		mm_reg1_t* ref = mm_map(mi, q.l_seq, q.seq, &n_ref, tbuf, &opt, q.name);
		mm_reg1_t* got = mm_map_ctx(mi, q.l_seq, q.seq, &n_ctx, tbuf, &opt, q.name, mapctx_, 0);
		EXPECT_EQ(n_ctx, n_ref);
		for (int i = 0; i < std::min(n_ref, n_ctx); i++) {
			EXPECT_EQ(got[i].rid, ref[i].rid) << i;
			EXPECT_EQ(got[i].rs, ref[i].rs) << i;
			EXPECT_EQ(got[i].re, ref[i].re) << i;
			EXPECT_EQ(got[i].qs, ref[i].qs) << i;
			EXPECT_EQ(got[i].qe, ref[i].qe) << i;
			if (got[i].p && ref[i].p) EXPECT_EQ(got[i].p->dp_score, ref[i].p->dp_score) << i;
		}
		for (int i = 0; i < n_ref; i++) free(ref[i].p);
		for (int i = 0; i < n_ctx; i++) free(got[i].p);
		free(ref);
		free(got);
		return n_ctx;
	}

	mm_logger_t* log_ = nullptr;
	mm_mapctx_t* mapctx_ = nullptr;
	TempDir dir_;
};

TEST_F(MapCtxDumpTest, JsonDumpRecordsEveryStage)
{
	mm_core_ctx_set_dump(mapctx_->core_ctx, MM_DUMP_JSON, dir_.path().c_str());
	ASSERT_EQ(mm_dump_init(mapctx_->core_ctx), 0);
	const int n = mapAndCompare();
	ASSERT_GT(n, 0);

	const std::string name = getQuerySeq(0).name;
	cJSON* seeds = readJson(dir_.path() + "/seeds/" + name + ".json");
	cJSON* chains = readJson(dir_.path() + "/chains/" + name + ".json");
	ASSERT_NE(seeds, nullptr);
	ASSERT_NE(chains, nullptr);
	EXPECT_STREQ(cJSON_GetObjectItem(seeds, "name")->valuestring, name.c_str());
	EXPECT_GT(cJSON_GetArraySize(cJSON_GetObjectItem(seeds, "seeds")), 0);
	EXPECT_EQ(cJSON_GetObjectItem(cJSON_GetObjectItem(seeds, "index_params"), "k")->valueint, mi->k);
	EXPECT_GT(cJSON_GetArraySize(cJSON_GetObjectItem(chains, "chains")), 0);
	cJSON_Delete(seeds);
	cJSON_Delete(chains);
	cJSON* mapped = readJson(dir_.path() + "/alignments/" + name + ".json");
	ASSERT_NE(mapped, nullptr);
	EXPECT_EQ(cJSON_GetObjectItem(mapped, "n_alignments")->valueint, n);
	cJSON_Delete(mapped);

	mm_reg1_t r;
	memset(&r, 0, sizeof(r));
	r.rid = 0, r.qs = 1, r.qe = 11, r.rs = 5, r.re = 15;
	const uint32_t cigar[1] = {10u << 4 | MM_CIGAR_MATCH};
	mm_append_cigar(&r, 1, cigar);
	r.p->dp_score = 9;
	mm_reg1_t* regs[2] = {&r, NULL};
	const int n_regs[2] = {1, 0};
	ASSERT_EQ(mm_dump_alignments(mapctx_->core_ctx, "q/with:odd*chars", 2, 20, n_regs, regs, mi), 0);
	cJSON* aln = readJson(dir_.path() + "/alignments/q_with_odd_chars.json");
	ASSERT_NE(aln, nullptr);
	EXPECT_EQ(cJSON_GetObjectItem(aln, "n_alignments")->valueint, 1);
	cJSON* a0 = cJSON_GetArrayItem(cJSON_GetObjectItem(aln, "alignments"), 0);
	EXPECT_STREQ(cJSON_GetObjectItem(a0, "cigar")->valuestring, "10M");
	EXPECT_EQ(cJSON_GetObjectItem(a0, "dp_score")->valueint, 9);
	EXPECT_STREQ(cJSON_GetObjectItem(a0, "rname")->valuestring, mi->seq[0].name);
	cJSON_Delete(aln);
	free(r.p);
}

TEST_F(MapCtxDumpTest, FlatbufDumpWritesOneFilePerQuery)
{
	mm_core_ctx_set_dump(mapctx_->core_ctx, MM_DUMP_FLATBUF, dir_.path().c_str());
	mapctx_->core_ctx->dump_cfg.dump_chained_seeds = 1;
	ASSERT_EQ(mm_dump_init(mapctx_->core_ctx), 0);
	ASSERT_GT(mapAndCompare(), 0);
	const std::string fn = dir_.path() + "/" + getQuerySeq(0).name + ".bin";
	EXPECT_GT(fileSize(fn), 0) << fn;
}

TEST_F(MapCtxDumpTest, DisabledDumpWritesNothing)
{
	mm_core_ctx_set_dump(mapctx_->core_ctx, MM_DUMP_JSON, "");
	EXPECT_EQ(mapctx_->core_ctx->dump_cfg.enabled, 0);
	mm_core_ctx_set_dump(mapctx_->core_ctx, MM_DUMP_NONE, NULL);
	EXPECT_EQ(mm_dump_init(mapctx_->core_ctx), 0);
	ASSERT_GT(mapAndCompare(), 0);
	EXPECT_TRUE(dirIsEmpty(dir_.path()));
}

TEST(DumpTimerTest, WritesTimerSummary)
{
	TempDir dir;
	mm_timer_stats_t ts;
	memset(&ts, 0, sizeof(ts));
	ts.seed_sum = 1.0, ts.chain_sum = 2.0, ts.align_sum = 3.0;
	ts.batch_count = 2, ts.query_count = 6;
	EXPECT_EQ(mm_dump_write_timer_json(NULL, &ts, 1, 1, 1, 1), 0);
	ASSERT_EQ(mm_dump_write_timer_json(dir.path().c_str(), &ts, 4.0, 6.0, 0.5, 2), 0);
	cJSON* j = readJson(dir.path() + "/stats/timer_summary.json");
	ASSERT_NE(j, nullptr);
	EXPECT_EQ(cJSON_GetObjectItem(j, "n_threads")->valueint, 2);
	EXPECT_DOUBLE_EQ(cJSON_GetObjectItem(j, "wall_time_sec")->valuedouble, 4.0);
	EXPECT_STREQ(cJSON_GetObjectItem(j, "batch_count")->valuestring, "2");
	cJSON_Delete(j);
}

} // namespace
