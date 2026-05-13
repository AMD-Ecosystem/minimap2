#!/usr/bin/env bash
# SLURM job: run minimap2 benchmarks on a GPU node, compare against baseline,
# and stage results for publish_job.
#
# Args (passed via --export from submit.sh):
#   MM2_REPO_DIR   - per-run clone of amd-integration-2.24 (built by build_job)
#   MM2_PLATFORM   - platform label: "mi300x" or "mi355x"
#   MM2_GPU_ARCH   - build preset arch: "gfx942" or "gfx950"
#   MM2_RUN_TAG    - timestamp string used to name the output staging dir
#
# NOTE: This job must be submitted with a GPU GRES constraint, e.g.:
#   --gres=gpu:gfx942-mi300x:1
# Running without a GPU will cause the AMD binary to fail at HIP init.
#
# Submitted by: scripts/perf_ci/submit.sh
# Dependency:   build_job (afterok)
#
#SBATCH --job-name=mm2-bench
#SBATCH --output=/scratch/users/rocm-ls/logs/bench_%x_%j.log
#SBATCH --error=/scratch/users/rocm-ls/logs/bench_%x_%j.log
#SBATCH --time=08:00:00
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=8

set -euo pipefail

REPO_DIR="${MM2_REPO_DIR:?MM2_REPO_DIR not set}"
PLATFORM="${MM2_PLATFORM:?MM2_PLATFORM not set}"
GPU_ARCH="${MM2_GPU_ARCH:?MM2_GPU_ARCH not set}"
RUN_TAG="${MM2_RUN_TAG:?MM2_RUN_TAG not set}"

# When MM2_PRESET is set (submit.sh parallel mode), run only that preset.
# When unset, run all three presets sequentially (manual/debug fallback).
SINGLE_PRESET="${MM2_PRESET:-}"

# Shared filesystem paths (overridable via env so the pipeline can run from
# /home when /scratch is unavailable — set MM2_SHARED_INPUT and MM2_OUTPUT_DIR
# in submit.sh's COMMON_EXPORT when redirecting away from /scratch).
SHARED_INPUT="${MM2_SHARED_INPUT:-/scratch/users/rocm-ls/minimap2/input}"
SHARED_STAGING="${MM2_OUTPUT_DIR:-/scratch/users/rocm-ls/minimap2/perf_ci_output}/${RUN_TAG}/${PLATFORM}"
UPSTREAM_BINARY="${MM2_UPSTREAM_BINARY:-/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24}"

# Local (node-local) temp — fast I/O for benchmarks
LOCAL_DIR="/tmp/mm2_bench_${SLURM_JOB_ID}"
LOCAL_INPUT="$LOCAL_DIR/input"
LOCAL_OUTPUT="$LOCAL_DIR/output"

AMD_BINARY="$REPO_DIR/out/release-${GPU_ARCH}/build/bin/minimap2"
GPU_CFG="$REPO_DIR/configs/gpu_config.json"
# Use the pipeline checkout's scripts — they may be newer than the cloned
# source branch and are always compatible with this benchmark_job.sh.
PIPELINE_DIR="${MM2_PIPELINE_DIR:-$REPO_DIR}"
SCRIPTS="$PIPELINE_DIR/scripts"

ALL_PRESETS=("map-hifi" "map-pb" "map-ont")
if [[ -n "$SINGLE_PRESET" ]]; then
    PRESETS=("$SINGLE_PRESET")
    echo "Single-preset mode: $SINGLE_PRESET"
else
    PRESETS=("${ALL_PRESETS[@]}")
    echo "Multi-preset mode: ${ALL_PRESETS[*]}"
fi
N_TIMING_RUNS=5
N_THREADS=3

declare -A PRESET_QUERY
PRESET_QUERY["map-hifi"]="map-hifi/HG02486.m64076_200211_192227.dc.q20.fastq"
PRESET_QUERY["map-pb"]="map-pb/m141224_220915_42177.subreads.fasta"
PRESET_QUERY["map-ont"]="map-ont/10_10_23_R1041_HPRC_NA18565_1_dorado0.6.0_sup4.3.0_5mCG_5hmCG.fastq"

