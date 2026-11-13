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
 * GPU KSW2 kernel parity tests.
 *
 * Drives the GPU batch API (ksw_extd2_gpu_batch_*) directly and compares every
 * ksw_extz_t field and the CIGAR against the CPU SSE kernels, for the three
 * task shapes the GPU align accumulator issues (left extension, gap fill,
 * right extension) under each scoring mode (dual affine, affine, splice,
 * transition scoring). Randomised sequences sweep lengths around the 64-lane
 * wavefront chunk boundary, divergence levels that trigger z-drop, and narrow
 * and wide bands, all packed into one mixed-size batch.
 */

#include "test_gpu_common.h"
#include "align_internal.h"
#include "gpu/ksw2_gpu_batch.h"
#include "gpu/align_batch_priv.h"
#include "test_ksw_reference.h"
#include <atomic>
#include <random>
#include <sstream>
#include <thread>

void mm_process_left_ext_result(align_state_t* st, align_task_t* t);
void mm_process_right_ext_result(int qlen, align_state_t* st, align_task_t* t);

namespace
{

struct ScoringMode {
	const char* name;
	const char* preset;
	bool affine;
};

struct TaskKind {
	const char* name;
	int flag;
	bool end_bonus;
	bool long_band;
};

const TaskKind kTaskKinds[] = {
    {"left_ext", KSW_EZ_EXTZ_ONLY | KSW_EZ_RIGHT | KSW_EZ_REV_CIGAR, true, false},
    {"gap_fill", KSW_EZ_APPROX_MAX, false, true},
    {"right_ext", KSW_EZ_EXTZ_ONLY, true, false},
};

const ScoringMode kModes[] = {
    {"extd2_map_ont", "map-ont", false},
    {"extz2_affine", "map-ont", true},
    {"generic_sc_map_iclr", "map-iclr", false},
    {"exts2_splice", "splice", false},
};

struct Task {
	std::vector<uint8_t> q, t, junc;
	int w, zdrop, end_bonus, flag;
	std::string label;
};

class KswParity
{
      public:
	KswParity(const ScoringMode& mode, const TaskKind& kind, uint32_t seed) : mode_(mode), kind_(kind), rng_(seed)
	{
		mm_idxopt_t io;
		mm_set_opt(0, &io, &opt_);
		mm_set_opt(mode.preset, &io, &opt_);
		if (mode.affine) opt_.q2 = opt_.q, opt_.e2 = opt_.e;
		splice_ = !!(opt_.flag & MM_F_SPLICE);
		ksw_gen_ts_mat(5, mat_, opt_.a, opt_.b, opt_.transition, opt_.sc_ambi);
		extra_flag_ = 0;
		if (splice_) extra_flag_ |= KSW_EZ_SPLICE_FOR | KSW_EZ_SPLICE_CMPLX | KSW_EZ_SPLICE_FLANK;
		if (opt_.transition != 0 && opt_.b != opt_.transition) extra_flag_ |= KSW_EZ_GENERIC_SC;
	}

	// stress: narrow band, z-drop 50, 40% divergence; skips production combos and 2500 (slow under coverage).
	std::vector<Task> makeTasks(bool stress)
	{
		static const int lengths[] = {1, 2, 17, 63, 64, 65, 127, 128, 129, 300, 1000, 2500};
		const std::vector<double> divergence = stress ? std::vector<double>{0.0, 0.03, 0.12, 0.4} : std::vector<double>{0.0, 0.03, 0.12};
		const int bw = splice_ ? -1 : (int)((kind_.long_band ? opt_.bw_long : opt_.bw) * 1.5 + 1.);
		const std::vector<int> zdrops = stress ? std::vector<int>{opt_.zdrop, 50} : std::vector<int>{opt_.zdrop};
		const std::vector<int> bands = stress && !splice_ ? std::vector<int>{bw, 7} : std::vector<int>{bw};
		std::vector<Task> tasks;
		for (int len : lengths) {
			if (stress && len > 1000) continue;
			for (double div : divergence) {
				for (int zdrop : zdrops) {
					for (int w : bands) {
						if (stress && div < 0.4 && zdrop == opt_.zdrop && w == bw) continue;
						Task t = makeTask(len, div);
						t.w = w, t.zdrop = zdrop;
						t.end_bonus = kind_.end_bonus ? opt_.end_bonus : -1;
						t.flag = extra_flag_ | kind_.flag;
						std::ostringstream os;
						os << mode_.name << "/" << kind_.name << " qlen=" << t.q.size() << " tlen=" << t.t.size()
						   << " div=" << div << " zdrop=" << zdrop << " w=" << w;
						t.label = os.str();
						tasks.push_back(std::move(t));
					}
				}
			}
		}
		return tasks;
	}

