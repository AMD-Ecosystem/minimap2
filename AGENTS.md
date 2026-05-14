# Agent Instructions

Operating rules for AI coding assistants (Cursor, GitHub Copilot, Claude Code, etc.) working in this repository. For repository layout, build commands, scripts, formatting, and coding style, see [`CONVENTIONS.md`](./CONVENTIONS.md).

## Behavioral rules (agent-specific, do not skip)

1. **Don't commit unless explicitly asked.**
2. **Don't install tools, switch compilers, or change build configurations without confirmation.** If `clang-format`, `cmake`, `hipcc`, `ctest`, `lcov`, etc. is missing, stop and ask the user.
3. **Use existing scripts for common tasks** — check [`scripts/README.md`](./scripts/README.md) before writing one-off shell or Python (benchmarking, profiling, test-data generation, coverage, etc.). Extend an existing script rather than working around it. New common tasks should become new scripts, not chat-only commands.
4. **Don't refactor opportunistically.** Stay focused on the requested change. Don't reformat, rename, or restructure unrelated code in the same diff.
5. **Don't reformat untracked or vendored code.** Only run `clang-format` on tracked first-party files (covered by the batch command in [`CONVENTIONS.md`](./CONVENTIONS.md#code-formatting)).

## Key pitfalls

- **`.cu` files are HIP/ROCm, not CUDA.** GPU code under `minimap2/chain/src/gpu/` and `minimap2/align/src/gpu/` uses HIP compiled via `hipcc`. Don't add CUDA-only APIs or headers.
- **`external/` contains git submodules** (simde, googletest, cJSON, spdlog, ittapi). Never modify files in `external/`.
- **Test data is generated, not hand-written.** Use `scripts/generate_test_data.py` to produce JSON test data from actual minimap2 runs. See [`tests/README.md`](./tests/README.md).
- **Build output goes under `out/<preset>/build/`**, not `build/`. The `build/` directory in the repo root may be stale.

## Architecture awareness

The mapping pipeline has three stages — **seed → chain → align** — each in its own module under `minimap2/`. GPU acceleration is available for chain and align independently. The library dependency chain is: `core → seed → chain → align → libminimap2`.

For architecture details, see [`docs/ARCHITECTURE_GUIDE.md`](./docs/ARCHITECTURE_GUIDE.md).

## Mandatory before finalizing changes