# stage_results: copy whatever has been produced so far to shared staging.
# Called both on normal exit (via EXIT trap) and on SIGTERM (SLURM time limit).
# This ensures partial results are always preserved even if the job is killed.
stage_results() {
    echo "--- Copying results to shared staging (may be partial): $SHARED_STAGING ---"
    mkdir -p "$SHARED_STAGING"
    cp -r "$LOCAL_OUTPUT/." "$SHARED_STAGING/" 2>/dev/null || true
    git -C "$REPO_DIR" rev-parse --short HEAD > "$SHARED_STAGING/source_commit.txt" 2>/dev/null || true
    git -C "$REPO_DIR" rev-parse --abbrev-ref HEAD > "$SHARED_STAGING/source_branch.txt" 2>/dev/null || true
    echo "Staging done: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
}
cleanup() {
    stage_results
    rm -rf "$LOCAL_DIR"
}
trap cleanup EXIT
# SIGTERM is sent by SLURM ~30s before hard kill at time limit.
# Stage whatever results exist, then let the EXIT trap also run cleanup.
trap 'echo "SIGTERM received (time limit approaching) — staging partial results"; stage_results' TERM

echo "=== minimap2 benchmark job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Node: $(hostname)"
echo "Platform: $PLATFORM  arch: $GPU_ARCH"
echo "AMD binary: $AMD_BINARY"
echo "Local temp: $LOCAL_DIR"

# Verify AMD binary exists — catch build failures early with a clear message.
if [[ ! -x "$AMD_BINARY" ]]; then
    echo "ERROR: AMD binary not found or not executable: $AMD_BINARY" >&2
    echo "  Did build_job complete successfully?" >&2
    exit 1
fi

# Verify GPU is visible (warning-only — rocm-smi may not be in PATH on all nodes).
rocm-smi --showid 2>/dev/null || echo "WARNING: rocm-smi not available, cannot verify GPU"

# ── Copy input data to local storage ────────────────────────────────────────
echo ""
echo "--- Copying input data to local storage ---"
mkdir -p "$LOCAL_INPUT" "$LOCAL_OUTPUT" "$SHARED_STAGING"

# Reference genome (shared across all presets — largest file, copy once)
echo "  Copying ref.fa (3 GB) ..."
cp "$SHARED_INPUT/preset_data/ref.fa" "$LOCAL_INPUT/ref.fa"

# 1% subset query files for each preset
for preset in "${PRESETS[@]}"; do
    qfile="${PRESET_QUERY[$preset]}"
    dest_dir="$LOCAL_INPUT/$(dirname "$qfile")"
    mkdir -p "$dest_dir"
    echo "  Copying $preset query ..."
    cp "$SHARED_INPUT/preset_data_1pct/$qfile" "$LOCAL_INPUT/$qfile"
done

echo "Input copy done: $(date -u +%Y-%m-%dT%H:%M:%SZ)"

# ── AMD fork benchmarks ──────────────────────────────────────────────────────
echo ""
echo "--- Running AMD fork benchmarks ---"

for preset in "${PRESETS[@]}"; do
    qfile="${PRESET_QUERY[$preset]}"
    outdir="$LOCAL_OUTPUT/amd/$preset"
    mkdir -p "$outdir"

    echo ""
    echo "  [$preset] AMD fork — all modes except gpu_both variants ..."
    # gpu_both has a known intermittent crash on amd-integration-2.24 — excluded.
    # Mode names: amd-integration-2.24 uses cpu_mt/gpu_chain/gpu_align (pre-PR#59).
    # gpu_chain_t1/gpu_align_t1 are post-PR#59 names not yet on this branch;
    # they are intentionally omitted until PR#59 merges.
    python3 "$SCRIPTS/generate_all_mode_benchmark_data.py" \
        --ref "$LOCAL_INPUT/ref.fa" \
        --query "$LOCAL_INPUT/$qfile" \
        --binary "$AMD_BINARY" \
        --skip-build \
        -p "$preset" \
        -n "$N_TIMING_RUNS" \
        -t "$N_THREADS" \
        --gpu-cfg "$GPU_CFG" \
        --export-json \
        --modes cpu_mt cpu_t1 gpu_chain gpu_align \
        -o "$outdir" \
        || echo "  WARNING: [$preset] benchmark exited non-zero (some modes may have failed — results still staged)"
done