	ksw_extz_t runCpu(const Task& t) const
	{
		ksw_extz_t ez;
		memset(&ez, 0, sizeof(ez));
		const int ql = (int)t.q.size(), tl = (int)t.t.size();
		if (splice_)
			ksw_exts2_sse(0, ql, t.q.data(), tl, t.t.data(), 5, mat_, opt_.q, opt_.e, opt_.q2, opt_.noncan,
			    t.zdrop, t.end_bonus, opt_.junc_bonus, opt_.junc_pen, t.flag, t.junc.data(), &ez);
		else if (opt_.q == opt_.q2 && opt_.e == opt_.e2)
			ksw_extz2_sse(0, ql, t.q.data(), tl, t.t.data(), 5, mat_, opt_.q, opt_.e, t.w, t.zdrop,
			    t.end_bonus, t.flag, &ez);
		else
			ksw_extd2_sse(0, ql, t.q.data(), tl, t.t.data(), 5, mat_, opt_.q, opt_.e, opt_.q2, opt_.e2, t.w,
			    t.zdrop, t.end_bonus, t.flag, &ez);
		return ez;
	}

	// tasks_per_flush <= 0 packs every task into a single flush.
	std::vector<ksw_extz_t> runGpu(const std::vector<Task>& tasks, int tasks_per_flush) const
	{
		gpu_batch_t* b = makeBatch((int)tasks.size() + 1);
		EXPECT_NE(b, nullptr);
		std::vector<ksw_extz_t> ez(tasks.size());
		memset(ez.data(), 0, ez.size() * sizeof(ksw_extz_t));
		if (!b) return ez;
		std::vector<std::vector<uint8_t>> rev_q(tasks.size());
		int pending = 0;
		for (size_t i = 0; i < tasks.size(); i++) {
			EXPECT_GE(add(b, tasks[i], rev_q[i], &ez[i]), 0) << tasks[i].label;
			if (tasks_per_flush > 0 && ++pending == tasks_per_flush) {
				EXPECT_GE(ksw_extd2_gpu_batch_flush(b), 0);
				pending = 0;
			}
		}
		EXPECT_GE(ksw_extd2_gpu_batch_flush(b), 0);
		ksw_extd2_gpu_batch_destroy(b);
		return ez;
	}

	gpu_batch_t* makeBatch(int max_align, size_t avail_mem = size_t(1) << 31) const
	{
		return ksw_extd2_gpu_batch_init(avail_mem, max_align, opt_.q, opt_.e, opt_.q2, opt_.e2, opt_.bw,
		    opt_.zdrop, opt_.a, opt_.b, opt_.transition, opt_.sc_ambi, splice_, opt_.noncan, opt_.junc_bonus,
		    opt_.junc_pen, NULL, NULL);
	}

	// rev_q receives the reversed query and must outlive the next flush.
	int add(gpu_batch_t* b, const Task& t, std::vector<uint8_t>& rev_q, ksw_extz_t* ez) const
	{
		// The GPU kernels take the query reversed relative to the SSE kernels.
		rev_q.assign(t.q.rbegin(), t.q.rend());
		return ksw_extd2_gpu_batch_add(b, (int)t.q.size(), rev_q.data(), (int)t.t.size(), t.t.data(),
		    splice_ ? t.junc.data() : NULL, t.w, t.end_bonus, t.zdrop, t.flag, ez);
	}