- **Build via CMake presets**, not raw `cmake -S . -B build`. See [`CONVENTIONS.md`](./CONVENTIONS.md#build--test-commands) for the preset list (`amd-default`, `release`, `profile`).
- **Run `clang-format -i`** on every tracked first-party C/C++/CUDA file (`.c`, `.cc`, `.cpp`, `.h`, `.hpp`, `.cu`, `.cuh`) you modified under `minimap2/`. See [`CONVENTIONS.md`](./CONVENTIONS.md#code-formatting) for the batch command.
- **Match existing code style; minimize comments.** Code should be self-documenting; don't add narrative comments that just describe what the code does. Stay close to the surrounding-file style — don't introduce a different style in an existing module. See [`CONVENTIONS.md`](./CONVENTIONS.md#coding-style) for the full style guide.

## Documentation index

| Area | Document |
|------|----------|
| Build & install | [`BUILD_GUIDE.md`](./BUILD_GUIDE.md) |
| Pipeline architecture | [`docs/ARCHITECTURE_GUIDE.md`](./docs/ARCHITECTURE_GUIDE.md) |
| Profiling | [`docs/PROFILING_GUIDE.md`](./docs/PROFILING_GUIDE.md) |
| Tests | [`tests/README.md`](./tests/README.md) |
| Scripts | [`scripts/README.md`](./scripts/README.md) |
| Staged CLI tools | [`cli/README.md`](./cli/README.md) |
| Versioning | [`docs/VERSIONING.md`](./docs/VERSIONING.md) |
| Nightly perf CI pipeline | see *Nightly Performance CI Pipeline* section below |

---

## Overview

This is the **AMD fork of minimap2** — a sequence alignment tool with GPU acceleration for chaining and alignment stages via ROCm/HIP. The primary development target is AMD MI300X/MI300A (gfx942). The goal is maximum performance improvement over the upstream v2.24 CPU baseline.

## Build Commands

CMake Presets are the primary build interface. All build outputs go to `out/<preset>/`.

```bash
# Standard AMD GPU build (auto-detects GPU arch)
cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)

# gfx942 target (MI300X/MI300A) — most common development target
cmake --preset gfx942 && cmake --build --preset gfx942 -j$(nproc)

# CPU-only build (no GPU)
cmake --preset cpu-only && cmake --build --preset cpu-only -j$(nproc)

# Profile build (enables ITT/ROCTX instrumentation + trace logging)
cmake --preset profile && cmake --build --preset profile -j$(nproc)

# Debug presets
cmake --preset debug-info     # Enables DEBUG_PRINT
cmake --preset debug-analyze  # Enables DEBUG_CHECK + DEBUG_PRINT + GPU kernel analysis
cmake --preset debug-verbose  # Full debug output

# Sanitizer builds
cmake --preset asan && cmake --preset tsan
```

## Testing

```bash
# CPU tests only
cmake --preset test-cpu && cmake --build --preset test-cpu -j$(nproc)
ctest --test-dir out/test-cpu/build --output-on-failure

# GPU tests (AMD)
cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)
ctest --test-dir out/amd-default/build -j$(nproc) --output-on-failure

# Run specific test by gtest filter
./out/amd-default/build/tests/core/test_core --gtest_filter="KallocTest.*"
./out/amd-default/build/tests/core/test_core --gtest_filter="*MT_human_vs_orang*"
./out/amd-default/build/tests/gpu/test_gpu --gtest_filter="*GpuChain*"

# List all available tests
./out/amd-default/build/tests/core/test_core --gtest_list_tests
./out/amd-default/build/tests/gpu/test_gpu --gtest_list_tests

# Quick smoke test (CPU vs GPU output)
./out/amd-default/build/bin/minimap2 -t 1 --gpu-chain --gpu-cfg configs/gpu_config.json \
    test/MT-human.fa test/MT-orang.fa > out_chain.paf

# Code coverage report
./scripts/coverage.sh               # GCC
./scripts/coverage.sh --compiler clang   # Clang
```

## Regenerating Test Data

```bash
# Regenerate all test data JSON fixtures
./scripts/generate_all_test_data.sh

# Regenerate for a single pair
python3 scripts/generate_test_data.py \
    --ref test_suite/original/MT-human.fa \
    --query test_suite/original/MT-orang.fa \
    --output test_suite/original/expected/MT_human_vs_orang.json
```

## Performance Benchmarking

```bash
# Generate benchmark data across all modes (cpu, gpu_chain, gpu_align, gpu_both)
python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -n 5

# Compare AMD fork against upstream v2.24 baseline
python3 scripts/compare_benchmark_data.py /tmp/v224_baseline /tmp/amd_gpu_both --labels v224 AMD-gpu

# Profile stage breakdown (VTune + rocprofv3 + trace logs)
python3 scripts/analyze_stages.py -- -ax map-ont --gpu-chain \
    --gpu-cfg configs/gpu_config.json --gpu-align ref.fa reads.fa

# Generate profiling comparison report (CPU vs GPU)
python3 scripts/generate_profiling_report.py \
    /tmp/cpu_analysis.json /tmp/gpu_analysis.json --output-dir /tmp/report
```

## Nightly Performance CI Pipeline

Automated nightly pipeline for tracking performance across GPU hardware over time. Goal: observe wall-time and correctness changes across presets (map-hifi, map-pb, map-ont), modes (cpu_t1, cpu_t16, cpu_t32, cpu_t64, gpu_chain, gpu_align), and platforms (MI300X, MI355X) as commits land on `amd-integration-2.24`.

### Pipeline overview

```text
scripts/perf_ci/submit.sh  (cron on ctr2-alola-login-01)
  ├─ build_job.sh [mi300x]  (CPU node)   fresh clone, builds gfx942
  ├─ build_job.sh [mi355x]  (CPU node)   fresh clone into /scratch, builds gfx950
  ├─ benchmark_job.sh [mi300x, map-hifi]  }
  ├─ benchmark_job.sh [mi300x, map-pb]    }  GPU nodes: parallel per-preset
  ├─ benchmark_job.sh [mi300x, map-ont]   }  benchmarks + upstream baseline +
  ├─ benchmark_job.sh [mi355x, map-hifi]  }  correctness comparison
  ├─ benchmark_job.sh [mi355x, map-pb]    }
  ├─ benchmark_job.sh [mi355x, map-ont]   }
  └─ publish_job.sh  (CPU node, afterany all 6 bench jobs)
       merges into benchmark_history.json, pushes perf-tracking-dashboard,
       syncs gh-pages, cleans clone
```

**Per-preset parallelism (2026-05-13)**: `submit.sh` now submits 3 MI300X + 3 MI355X bench jobs
simultaneously (one per preset), reducing wall-clock latency from ~8h to ~3h. `benchmark_job.sh`
runs in single-preset mode when `MM2_PRESET` env var is set; without it runs all three sequentially
(backward-compatible for manual/debug use). The `.jobs` file now has 9 entries: 2 build, 6 bench,
1 publish. `publish_job.sh` aggregates comparison status from per-preset
`comparison/<preset>/status.txt` files with fallback to legacy single `comparison/status.txt`.

**MI355X re-enabled (2026-05-12)**: All `gfx950-mi355x` SLURM nodes (`smci355-ccs-aus-n*`) are in
Austin CCS and do not mount `/home`, but `/scratch` is accessible from Austin. The pipeline now
submits a **separate build job** (`Step 1b`) that clones into `/scratch` so MI355X nodes can
access the build artifacts. MI355X uses `MM2_MI355X_*` env var overrides (defaulting to
`/scratch/users/rocm-ls/minimap2/...`) for all I/O paths. This can be overridden per-run in
the crontab if needed. The scratch upstream binary at
`/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24` must be present (built 2026-05-12
from `upstream/v2.24` by job 299808).

### Key design decisions

- **Fresh clone per run** (`CLONE_DIR=/scratch/.../builds/<RUN_TAG>`): `build_job.sh` clones the repo fresh into a per-run scratch directory rather than pulling a shared checkout. This ensures hermetic builds regardless of developer activity. The clone is deleted by `publish_job.sh` after results are published.
- **REPO_DIR / DATA_DIR split**: source code lives on `amd-integration-2.24` (`MM2_REPO_DIR` = per-run clone); benchmark history, dashboard, and pipeline scripts live in `Domains_SDK_Utils` `products/minimap2` branch (`MM2_DATA_DIR` = persistent checkout of that repo). No rebasing needed as new commits land.
- **Pipeline scripts vs cloned-branch scripts**: `benchmark_job.sh` uses `SCRIPTS="$MM2_PIPELINE_DIR/scripts"` (the long-lived pipeline checkout) rather than `$MM2_REPO_DIR/scripts` (the freshly cloned `amd-integration-2.24`). This avoids API mismatches when the pipeline's benchmark scripts have been updated but the source branch hasn't been rebased. `MM2_PIPELINE_DIR` is passed from `submit.sh` via `COMMON_EXPORT`.
- **Single multi-arch build**: `build_job.sh` uses `cmake --fresh --preset release -DGPUARCH="gfx942;gfx950"` to produce one binary that runs on both MI300X and MI355X. The `release` preset has no hardcoded GPUARCH; semicolon-separated CMake list syntax matches how `package-base-amd` in CMakePresets.json already builds. Output binary: `out/release/build/bin/minimap2`.
- **cmake preset CWD requirement**: `cmake --build --preset <name>` reads `CMakePresets.json` from the current working directory. `build_job.sh` must `cd "$REPO_DIR"` before any cmake calls — running from `$HOME` causes a "CMakePresets.json not found" failure.
- **cmake on compute nodes via LMOD**: cmake is not in the default PATH for non-interactive SLURM jobs on this cluster. `build_job.sh` activates it with `source /usr/share/lmod/lmod/init/bash && module load cmake`. Using `/etc/profile.d/lmod.sh` does not work because it's `/bin/sh` and cannot define bash functions.
- **Quanta node exclusion**: All quanta nodes are excluded from `build_job.sh` via `#SBATCH --exclude` because they have poor GitHub connectivity and slow NFS, causing git clone to take >20 min or fail.
- **Non-fatal benchmark failures**: Each `generate_all_mode_benchmark_data.py` call in `benchmark_job.sh` is followed by `|| echo "WARNING: ..."` so that a crash in one mode (e.g., `gpu_both` intermittent crash — see Known Issues) does not abort the job before partial results are copied to shared staging.
- **Correctness comparison**: `benchmark_job.sh` runs `compare_benchmark_data.py` after each platform's benchmarks complete, comparing all AMD modes against the upstream v2.24 baseline. Results are staged as `comparison/<preset>/comparison.json` + `comparison/<preset>/status.txt`. In parallel mode, each of the 6 bench jobs writes its own per-preset status file; `publish_job.sh` aggregates them. The `comparison_status` field in `benchmark_history.json` records per-run pass/fail.
- **Output validation**: `monitor_pipeline.py` checks `$output_dir/$run_tag/$platform/amd/$preset/all_mode_results.json` exists after each bench job COMPLETED. If missing, synthetic state `OUTPUT_MISSING` (terminal) is set. This catches jobs that exit 0 but produced no data (the `|| echo "WARNING:"` pattern swallows errors in `benchmark_job.sh`).
- **Pipeline auto-update uses its own branch**: `submit.sh` detects the pipeline checkout's current branch with `git rev-parse --abbrev-ref HEAD` and merges `origin/<that branch>` — not `MM2_BRANCH`. The pipeline checkout is now on `amd-integration-2.24` (PR #56 merged 2026-05-13).
- **Atomic history writes**: `append_benchmark_record.py` writes to a temp file then `os.replace()` to prevent partial JSON on crash.
- **cpu_mt thread sweep**: `benchmark_job.sh` runs `--modes cpu_mt` once per thread count in `CPU_THREAD_COUNTS=(1 16 32 64)`, each into a scratch outdir. `merge_thread_results()` merges them into one `all_mode_results.json` keyed as `cpu_t1`, `cpu_t16`, `cpu_t32`, `cpu_t64`. GPU modes run at `GPU_THREADS=16`. Passing `cpu_t3` to `--modes` is invalid and causes silent failure.
- **AMD_MODE_MAP**: `append_benchmark_record.py` maps all 8+ modes: `cpu_t1/t16/t32/t64`, `gpu_chain/align/both` (legacy pre-PR#59), `gpu_chain_t1/t3`, `gpu_align_t1/t3`, `gpu_both_t1/t3` (post-PR#59). Legacy keys are kept for backward compat with existing history records.
- **Commit dedup**: `submit.sh` resolves the HEAD SHA of `MM2_BRANCH` via `git ls-remote` and skips submission if that commit is already in `benchmark_history.json`. Set `MM2_FORCE_RUN=1` to override.
- **Dataset parameterization**: `MM2_DATASET` env var controls which input subdirectory is used (default: `preset_data_1pct`). Set to `preset_data_10pct` or `preset_data` for heavier runs.

### Scripts

| Script | Purpose |
|--------|---------|
| `scripts/perf_ci/submit.sh` | Cron entry point — submits SLURM pipeline (2+6+1 jobs), writes `.jobs` file |
| `scripts/perf_ci/build_job.sh` | Fresh clone + single multi-arch cmake build (gfx942;gfx950) |
| `scripts/perf_ci/benchmark_job.sh` | Single-preset or all-preset benchmarks + upstream baseline + correctness comparison |
| `scripts/perf_ci/publish_job.sh` | Aggregates per-preset comparison status, merges into history, syncs gh-pages |
| `scripts/perf_ci/monitor_pipeline.py` | Polls SLURM states, validates output files, pushes pipeline_status.json to gh-pages |
| `scripts/append_benchmark_record.py` | Merges per-preset JSON outputs + comparison results into history |
| `scripts/benchmark_compare.py` | Ad-hoc per-branch comparison: clone + Docker + compare |
| `scripts/submit_benchmark.sh` | sbatch wrapper for `benchmark_compare.py` |
| `.github/workflows/deploy-pages.yaml` | Fallback GH Actions sync of `dashboard/` → gh-pages |

### Environment variables

| Variable | Default | Description |
|----------|---------|-------------|
| `MM2_REPO_DIR` | (required) | Per-run clone destination; set by `submit.sh` to `CLONE_DIR` |
| `MM2_DATA_DIR` | `/scratch/users/rocm-ls/minimap2/perf-tracking` | Domains_SDK_Utils checkout (products/minimap2 branch) |
| `MM2_REMOTE` | `git@github.com:AMD-AIOSS/minimap2.git` | Git remote to clone source from |
| `MM2_BRANCH` | `amd-integration-2.24` | Branch to clone and benchmark |
| `MM2_RUN_TAG` | (generated by submit.sh) | ISO8601 timestamp string; names staging dirs |
| `MM2_UPSTREAM_BINARY` | `/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24` | Pre-built upstream v2.24 binary (optional) |
| `MM2_LOG_DIR` | `/scratch/users/rocm-ls/logs` | Where cron + SLURM logs go |
| `MM2_PLATFORM` | (required for benchmark_job) | `mi300x` or `mi355x` |
| `MM2_GPU_ARCH` | (required for benchmark_job) | `gfx942` (MI300X) or `gfx950` (MI355X) |
| `MM2_PIPELINE_DIR` | `$MM2_REPO_DIR` (fallback) | Path to the long-lived pipeline scripts checkout; set by `submit.sh` to `PIPELINE_DIR`. Used by `benchmark_job.sh` to locate `scripts/` independently of the cloned source branch. |
| `MM2_SHARED_INPUT` | `/scratch/users/rocm-ls/minimap2/input` | Root of input data: `ref.fa`, `preset_data/`, `preset_data_1pct/`. Override to `~/minimap2-perf-ci/input` when `/scratch` is unavailable. |
| `MM2_OUTPUT_DIR` | `/scratch/users/rocm-ls/minimap2/perf_ci_output` | Root of per-run staging output. Override to `~/minimap2-perf-ci/perf_ci_output`. |
| `MM2_BUILDS_DIR` | `/scratch/users/rocm-ls/minimap2/builds` | Root for per-run fresh clones. Override to `~/minimap2-perf-ci/builds`. |

### Cron setup (ctr2-alola-login-01)

**Active cron node: `ctr2-alola-login-01`** (migrated from `-03` on 2026-05-11 because `-03` had
broken SLURM munge). The crontab on `-03` has been cleared of the mm2 entry. If you switch login
nodes, install the crontab there and remove it from `-01` to avoid duplicate submissions.

**Cron active on `ctr2-alola-login-01`** — pipeline scripts migrated to
`AMD-AIOSS/Domains_SDK_Utils` `products/minimap2` branch (2026-05-14).
Schedule: **18:30 UTC = 00:00 IST** (`30 14 * * *` EDT).

Pipeline scripts and dashboard now live in `~/work/Domains_SDK_Utils/projects/minimap2/`.
I/O paths (input, output, builds, logs, upstream binary) remain under `~/minimap2-perf-ci/`.

Active cron entry on `ctr2-alola-login-01`:
```
30 14 * * * MM2_DATA_DIR=/home/AMD/souchatt/work/Domains_SDK_Utils MM2_LOG_DIR=/home/AMD/souchatt/minimap2-perf-ci/logs MM2_SHARED_INPUT=/home/AMD/souchatt/minimap2-perf-ci/input MM2_OUTPUT_DIR=/home/AMD/souchatt/minimap2-perf-ci/perf_ci_output MM2_BUILDS_DIR=/home/AMD/souchatt/minimap2-perf-ci/builds MM2_UPSTREAM_BINARY=/home/AMD/souchatt/minimap2-perf-ci/bin/minimap2-upstream-v2.24 /home/AMD/souchatt/work/Domains_SDK_Utils/projects/minimap2/scripts/perf_ci/submit.sh >>/home/AMD/souchatt/minimap2-perf-ci/logs/mm2_perf_ci.cron.$(date +\%d).log 2>&1
```

With these overrides the key paths resolve to:
- `MM2_DATA_DIR` → `~/work/Domains_SDK_Utils` (Domains_SDK_Utils checkout, products/minimap2 branch)
- `MM2_SHARED_INPUT` → `~/minimap2-perf-ci/input/` (ref.fa + preset_data_1pct/)
- `MM2_OUTPUT_DIR` → `~/minimap2-perf-ci/perf_ci_output/`
- `MM2_BUILDS_DIR` → `~/minimap2-perf-ci/builds/`
- `MM2_LOG_DIR` → `~/minimap2-perf-ci/logs/`
- `MM2_UPSTREAM_BINARY` → `~/minimap2-perf-ci/bin/minimap2-upstream-v2.24`
- `MM2_PIPELINE_DIR` → set automatically to `~/work/Domains_SDK_Utils/projects/minimap2` by `submit.sh`

To manual-trigger a run (e.g. to test a fix):
```bash
MM2_DATA_DIR=~/work/Domains_SDK_Utils \
MM2_LOG_DIR=~/minimap2-perf-ci/logs \
MM2_SHARED_INPUT=~/minimap2-perf-ci/input \
MM2_OUTPUT_DIR=~/minimap2-perf-ci/perf_ci_output \
MM2_BUILDS_DIR=~/minimap2-perf-ci/builds \
MM2_UPSTREAM_BINARY=~/minimap2-perf-ci/bin/minimap2-upstream-v2.24 \
~/work/Domains_SDK_Utils/projects/minimap2/scripts/perf_ci/submit.sh
```

**To build the upstream binary** (one-time, or after any upstream change):
```bash
sbatch ~/work/Domains_SDK_Utils/projects/minimap2/scripts/perf_ci/build_upstream.sh
```

`build_upstream.sh` clones from the `upstream/v2.24` branch (pure lh3/minimap2 v2.24, no AMD
patches) and builds with plain `make`. Output: `~/minimap2-perf-ci/bin/minimap2-upstream-v2.24`.
The binary is built from `upstream/v2.24` (commit `fe35e679`) — the `upstream_v2.24_with_benchmarking`
branch was used previously but contains extra AMD commits and should be avoided for the baseline.

**Auto-update behaviour**: `submit.sh` runs `git fetch + merge --ff-only` on both the pipeline
checkout and the data repo before submitting any SLURM jobs.  The pipeline checkout is updated
on its own current branch (auto-detected via `git rev-parse --abbrev-ref HEAD`) — not on
`MM2_BRANCH`.  This means every nightly run picks up the latest `scripts/perf_ci/` changes from
whichever branch the pipeline checkout is on.  If either checkout has diverged and cannot be
fast-forwarded, `submit.sh` exits with an error before any jobs are submitted.

### Dashboard

Results published to GitHub Pages: `https://ubiquitous-train-o3k1r99.pages.github.io/` (AMD org SSO required). Data branch: `perf-tracking-dashboard`. Dashboard code: `dashboard/` directory on that branch.

**Dashboard v2 (2026-05-13)**: Three-tab layout (Wall Time | Speedup | Stage Breakdown).
Clickable commit data points open the GitHub commit page. Pipeline status panel (collapsible chevron)
shows per-preset job states with `OUTPUT_MISSING` synthetic state for silent failures.
Speedup tab has three sections: AMD speedup ladder over time, cross-platform absolute wall time,
and GPU vs CPU t32 efficiency comparison. NVIDIA data is embedded as static JS constants with
placeholder CPU t1 values (marked `estimated_t1: true` — update when actuals are available).

**NVIDIA H100 competitive data** (DCGPU AI Solutions Team, 2026-05-13, 8× H100 SXM5, 128 CPU cores).
Embedded in `dashboard/index.html` as `const NVIDIA = {...}`. Full-dataset numbers:

| Preset | H100 CPU t1 | H100 CPU t32 | H100 GPU (Parabricks) |
|--------|------------|-------------|----------------------|
| map-hifi (63K q) | ~1920s (est) | 119s | 115s |
| map-ont (52K q)  | ~6720s (est) | 516s | 757s |
| map-pb (154K q)  | ~1140s (est) | 73s  | n/a (preset mismatch) |

1% subset numbers (same dataset scale as AMD nightly runs):

| Preset | H100 CPU | H100 GPU (Parabricks) |
|--------|---------|----------------------|
| map-hifi (601q) | 28.1s | 60.5s |
| map-pb (1543q)  | 12.5s | 46.5s |
| map-ont (512q)  | 61.1s | 153.0s |

**Key competitive finding**: NVIDIA GPU (Parabricks v4.7.0-1) beats CPU t3 by 3–6.5× but is
*slower* than CPU t32 for map-ont and map-pb. AMD's relevant competitive target is CPU t32.
map-pb is not cross-platform comparable (Parabricks uses map-pbmm2 preset with different scoring).

**Data capture alignment note**: NVIDIA data used pre-built indexes; our nightly benchmarks re-index
every run (~14s overhead for map-hifi). H100 CPU line is slightly optimistic vs AMD wall times.
Phase 2 work will add pre-built `.mmi` indexing correction to equalize this.

**Per-stage instrumentation — AMD fork only**: The seed / chain / align stage timing breakdown
(`seed_s`, `chain_s`, `align_s` in `benchmark_history.json`) is a capability introduced in the
AMD port as part of the modular architecture (ROCm/HIP refactor). Neither comparison target has it:
- **Upstream lh3/minimap2 v2.24** — monolithic; stage fields are absent/zero in `upstream_t1` records.
- **NVIDIA Clara Parabricks** — closed-source; only wall time is reported.
The dashboard stage breakdown chart therefore filters out `upstream_t1` and any non-AMD mode.
Any cross-tool comparison must use wall time only; per-stage analysis applies only to AMD fork runs.

### Filesystem layout

Active layout (cron runs with `/home` overrides — see Cron setup above):

```
~/minimap2-perf-ci/
  builds/<RUN_TAG>/        per-run clone (deleted after publish)
  perf_ci_output/<RUN_TAG>/
    <platform>/
      amd/<preset>/        all_mode_results.json from AMD fork
      upstream/<preset>/   all_mode_results.json from upstream v2.24
      comparison/<preset>/ comparison.json from compare_benchmark_data.py
      comparison/status.txt  "comparison_passed" | "comparison_failed"
      source_commit.txt    short SHA of the benchmarked commit
      source_branch.txt    branch name
  logs/                    build_%j.log, bench_%x_%j.log, mm2_perf_ci.cron.%d.log
  input/
    preset_data/           full query sets per preset (map-hifi, map-pb, map-ont)
    preset_data_1pct/      1% subsets (used for nightly benchmarks)
    ref.fa                 GRCh38 no-alt reference (3 GB)
  bin/minimap2-upstream-v2.24  pre-built upstream binary (built 2026-05-12, v2.24-r1122)
~/work/minimap2/           source code checkout (amd-integration-2.24 branch)
~/work/Domains_SDK_Utils/  pipeline scripts + dashboard checkout (products/minimap2 branch)
  projects/minimap2/
    scripts/perf_ci/       SLURM pipeline scripts
    scripts/               benchmark drivers, append_benchmark_record.py
    dashboard/             index.html + benchmark_history.json (committed by publish_job)
```

Legacy scratch layout (still exists but no longer used by cron):
```
/scratch/users/rocm-ls/minimap2/
  pipeline/      (stale — was long-lived minimap2 checkout; cron now uses Domains_SDK_Utils)
  perf-tracking/ (stale — was data repo checkout; replaced by Domains_SDK_Utils)
  input/         full + 1pct data (owned by rocm-ls — not readable by souchatt cron jobs)
  builds/        (inactive — cron now writes to ~/minimap2-perf-ci/builds/)
  perf_ci_output/ (inactive — cron now writes to ~/minimap2-perf-ci/perf_ci_output/)
```

## Architecture

### Three-Stage Mapping Pipeline

Every read goes through three stages in sequence:

1. **Seeding** (`mm_map_seed`) — extracts k-mer minimizers and looks them up in the reference index to produce `mm128_t` anchors.
2. **Chaining** (`mm_map_chain`) — runs DP or RMQ to link anchors into colinear chains. **This is GPU-accelerated with `--gpu-chain`.**
3. **Alignment** (`mm_map_align`) — performs base-level DP alignment and generates CIGAR strings. **This is GPU-accelerated with `--gpu-align`.**

### I/O-Parallel Pipeline (`kt_pipeline`)

The pipeline runs three stages concurrently across batches using worker threads that cycle through all stages (0=Read → 1=Map → 2=Output → repeat). A batch of reads currently being mapped by Stage 1 overlaps with Stage 0 reading the next batch and Stage 2 writing the previous batch. Stage 1 uses `kt_for()` with work-stealing to distribute reads across all threads.

### GPU Batch Pipeline (`mm_trbuf_t`)

When GPU chaining is enabled, each worker thread maintains a three-batch rotation: `acc_batch` (accumulating reads) → `pending_batch` (ready for GPU) → `launched_batch` (on GPU). This allows CPU seeding of new reads to overlap with GPU chaining of the previous batch. After GPU completion, batches rotate in reverse.

### Source Layout

```
minimap2/
├── src/          # Main pipeline: map.c (worker_pipeline, worker_for, init_step, free_step)
│                 #                main.c (CLI flags), splitidx.c, format.c
├── include/      # minimap.h — public API, mm_tbuf_t, mm_mapopt_t
├── core/
│   ├── src/      # kthread.c (kt_pipeline, kt_for), bseq.c, kalloc.c, mm_log.cpp, mm_profiler.cpp
│   └── include/  # mm_log.h, mm_profiler.h, chain_read.h
├── seed/
│   ├── src/      # seed_map.c (mm_map_seed), seed.c, sketch.c
│   └── include/  # mm2_seed.h
├── chain/
│   ├── src/      # chain_map.c (mm_map_chain), lchain.c
│   │   └── gpu/  # plchain.cu (GPU chaining kernel), plmem.cu (GPU memory management)
│   └── include/  # mm2_chain.h
├── align/
│   ├── src/      # align.c (mm_map_align), ksw2_*.c (DP kernels), esterr.c, hit.c, pe.c
│   │   └── gpu/  # ksw2_gpu_wrapper.cpp (GPU alignment dispatch)
│   └── include/  # mm2_align.h
└── ksw2_gpu/     # GPU KSW2 alignment standalone
cli/              # Staged CLI tools: mm2_seed, mm2_chain, mm2_align (output JSON)
tests/
├── core/         # CPU unit tests (test_core binary, Google Test)
└── gpu/          # GPU unit tests (test_gpu binary)
test_suite/       # Test data JSON + FASTA files (auto-discovered by parameterized tests)
configs/          # GPU config files (gpu_config.json, mi210_*.json, a6000_*.json)
scripts/          # Benchmarking, profiling, test data generation, and validation scripts
```

### Key Data Structures

| Structure | Location | Purpose |
|-----------|----------|---------|
| `step_t` | `minimap2/src/map_priv.h` | One pipeline batch: seq[], reg[], buf[], trbuf[] |
| `pipeline_t` | `minimap2/src/map_priv.h` | Pipeline context: fp, opt, mi, n_threads |
| `mm_tbuf_t` | `minimap2/include/minimap.h` | Per-thread memory arena (kalloc) + timing stats |
| `mm_trbuf_t` | `minimap2/src/map_priv.h` | GPU 3-batch pipeline: acc/pending/launched |
| `chain_read_t` | `minimap2/core/include/chain_read.h` | Per-read mapping data passed between stages |

### Logging Rules

Two logging systems coexist — do not mix them:

- **`mm_print()` / `mm_log()`** — Upstream-compatible, plain `%v` format. Output must remain byte-for-byte identical to upstream minimap2 v2.24. **Never add timestamps, levels, or decorations to these.**
- **`mm_log_info/debug/warn/error()`** — AMD-specific code uses these spdlog-backed macros. They include timestamp + source location automatically. Use fmt-style `{}` in C++ files, printf-style `%d/%s` in C files.
- spdlog appends newlines automatically — **do not add `\n`** to log format strings.
- In C++ files, `#include "mm_log.h"` must appear **before** any `extern "C"` block (spdlog templates cannot be inside `extern "C"`).

### Profiling Instrumentation

Build with `cmake --preset profile` to enable. Use stage-colored macros:

```c
// C files
MM_PROFILE_SEED("my_function");   // push green range
MM_PROFILE_RANGE_POP();           // pop

// C++ files (RAII — auto-pops on scope exit)
MM_PROFILE_SCOPE_CHAIN("my_function");
```

Color codes: Seed=Green, Chain=Blue, Align=Red, I/O=Yellow, GPU=Cyan.

## GPU Configuration

GPU chaining behavior is tuned via JSON config files in `configs/`. Key parameters:

- `min_n` — minimum anchor count to use GPU (smaller batches fall back to CPU)
- `max_total_n` — maximum anchors per microbatch
- `max_read` — maximum reads per microbatch

GPU alignment does **not** use a config file. GPU chaining is incompatible with the RMQ algorithm (`-r` flag).

## Staged CLI Tools (Debugging)

Three single-stage executables expose intermediate JSON for debugging:

```bash
# Run staged pipeline to inspect intermediates
./mm2_seed ref.fa query.fa -o seeds.json
./mm2_chain ref.fa -s seeds.json -o chains.json
./mm2_align ref.fa query.fa -c chains.json -o alignments.json

# With GPU chaining
./mm2_chain --use-gpu --gpu-config configs/gpu_config.json ref.fa -s seeds.json -o chains.json
```

## Comparing with Upstream Baseline

The upstream v2.24 baseline lives on branch `upstream_v2.24_with_benchmarking`. The standard benchmark comparison flow:

1. Generate baseline data from upstream branch.
2. Generate AMD fork data with `scripts/generate_all_mode_benchmark_data.py`.
3. Compare with `scripts/compare_benchmark_data.py` — reports both correctness (per-query seed/chain/alignment match) and timing (wall time, stage breakdown, speedup).

## GPU Performance State (as of April 2026)

Current measured results vs upstream v2.24 3-thread baseline (1% map-hifi, 601 reads, t=3, MI300X):

| Mode | map-hifi wall | Notes |
|------|--------------|-------|
| cpu_t3 (upstream v2.24) | 48s (1%) / 422s (full) | baseline |
| gpu_chain (stage speedup) | 2.20x faster chain | chain only; 3.26x for map-ont |
| gpu_align serial (AIOSS-4672, dccf20f) | **197s** (4× slower wall) | GpuAlignWorkerPool, 56 hipStreamSynchronize/read |
| gpu_align Option A (AIOSS-4683, 0613d24) | **170s** (3.5× slower wall) | batched first-pass; 12 launches/read; 24 serial z-drop 2nd-passes |

**Current bottleneck — z-drop second passes (AIOSS-4684)**:
- Option A batches first-pass gaps; 37% trigger serial z-drop second passes via GpuAlignWorkerPool
- Each z-drop second pass: 1 kernel + 1 `hipStreamSynchronize` + ~5 `hipMalloc` — still serial
- Fix target (AIOSS-4684): batch z-drop second passes → 24 serial syncs → 1 batched sync → GPU ≤ CPU wall
- Branch: `AIOSS-4684-batch-zdrop-second-pass` (not yet created)

**rocprofv3 profile (Option A, 1 read, 65 gaps)**:
- 12 batched `ksw_extd2_gpu_multialign<<<N,64>>>` first-pass launches (grid=64–960)
- 24 serial z-drop second passes (was 56 serial first-passes before Option A)
- `hipStreamSynchronize`: 36 (was 56); `hipMalloc`: 132 (was 311)

**GPU chaining** (`chain/src/gpu/plchain.cu`) is working but limited by:
- Single CPU thread (no `kt_for` parallelism with GPU)
- 0.3–7.2% DP score divergence from CPU (different chain counts/compositions)
- ~38–41 GB pinned host memory overhead (`hipHostMalloc`)

**Note on `rocprofv3` usage**: use `--runtime-trace` (not `--hip-trace`) and `--` separator before the app:
```bash
rocprofv3 --runtime-trace -- ./out/amd-default/build/bin/minimap2 -a -x map-hifi ...
```

**GPU chaining** (`chain/src/gpu/plchain.cu`) is working but limited by:
- Single CPU thread (no `kt_for` parallelism with GPU)
- 0.3–7.2% DP score divergence from CPU (different chain counts/compositions)
- ~38–41 GB pinned host memory overhead (`hipHostMalloc`)

## AMD GPU Optimization Patterns (MI300X / gfx942)

**Hardware context**: 304 CUs total (8 XCDs × 40 CUs). Wavefront = 64 lanes. Optimal block size = 256 (4 waves, fills all 4 SIMDs). LDS = 64 KB/CU. Target ≤ 8-12 KB LDS/block for 5-8 concurrent blocks per CU.

**Pattern 1 — Kernel batching (highest priority)**:
Batch multiple work items (alignments, environments) into a single kernel launch. Each block handles one work item. Eliminates per-item `hipMalloc/hipDeviceSynchronize/hipFree` overhead.
```c
// Anti-pattern: one launch per alignment
for (int i = 0; i < n_aln; i++) {
    hipMalloc(&buf, size);
    hipLaunchKernel(ksw_extd2_gpu, dim3(1), dim3(64), ...);
    hipDeviceSynchronize();
    hipFree(buf);
}

// Target: one launch for all alignments
hipLaunchKernel(ksw_extd2_gpu_batched, dim3(n_aln), dim3(256), ...);
// gridDim.x = alignment index, blockDim.x = threads cooperating on that alignment
hipDeviceSynchronize();  // once only
```

**Pattern 2 — LDS batch size tuning**:
If per-element shared memory > 10 KB, process in sub-batches:
`max_batch_size = (8 * 1024) / bytes_per_element` (rounded down to multiple of 64).
Compile with `-Rpass-analyze=kernel-resource-usage` to see LDS usage, VGPR count, and occupancy.

**Pattern 3 — Async dispatch**:
Pre-allocate all device memory at startup. Use HIP streams to overlap batch N kernel with batch N+1 CPU preparation.

**Pattern 4 — Occupancy vs ILP**:
- Memory-bound kernels (ksw2 DP): prefer high occupancy → reduce VGPR count, use `__launch_bounds__`
- Compute-bound: prefer ILP → multiple accumulators, `#pragma unroll`, FMA (`fma(a,b,c)`)
- Check register spill: `--save-temps` → `.hip-amdgcn-amd-amdhsa-gfx942.s` → `.vgpr_spill_count`

**Pattern 5 — Wave intrinsics for reductions** (avoid LDS + syncthreads):
```c
// Butterfly XOR reduction across 64 lanes
for (int offset = 32; offset >= 1; offset >>= 1)
    val += __shfl_xor(val, offset);
```

**Pattern 6 — Memory coalescing**:
Wavefront threads must access contiguous addresses. Use SoA layout (not AoS) for sequence data. Use `float4`/`int4` vectorized loads.

**Profiling workflow**:
1. `rocprofv3 --hip-trace ./mm2` → verify dispatch counts
2. `rocprofv3 --stats ./mm2` → per-kernel time after changes
3. `-Rpass-analyze=kernel-resource-usage` → VGPR/LDS/occupancy at compile time
4. `rocm-compute-profiler` → roofline chart (memory-bound vs compute-bound)

## GPU Kernel Correctness: Known Bugs and Fixes

### sc_N wildcard mask bug (FIXED — April 2025, AIOSS-4672)

**File**: `align/src/gpu/ksw2_extd2_gpu.cpp`, non-generic-sc kernel, two instances (~lines 186-187 and 710-711)

**Symptom**: On reads with a large insertion gap (e.g., 169-insertion), the GPU alignment split the read into 2 supplementary records (`zd:i:1` + `zd:i:2`) instead of 1 contiguous record. CPU produced correct `AS:i:19931 NM:i:372`; GPU produced wrong `AS:i=-496`.

**Root cause**: The GPU DP kernel computed the "wildcard match" substitution score `sc_N` only when **both** the target and query base were the wildcard base `m1` (AND logic). The CPU SSE kernel (`ksw2_extd2_sse.c`) correctly uses OR: `sc_N` applies when **either** base is the wildcard. This caused a 3-point score error at every position where exactly one base was the wildcard, causing premature z-drop on the first pass and a split supplementary read.

**Fix**:
```cpp
// WRONG (both bases must be wildcard — AND):
uint8_t mask = target[tid] == m1 ? 1 : 0;
mask *= (query[qlen - 1 - r + tid] == m1 ? 1 : 0);

// CORRECT (either base is wildcard — OR, matches CPU):
uint8_t mask = (target[tid] == m1) | (query[qlen - 1 - r + tid] == m1);
```

**Two-pass z-drop context**: `mm_align1` in `align.c` does two passes. Pass 1 uses `KSW_EZ_APPROX_MAX` (approximate max tracking, no exact z-drop). If the GPU kernel's score was wrong in pass 1, `mm_test_zdrop()` received a truncated CIGAR → triggered a second pass that only re-aligned the truncated region → split into supplementary records.

**How to avoid in future GPU kernel ports**: Always diff the substitution score computation (especially the wildcard/N-base path) against `ksw2_extd2_sse.c`'s `__dp_code_block1` macro. The GPU query array is pre-reversed (`qseq_rev[i] = query[qlen-1-i]`) so `GPU_kernel_query[qlen-1-r+t]` == `original_query[r-t]` — this is correct, not a bug.

### 64-thread chunk carry bug (FIXED — April 2025, AIOSS-4672)

**File**: `align/src/gpu/ksw2_extd2_gpu.cpp`

**Symptom**: Alignment scores for reads spanning multiple 64-thread chunks were wrong.

**Root cause**: After writing updated values to `x[tid]`, `x2[tid]`, `v[tid]` for the current diagonal, the code passed those new values (not the prior-diagonal boundary values) as carry into the next chunk. This read current-diagonal boundary values via `__shfl(x_new, last_lane)` when it should read prior-diagonal values.

**Fix**: Save prior-diagonal boundary values **before** any writes using `__shfl(x[tid], last_lane)`, then use those saved values as carry at the end of the diagonal loop.

---

## Known Issues

- **hg00438 dataset**: GPU chaining produces non-deterministic chain counts (7731/7733/7861 across runs) that diverge from the CPU baseline. This is a known open issue originating in GPU chaining, not alignment.
- **GPU chain DP divergence**: 0.3–7.2% of queries produce different chain scores than CPU across presets, cascading into different chain counts/compositions.
- **Fixed overhead regression**: AMD fork adds ~100s overhead vs ~45s baseline (HIP init, GPU worker pool, device alloc).
- **`gpu_both` intermittent crash** (`amd-integration-2.24`): The combined `--gpu-chain --gpu-align` mode crashes intermittently on some reads/presets. This is a known product bug tracked separately. The nightly CI pipeline handles it gracefully: `benchmark_job.sh` treats `gpu_both` failures as non-fatal and still stages all other mode results (cpu_t1, cpu_t3, gpu_chain, gpu_align). The `gpu_both` row will simply be absent or partial in the history for affected runs.

## PR Requirements

Every PR commit message must include: ticket number, what changed, why it was needed, and how it was tested. See `.github/PULL_REQUEST_TEMPLATE.md`.