# ── Upstream baseline benchmarks (if binary available) ───────────────────────
if [[ -x "$UPSTREAM_BINARY" ]]; then
    echo ""
    echo "--- Running upstream v2.24 baseline (cpu_t1 only) ---"

    for preset in "${PRESETS[@]}"; do
        qfile="${PRESET_QUERY[$preset]}"
        outdir="$LOCAL_OUTPUT/upstream/$preset"
        mkdir -p "$outdir"

        echo ""
        echo "  [$preset] upstream baseline ..."
        python3 "$SCRIPTS/generate_all_mode_benchmark_data.py" \
            --ref "$LOCAL_INPUT/ref.fa" \
            --query "$LOCAL_INPUT/$qfile" \
            --binary "$UPSTREAM_BINARY" \
            --skip-build \
            -p "$preset" \
            --modes cpu_t1 \
            -n "$N_TIMING_RUNS" \
            -t 1 \
            --skip-gpu \
            --export-json \
            -o "$outdir" \
            || echo "  WARNING: [$preset] upstream baseline exited non-zero"
    done
else
    echo ""
    echo "WARNING: Upstream binary not found at $UPSTREAM_BINARY — skipping baseline run."
    echo "  Build it once from upstream_v2.24_with_benchmarking and place at:"
    echo "  $UPSTREAM_BINARY"
fi

# ── Correctness comparison (AMD modes vs upstream baseline) ──────────────────
# For each preset and AMD mode, compare intermediate JSON outputs (seeds/chains/alignments)
# and timing against the upstream cpu_t1 baseline.  Results are exported as
# comparison_summary.json in staging so publish_job can include pass/fail in the history.
echo ""
echo "--- Running correctness comparison ---"

COMPARE_SCRIPT="$SCRIPTS/compare_benchmark_data.py"
COMPARE_DIR="$LOCAL_OUTPUT/comparison"
mkdir -p "$COMPARE_DIR"

comparison_ok=true
any_comparison_ran=false

for preset in "${PRESETS[@]}"; do
    baseline_dir="$LOCAL_OUTPUT/upstream/$preset/cpu_t1"
    amd_base="$LOCAL_OUTPUT/amd/$preset"

    if [[ ! -d "$baseline_dir" ]]; then
        echo "  [$preset] Skipping comparison — no upstream baseline (binary missing?)"
        continue
    fi

    preset_compare_dir="$COMPARE_DIR/$preset"
    mkdir -p "$preset_compare_dir"

    # Collect all AMD mode subdirectories to compare in one invocation.
    mode_dirs=()
    mode_labels=()
    for mode_dir in "$amd_base"/*/; do
        [[ -d "$mode_dir" ]] || continue
        mode_name="$(basename "$mode_dir")"
        mode_dirs+=("$mode_dir")
        mode_labels+=("$mode_name")
    done

    if [[ ${#mode_dirs[@]} -eq 0 ]]; then
        echo "  [$preset] WARNING: no AMD mode subdirectories found, skipping comparison"
        continue
    fi

    echo "  [$preset] Comparing ${#mode_dirs[@]} AMD modes against upstream baseline ..."
    any_comparison_ran=true
    python3 "$COMPARE_SCRIPT" \
        "$baseline_dir" \
        "${mode_dirs[@]}" \
        --labels "${mode_labels[@]}" \
        --no-color \
        -o "$preset_compare_dir/comparison.json" \
        || { echo "  [$preset] WARNING: comparison script exited non-zero (mismatches found)"; comparison_ok=false; }
done

# Write comparison status so publish_job can aggregate pass/fail per preset.
# In single-preset mode each job writes to comparison/<preset>/status.txt to
# avoid a race when 3 jobs stage to the same SHARED_STAGING concurrently.
# In multi-preset (sequential) mode fall back to the legacy top-level file.
if [[ -n "$SINGLE_PRESET" ]]; then
    status_file="$COMPARE_DIR/$SINGLE_PRESET/status.txt"
else
    status_file="$COMPARE_DIR/status.txt"
fi
if ! $any_comparison_ran; then
    echo "skipped" > "$status_file"
elif $comparison_ok; then
    echo "comparison_passed" > "$status_file"
else
    echo "comparison_failed" > "$status_file"
fi

echo "Comparison done: $(date -u +%Y-%m-%dT%H:%M:%SZ)"

echo ""
echo "Benchmark job complete: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "Results will be staged by EXIT trap."
# Staging is handled by the cleanup() EXIT trap, which also runs on normal exit.
# This ensures results are copied even if the job is killed by SLURM time limit.