	const char* name() const { return mode_.name; }
	const mm_mapopt_t& opt() const { return opt_; }

      private:
	std::vector<uint8_t> randomSeq(int n)
	{
		std::vector<uint8_t> s(n);
		for (auto& c : s) c = (uint8_t)(rng_() & 3);
		return s;
	}

	std::vector<uint8_t> mutate(const std::vector<uint8_t>& s, double div)
	{
		std::uniform_real_distribution<double> u(0., 1.);
		std::vector<uint8_t> out;
		out.reserve(s.size() + 8);
		for (uint8_t c : s) {
			double x = u(rng_);
			if (x < div * 0.6)
				out.push_back((uint8_t)((c + 1 + rng_() % 3) & 3));
			else if (x < div * 0.8)
				continue;
			else if (x < div) {
				out.push_back(c);
				out.push_back((uint8_t)(rng_() & 3));
			} else if (x < div + 0.002)
				out.push_back(4);
			else
				out.push_back(c);
		}
		if (out.empty()) out.push_back(s.empty() ? 0 : s[0]);
		return out;
	}

	Task makeTask(int len, double div)
	{
		Task t;
		if (splice_) {
			const int e1 = len / 2 + 1, e2 = len - len / 2 + 1, intron = 80 + (int)(rng_() % 400);
			std::vector<uint8_t> exon1 = randomSeq(e1), exon2 = randomSeq(e2), mid = randomSeq(intron);
			mid[0] = 2, mid[1] = 3, mid[intron - 2] = 0, mid[intron - 1] = 2; // GT ... AG
			t.t = exon1;
			t.t.insert(t.t.end(), mid.begin(), mid.end());
			t.t.insert(t.t.end(), exon2.begin(), exon2.end());
			std::vector<uint8_t> tx = exon1;
			tx.insert(tx.end(), exon2.begin(), exon2.end());
			t.q = mutate(tx, div);
		} else {
			// Extensions run past the query end on the target side; gap fills are near-diagonal.
			const int extra = kind_.end_bonus ? len / 4 + 16 : len / 20;
			t.t = randomSeq(len + extra);
			std::vector<uint8_t> core(t.t.begin(), t.t.begin() + len);
			t.q = mutate(core, div);
		}
		t.junc.assign(t.t.size(), 0);
		return t;
	}

