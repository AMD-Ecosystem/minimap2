#!/usr/bin/env bash
# SLURM job: run minimap2 benchmarks on a GPU node and stage results.
#
# Args (passed via --export):
#   MM2_REPO_DIR   - checkout of amd-integration-2.24 (binary already built by build_job)
#   MM2_PLATFORM   - platform label: "mi300x" or "mi355x"
#   MM2_GPU_ARCH   - build preset arch: "gfx942" or "gfx950"
#   MM2_RUN_TAG    - timestamp string used to name the output staging dir
#
# Submitted by: scripts/perf_ci/submit.sh
# Dependency:   build_job (afterok)
#
#SBATCH --job-name=mm2-bench
#SBATCH --output=/scratch/users/rocm-ls/minimap2/perf_ci_logs/bench_%x_%j.log
#SBATCH --error=/scratch/users/rocm-ls/minimap2/perf_ci_logs/bench_%x_%j.log
#SBATCH --time=04:00:00
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=8

set -euo pipefail

REPO_DIR="${MM2_REPO_DIR:-/home/AMD/souchatt/work/minimap2}"
PLATFORM="${MM2_PLATFORM:?MM2_PLATFORM not set}"
GPU_ARCH="${MM2_GPU_ARCH:?MM2_GPU_ARCH not set}"
RUN_TAG="${MM2_RUN_TAG:?MM2_RUN_TAG not set}"

# Shared filesystem paths
SHARED_INPUT="/scratch/users/rocm-ls/minimap2/input"
SHARED_STAGING="/scratch/users/rocm-ls/minimap2/perf_ci_output/${RUN_TAG}/${PLATFORM}"
UPSTREAM_BINARY="${MM2_UPSTREAM_BINARY:-/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24}"

# Local (node-local) temp — fast I/O for benchmarks
LOCAL_DIR="/tmp/mm2_bench_${SLURM_JOB_ID}"
LOCAL_INPUT="$LOCAL_DIR/input"
LOCAL_OUTPUT="$LOCAL_DIR/output"

AMD_BINARY="$REPO_DIR/out/release-${GPU_ARCH}/build/bin/minimap2"
GPU_CFG="$REPO_DIR/configs/gpu_config.json"
SCRIPTS="$REPO_DIR/scripts"

PRESETS=("map-hifi" "map-pb" "map-ont")
N_TIMING_RUNS=5
N_THREADS=3

declare -A PRESET_QUERY
PRESET_QUERY["map-hifi"]="map-hifi/HG02486.m64076_200211_192227.dc.q20.fastq"
PRESET_QUERY["map-pb"]="map-pb/m141224_220915_42177.subreads.fasta"
PRESET_QUERY["map-ont"]="map-ont/10_10_23_R1041_HPRC_NA18565_1_dorado0.6.0_sup4.3.0_5mCG_5hmCG.fastq"

cleanup() { rm -rf "$LOCAL_DIR"; }
trap cleanup EXIT

echo "=== minimap2 benchmark job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Node: $(hostname)"
echo "Platform: $PLATFORM  arch: $GPU_ARCH"
echo "AMD binary: $AMD_BINARY"
echo "Local temp: $LOCAL_DIR"

# Verify GPU is visible
rocm-smi --showid 2>/dev/null || true

# ── Copy input data to local storage ────────────────────────────────────────
echo ""
echo "--- Copying input data to local storage ---"
mkdir -p "$LOCAL_INPUT" "$LOCAL_OUTPUT" "$SHARED_STAGING"
mkdir -p "$SHARED_STAGING"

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
    outdir="$LOCAL_OUTPUT/amd/${preset//:/_}"
    mkdir -p "$outdir"

    echo ""
    echo "  [$preset] AMD fork — all modes ..."
    python3 "$SCRIPTS/generate_all_mode_benchmark_data.py" \
        --ref "$LOCAL_INPUT/ref.fa" \
        --query "$LOCAL_INPUT/$qfile" \
        --binary "$AMD_BINARY" \
        --skip-build \
        -B "$preset" \
        -n "$N_TIMING_RUNS" \
        -t "$N_THREADS" \
        --gpu-cfg "$GPU_CFG" \
        --export-json \
        -o "$outdir"
done

# ── Upstream baseline benchmarks (if binary available) ───────────────────────
if [[ -x "$UPSTREAM_BINARY" ]]; then
    echo ""
    echo "--- Running upstream v2.24 baseline (cpu_t1 only) ---"

    for preset in "${PRESETS[@]}"; do
        qfile="${PRESET_QUERY[$preset]}"
        outdir="$LOCAL_OUTPUT/upstream/${preset//:/_}"
        mkdir -p "$outdir"

        echo ""
        echo "  [$preset] upstream baseline ..."
        python3 "$SCRIPTS/generate_all_mode_benchmark_data.py" \
            --ref "$LOCAL_INPUT/ref.fa" \
            --query "$LOCAL_INPUT/$qfile" \
            --binary "$UPSTREAM_BINARY" \
            --skip-build \
            -B "$preset" \
            --modes cpu_t1 \
            -n "$N_TIMING_RUNS" \
            -t 1 \
            --skip-gpu \
            --export-json \
            -o "$outdir"
    done
else
    echo ""
    echo "WARNING: Upstream binary not found at $UPSTREAM_BINARY — skipping baseline run."
    echo "  Build it once from upstream_v2.24_with_benchmarking and place at:"
    echo "  $UPSTREAM_BINARY"
fi

# ── Copy results to shared staging ──────────────────────────────────────────
echo ""
echo "--- Copying results to shared staging: $SHARED_STAGING ---"
cp -r "$LOCAL_OUTPUT/." "$SHARED_STAGING/"

# Record the source commit so publish_job can write it to benchmark_history.json
git -C "$REPO_DIR" rev-parse --short HEAD > "$SHARED_STAGING/source_commit.txt"
git -C "$REPO_DIR" rev-parse --abbrev-ref HEAD > "$SHARED_STAGING/source_branch.txt"

echo ""
echo "Benchmark job complete: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "Results staged at: $SHARED_STAGING"