	ScoringMode mode_;
	TaskKind kind_;
	std::mt19937 rng_;
	mm_mapopt_t opt_;
	int8_t mat_[25];
	int extra_flag_;
	bool splice_;
};

// Returns a description of the first difference, or "" when identical.
std::string diffExtz(const ksw_extz_t& c, const ksw_extz_t& g)
{
	std::ostringstream os;
#define KSW_CMP(f) \
	if (c.f != g.f) os << #f << " cpu=" << c.f << " gpu=" << g.f << "; ";
	KSW_CMP(score)
	KSW_CMP(max)
	KSW_CMP(max_q)
	KSW_CMP(max_t)
	KSW_CMP(mqe)
	KSW_CMP(mqe_t)
	KSW_CMP(mte)
	KSW_CMP(mte_q)
	KSW_CMP(zdropped)
	KSW_CMP(reach_end)
	KSW_CMP(n_cigar)
#undef KSW_CMP
	if (os.tellp() == 0 && c.n_cigar > 0 && memcmp(c.cigar, g.cigar, c.n_cigar * sizeof(uint32_t)) != 0)
		os << "cigar differs";
	return os.str();
}

class GpuKswParityTest : public ::testing::TestWithParam<std::tuple<int, int>>
{
      protected:
	void runSweep(bool stress)
	{
		const ScoringMode& mode = kModes[std::get<0>(GetParam())];
		const TaskKind& kind = kTaskKinds[std::get<1>(GetParam())];
		// MM_PARITY_SEED lets the same sweep run as a fuzzer with fresh sequences.
		const char* env_seed = getenv("MM_PARITY_SEED");
		const uint32_t base_seed = env_seed ? (uint32_t)strtoul(env_seed, NULL, 10) : 1234u;
		KswParity p(mode, kind, base_seed + std::get<0>(GetParam()) * 31u + std::get<1>(GetParam()));
		std::vector<Task> tasks = p.makeTasks(stress);

		std::vector<ksw_extz_t> cpu(tasks.size());
		for (size_t i = 0; i < tasks.size(); i++) cpu[i] = p.runCpu(tasks[i]);

		// The production grid also checks single-task flushes; the stress grid reuses the same kernels.
		for (int per_flush : stress ? std::vector<int>{0} : std::vector<int>{0, 1}) {
			std::vector<ksw_extz_t> gpu = p.runGpu(tasks, per_flush);
			int n_diff = 0;
			for (size_t i = 0; i < tasks.size(); i++) {
				std::string d = diffExtz(cpu[i], gpu[i]);
				if (!d.empty() && ++n_diff <= 10)
					ADD_FAILURE() << (per_flush ? "[single] " : "[batched] ") << tasks[i].label << ": " << d;
				free(gpu[i].cigar);
			}
			EXPECT_EQ(n_diff, 0) << (per_flush ? "single-task flushes" : "one mixed batch") << ": " << n_diff
					     << "/" << tasks.size() << " tasks differ";
		}
		for (auto& ez : cpu) free(ez.cigar);
	}
};

// Production scoring presets, bandwidths and z-drop: GPU must be bit-identical to SSE.
TEST_P(GpuKswParityTest, MatchesSseKernels)
{
	runSweep(false);
}

// Narrow band, aggressive z-drop and 40% divergence: exercises the out-of-band
// substitution scores, the row-max tie-break and z-drop on the final row.
TEST_P(GpuKswParityTest, StressMatchesSseKernels)
{
	runSweep(true);
}

INSTANTIATE_TEST_SUITE_P(AllModes, GpuKswParityTest,
    ::testing::Combine(::testing::Range(0, (int)(sizeof(kModes) / sizeof(kModes[0]))),
	::testing::Range(0, (int)(sizeof(kTaskKinds) / sizeof(kTaskKinds[0])))),
    [](const ::testing::TestParamInfo<std::tuple<int, int>>& info) {
	    return std::string(kModes[std::get<0>(info.param)].name) + "_" + kTaskKinds[std::get<1>(info.param)].name;
    });

// A failed flush (MM_GPU_SIMULATE_OOM) must report -1, drop the queued tasks and
// leave the batch reusable: the retried flush must still match the SSE kernels.
TEST(GpuKswFaultInjection, FailedFlushLeavesBatchReusable)
{
	KswParity p(kModes[0], kTaskKinds[1], 77u);
	std::vector<Task> tasks = p.makeTasks(false);
	gpu_batch_t* b = p.makeBatch((int)tasks.size() + 1);
	ASSERT_NE(b, nullptr);
	std::vector<std::vector<uint8_t>> rev_q(tasks.size());
	std::vector<ksw_extz_t> ez(tasks.size());

	memset(ez.data(), 0, ez.size() * sizeof(ksw_extz_t));
	for (size_t i = 0; i < tasks.size(); i++) ASSERT_GE(p.add(b, tasks[i], rev_q[i], &ez[i]), 0);
	setenv("MM_GPU_SIMULATE_OOM", "1", 1);
	const int failed = ksw_extd2_gpu_batch_flush(b);
	unsetenv("MM_GPU_SIMULATE_OOM");
	EXPECT_EQ(failed, -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_flush(b), 0) << "failed flush must drop its queued tasks";

	memset(ez.data(), 0, ez.size() * sizeof(ksw_extz_t));
	for (size_t i = 0; i < tasks.size(); i++) ASSERT_GE(p.add(b, tasks[i], rev_q[i], &ez[i]), 0);
	EXPECT_EQ(ksw_extd2_gpu_batch_flush(b), (int)tasks.size());
	for (size_t i = 0; i < tasks.size(); i++) {
		ksw_extz_t cpu = p.runCpu(tasks[i]);
		EXPECT_EQ(diffExtz(cpu, ez[i]), "") << tasks[i].label;
		free(cpu.cigar);
		free(ez[i].cigar);
	}
	ksw_extd2_gpu_batch_destroy(b);
}

struct ExecRoute {
	const char* name;
	int offload_mcells;
	size_t avail_mem;
	bool simulate_oom;
};

const ExecRoute kExecRoutes[] = {
    {"gpu", 0, size_t(1) << 31, false},
    {"cpu_offload", 1, size_t(1) << 31, false},
    {"over_vram_budget", 0, size_t(1) << 20, false},
    {"failed_flush", 0, size_t(1) << 31, true},
};

class GpuAlignBatchExecuteTest : public ::testing::TestWithParam<ExecRoute>
{
};

// Every routing decision in align_batch_execute must produce the SSE result.
TEST_P(GpuAlignBatchExecuteTest, MatchesSseKernels)
{
	const ExecRoute& route = GetParam();
	KswParity p(kModes[0], kTaskKinds[1], 91u);
	std::vector<Task> tasks = p.makeTasks(false);
	const int n = (int)tasks.size();
	gpu_batch_t* gb = p.makeBatch(n + 1, route.avail_mem);
	ASSERT_NE(gb, nullptr);
	align_batch_t* ab = align_batch_init(NULL, n);
	std::vector<std::vector<uint8_t>> rev_q(n);
	for (int i = 0; i < n; i++) {
		align_task_t* t = &ab->tasks[ab->n_tasks++];
		rev_q[i].assign(tasks[i].q.rbegin(), tasks[i].q.rend());
		t->qlen = (int)tasks[i].q.size(), t->qseq = rev_q[i].data();
		t->tlen = (int)tasks[i].t.size(), t->tseq = tasks[i].t.data();
		t->w = tasks[i].w, t->end_bonus = tasks[i].end_bonus, t->zdrop = tasks[i].zdrop, t->flag = tasks[i].flag;
	}

	EXPECT_EQ(mm_gpu_align_help_offload(), 0);
	mm_gpu_align_set_offload(route.offload_mcells, 2);
	std::atomic<bool> stop{false};
	std::thread helper([&] {
		while (!stop) {
			if (!mm_gpu_align_help_offload()) std::this_thread::yield();
		}
	});
	if (route.simulate_oom) setenv("MM_GPU_SIMULATE_OOM", "1", 1);
	EXPECT_EQ(align_batch_execute(&p.opt(), gb, ab), n);
	unsetenv("MM_GPU_SIMULATE_OOM");
	stop = true;
	helper.join();
	mm_gpu_align_set_offload(2, 8);

	for (int i = 0; i < n; i++) {
		ksw_extz_t cpu = p.runCpu(tasks[i]);
		EXPECT_EQ(diffExtz(cpu, ab->tasks[i].ez), "") << route.name << " " << tasks[i].label;
		EXPECT_TRUE(std::equal(rev_q[i].begin(), rev_q[i].end(), tasks[i].q.rbegin())) << tasks[i].label;
		free(cpu.cigar);
		free(ab->tasks[i].ez.cigar);
	}
	align_batch_reset(ab);
	EXPECT_EQ(ab->n_tasks, 0);
	EXPECT_EQ(ab->seq_buf_used, 0u);
	align_batch_destroy(NULL, ab);
	ksw_extd2_gpu_batch_destroy(gb);
}

INSTANTIATE_TEST_SUITE_P(Routes, GpuAlignBatchExecuteTest, ::testing::ValuesIn(kExecRoutes),
    [](const ::testing::TestParamInfo<ExecRoute>& info) { return std::string(info.param.name); });

TEST(GpuKswBatchApi, RejectsInvalidArguments)
{
	KswParity p(kModes[0], kTaskKinds[1], 5u);
	gpu_batch_t* b = p.makeBatch(4);
	ASSERT_NE(b, nullptr);
	uint8_t s[4] = {0, 1, 2, 3};
	ksw_extz_t ez;
	memset(&ez, 0, sizeof(ez));
	EXPECT_EQ(ksw_extd2_gpu_batch_add(NULL, 4, s, 4, s, NULL, 10, -1, 400, 0, &ez), -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_add(b, 4, NULL, 4, s, NULL, 10, -1, 400, 0, &ez), -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_add(b, 4, s, 4, NULL, NULL, 10, -1, 400, 0, &ez), -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_add(b, 4, s, 4, s, NULL, 10, -1, 400, 0, NULL), -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_add(b, 0, s, 4, s, NULL, 10, -1, 400, 0, &ez), -1);
	EXPECT_EQ(ksw_extd2_gpu_batch_add(b, 4, s, 0, s, NULL, 10, -1, 400, 0, &ez), -1);
	EXPECT_EQ(ksw_extd2_gpu_task_fits(NULL, 4, 4, 10, 0), 0);
	EXPECT_EQ(ksw_extd2_gpu_task_fits(b, 0, 4, 10, 0), 0);
	EXPECT_EQ(ksw_extd2_gpu_task_fits(b, 4, 4, 10, 0), 1);
	EXPECT_EQ(ksw_extd2_gpu_task_fits(b, 1 << 20, 1 << 20, -1, 0), 0);
	EXPECT_EQ(ksw_extd2_gpu_batch_flush(NULL), 0);
	EXPECT_EQ(ksw_extd2_gpu_batch_flush(b), 0);
	ksw_extd2_gpu_batch_destroy(b);
	ksw_extd2_gpu_batch_destroy(NULL);
}

// A zdrop change or a full batch flushes the queued tasks before queuing the new one.
TEST(GpuKswBatchApi, AutoFlushOnZdropChangeAndCapacity)
{
	KswParity p(kModes[0], kTaskKinds[1], 13u);
	std::vector<Task> tasks = p.makeTasks(false);
	tasks.resize(4);
	tasks[1].zdrop = tasks[2].zdrop = tasks[3].zdrop = tasks[0].zdrop / 2;
	gpu_batch_t* b = p.makeBatch(2);
	ASSERT_NE(b, nullptr);
	std::vector<std::vector<uint8_t>> rev_q(tasks.size());
	std::vector<ksw_extz_t> ez(tasks.size());
	memset(ez.data(), 0, ez.size() * sizeof(ksw_extz_t));
	const int expected[] = {0, 1, 0, 1};
	for (size_t i = 0; i < tasks.size(); i++) EXPECT_EQ(p.add(b, tasks[i], rev_q[i], &ez[i]), expected[i]) << i;
	EXPECT_EQ(ksw_extd2_gpu_batch_flush(b), 1);
	for (size_t i = 0; i < tasks.size(); i++) {
		ksw_extz_t cpu = p.runCpu(tasks[i]);
		EXPECT_EQ(diffExtz(cpu, ez[i]), "") << tasks[i].label;
		free(cpu.cigar);
		free(ez[i].cigar);
	}
	ksw_extd2_gpu_batch_destroy(b);
}

struct ExtCase {
	const char* name;
	int reach_end, mqe_t, max_t, max_q;
	int32_t rs, qs, b0, q0;
	int32_t want_r, want_q;
};

// Left: rs/qs are the anchor start, b0/q0 the rs0/qs0 lower bounds.
const ExtCase kLeftCases[] = {
    {"reach_end", 1, 29, 5, 5, 100, 50, 10, 5, 70, 5},
    {"max_cell", 0, 0, 19, 9, 100, 50, 10, 5, 80, 40},
    {"no_extension", 0, 0, -1, -1, 100, 50, 10, 5, 100, 50},
    {"clamp_to_lower_bound", 0, 0, 200, 100, 100, 50, 10, 5, 10, 5},
    {"clamp_to_zero", 0, 0, 200, 100, 100, 50, -5, -3, 0, 0},
};

// Right: rs/qs are the anchor end, b0/q0 the re0/qe0 upper bounds; qlen is 58.
const ExtCase kRightCases[] = {
    {"reach_end", 1, 29, 5, 5, 100, 50, 1000, 55, 130, 55},
    {"max_cell", 0, 0, 19, 9, 100, 50, 1000, 1000, 120, 58},
    {"no_extension", 0, 0, -1, -1, 100, 50, 1000, 1000, 100, 50},
    {"clamp_to_upper_bound", 0, 0, 19, 4, 100, 50, 110, 53, 110, 53},
};

void setExtResult(align_task_t* t, const ExtCase& c)
{
	memset(t, 0, sizeof(*t));
	t->ez.reach_end = c.reach_end, t->ez.mqe_t = c.mqe_t;
	t->ez.max_t = c.max_t, t->ez.max_q = c.max_q;
	t->rs = c.rs, t->qs = c.qs;
}

TEST(GpuAlignExtResult, LeftExtensionSetsClampedStart)
{
	for (const ExtCase& c : kLeftCases) {
		mm_reg1_t r;
		memset(&r, 0, sizeof(r));
		align_state_t st;
		memset(&st, 0, sizeof(st));
		st.r = &r, st.rs = c.rs, st.qs = c.qs, st.rs0 = c.b0, st.qs0 = c.q0;
		align_task_t t;
		setExtResult(&t, c);
		mm_process_left_ext_result(&st, &t);
		EXPECT_EQ(st.rs1, c.want_r) << c.name;
		EXPECT_EQ(st.qs1, c.want_q) << c.name;
		EXPECT_EQ(r.p, nullptr) << c.name;
	}
}

TEST(GpuAlignExtResult, RightExtensionSetsClampedEnd)
{
	for (const ExtCase& c : kRightCases) {
		mm_reg1_t r;
		memset(&r, 0, sizeof(r));
		align_state_t st;
		memset(&st, 0, sizeof(st));
		st.r = &r, st.re0 = c.b0, st.qe0 = c.q0;
		align_task_t t;
		setExtResult(&t, c);
		mm_process_right_ext_result(58, &st, &t);
		EXPECT_EQ(st.re1, c.want_r) << c.name;
		EXPECT_EQ(st.qe1, c.want_q) << c.name;
	}
}

TEST(GpuAlignExtResult, AppendsCigarAndScoreThenFreesCigar)
{
	mm_reg1_t r;
	memset(&r, 0, sizeof(r));
	align_state_t st;
	memset(&st, 0, sizeof(st));
	st.r = &r;
	align_task_t t;
	memset(&t, 0, sizeof(t));
	t.ez.max = 42, t.ez.max_t = t.ez.max_q = -1;
	t.ez.n_cigar = 2;
	t.ez.cigar = (uint32_t*)malloc(2 * sizeof(uint32_t));
	t.ez.cigar[0] = 10 << 4 | MM_CIGAR_MATCH, t.ez.cigar[1] = 2 << 4 | MM_CIGAR_INS;
	mm_process_left_ext_result(&st, &t);
	EXPECT_EQ(t.ez.cigar, nullptr);
	ASSERT_NE(r.p, nullptr);
	EXPECT_EQ(r.p->dp_score, 42);
	EXPECT_EQ(r.p->n_cigar, 2u);

	t.ez.max = 8, t.ez.n_cigar = 1;
	t.ez.cigar = (uint32_t*)malloc(sizeof(uint32_t));
	t.ez.cigar[0] = 3 << 4 | MM_CIGAR_INS;
	mm_process_right_ext_result(100, &st, &t);
	EXPECT_EQ(t.ez.cigar, nullptr);
	EXPECT_EQ(r.p->dp_score, 50);
	EXPECT_EQ(r.p->n_cigar, 2u);
	EXPECT_EQ(r.p->cigar[1], 5u << 4 | MM_CIGAR_INS);
	free(r.p);
}

struct RefKernel {
	const char* name;
	bool dual, generic_sc;
};

class GpuKswReferenceTest : public ::testing::TestWithParam<RefKernel>
{
};

// Unbanded, z-drop-free GPU results must equal a textbook DP (see tests/core/test_ksw_reference.h).
TEST_P(GpuKswReferenceTest, MatchesTextbookDp)
{
	const RefKernel& k = GetParam();
	const int8_t a = 2, b = 4, tr = k.generic_sc ? 2 : 4, sc_ambi = 1;
	ksw_ref::Scoring sc;
	ksw_gen_ts_mat(5, sc.mat, a, b, tr, sc_ambi);
	sc.q = 4, sc.e = 2, sc.q2 = k.dual ? 24 : 4, sc.e2 = k.dual ? 1 : 2;
	const int extra = k.generic_sc ? KSW_EZ_GENERIC_SC : 0;

	std::mt19937 rng(21);
	struct Job {
		std::vector<uint8_t> q, t, rev_q;
		int flag, end_bonus;
		std::string label;
	};
	std::vector<Job> jobs;
	for (int len : {1, 2, 17, 63, 64, 65, 128, 300}) {
		for (double div : {0.0, 0.05, 0.15, 0.4}) {
			std::vector<uint8_t> t = ksw_ref::randomSeq(rng, len + (int)(rng() % 8), 0.01);
			std::vector<uint8_t> q = ksw_ref::mutate(rng, std::vector<uint8_t>(t.begin(), t.begin() + len), div);
			for (int mode = 0; mode < 2; mode++) {
				Job j{q, t, std::vector<uint8_t>(q.rbegin(), q.rend()), mode ? KSW_EZ_EXTZ_ONLY : 0, mode ? 5 : -1, ""};
				j.label = std::string(mode ? "extension" : "global") + " len=" + std::to_string(len) + " div=" + std::to_string(div);
				jobs.push_back(std::move(j));
			}
		}
	}

	gpu_batch_t* batch = ksw_extd2_gpu_batch_init(size_t(1) << 30, (int)jobs.size() + 1, sc.q, sc.e, sc.q2, sc.e2, -1, -1, a, b, tr,
	    sc_ambi, 0, 0, 0, 0, NULL, NULL);
	ASSERT_NE(batch, nullptr);
	std::vector<ksw_extz_t> ez(jobs.size());
	memset(ez.data(), 0, ez.size() * sizeof(ksw_extz_t));
	for (size_t i = 0; i < jobs.size(); i++)
		ASSERT_GE(ksw_extd2_gpu_batch_add(batch, (int)jobs[i].q.size(), jobs[i].rev_q.data(), (int)jobs[i].t.size(), jobs[i].t.data(), NULL,
			      -1, jobs[i].end_bonus, -1, jobs[i].flag | extra, &ez[i]),
		    0);
	ASSERT_GE(ksw_extd2_gpu_batch_flush(batch), 0);
	for (size_t i = 0; i < jobs.size(); i++) {
		const ksw_ref::Result ref = ksw_ref::align(jobs[i].q, jobs[i].t, sc);
		EXPECT_EQ(ksw_ref::compare(ez[i], ref, jobs[i].q, jobs[i].t, sc, jobs[i].flag & KSW_EZ_EXTZ_ONLY, jobs[i].end_bonus), "")
		    << k.name << " " << jobs[i].label;
		free(ez[i].cigar);
	}
	ksw_extd2_gpu_batch_destroy(batch);
}

const RefKernel kRefKernels[] = {
    {"extd2", true, false},
    {"extd2_generic_sc", true, true},
    {"extz2", false, false},
    {"extz2_generic_sc", false, true},
};

INSTANTIATE_TEST_SUITE_P(Kernels, GpuKswReferenceTest, ::testing::ValuesIn(kRefKernels),
    [](const ::testing::TestParamInfo<RefKernel>& info) { return std::string(info.param.name); });

} // namespace
