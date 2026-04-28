#!/usr/bin/env bash
# Cron entry point: submit the minimap2 performance CI pipeline to SLURM.
#
# Pipeline:
#   build_job (CPUONLY) — pulls latest amd-integration-2.24, builds gfx942+gfx950
#     └── benchmark_job mi300x  ─┐
#     └── benchmark_job mi355x  ─┤ (parallel, after build)
#                                └── publish_job (afterany — runs even on bench failure)
#
# Two directories involved:
#   REPO_DIR  - checkout of amd-integration-2.24 (source code + these scripts)
#   DATA_DIR  - checkout of perf-tracking-dashboard (benchmark_history.json + dashboard)
#
# Cron example (nightly at 02:03 on ctr2-alola-login-03):
#   3 2 * * * MM2_REPO_DIR=... MM2_DATA_DIR=... \
#     .../scripts/perf_ci/submit.sh \
#     >>/scratch/users/rocm-ls/logs/mm2_perf_ci.cron.$(date +\%d).log 2>&1
#
# Prerequisites:
#   - SSH key auth to GitHub (for git push in publish_job)
#   - Upstream baseline binary at MM2_UPSTREAM_BINARY (optional; built once manually)

set -euo pipefail

REPO_DIR="${MM2_REPO_DIR:-/home/AMD/souchatt/work/minimap2}"
DATA_DIR="${MM2_DATA_DIR:-/home/AMD/souchatt/work/minimap2-perf-tracking}"
LOG_DIR="${MM2_LOG_DIR:-/scratch/users/rocm-ls/logs}"
SCRIPTS="$REPO_DIR/scripts/perf_ci"

UPSTREAM_BINARY="${MM2_UPSTREAM_BINARY:-/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24}"

RUN_TAG="$(date -u +%Y%m%dT%H%M%SZ)"

mkdir -p "$LOG_DIR"

echo "=== Submitting minimap2 perf CI: $RUN_TAG ==="
echo "Source repo: $REPO_DIR"
echo "Data repo:   $DATA_DIR"

COMMON_EXPORT="MM2_REPO_DIR=${REPO_DIR},MM2_DATA_DIR=${DATA_DIR},MM2_RUN_TAG=${RUN_TAG},MM2_UPSTREAM_BINARY=${UPSTREAM_BINARY}"

# ── Step 1: Build (CPU-only node, pulls latest amd-integration-2.24) ─────────
BUILD_JOB=$(sbatch \
    --parsable \
    --export="${COMMON_EXPORT}" \
    "$SCRIPTS/build_job.sh")
echo "Build job: $BUILD_JOB"

# ── Step 2a: MI300X benchmark ─────────────────────────────────────────────────
MI300X_JOB=$(sbatch \
    --parsable \
    --dependency="afterok:${BUILD_JOB}" \
    --job-name="mm2-bench-mi300x" \
    --gres="gpu:gfx942-mi300x:1" \
    --export="${COMMON_EXPORT},MM2_PLATFORM=mi300x,MM2_GPU_ARCH=gfx942" \
    "$SCRIPTS/benchmark_job.sh")
echo "MI300X benchmark job: $MI300X_JOB"

# ── Step 2b: MI355X benchmark ─────────────────────────────────────────────────
MI355X_JOB=$(sbatch \
    --parsable \
    --dependency="afterok:${BUILD_JOB}" \
    --job-name="mm2-bench-mi355x" \
    --gres="gpu:gfx950-mi355x:1" \
    --export="${COMMON_EXPORT},MM2_PLATFORM=mi355x,MM2_GPU_ARCH=gfx950" \
    "$SCRIPTS/benchmark_job.sh")
echo "MI355X benchmark job: $MI355X_JOB"

# ── Step 3: Publish (afterany — skips missing platforms, never blocks) ────────
PUBLISH_JOB=$(sbatch \
    --parsable \
    --dependency="afterany:${MI300X_JOB}:${MI355X_JOB}" \
    --prefer=CPUONLY \
    --export="${COMMON_EXPORT}" \
    "$SCRIPTS/publish_job.sh")
echo "Publish job: $PUBLISH_JOB"

echo ""
echo "Pipeline submitted. Monitor with:"
echo "  squeue -u \$USER"
echo "  tail -f $LOG_DIR/build_${BUILD_JOB}.log"
echo "  tail -f $LOG_DIR/bench_mm2-bench-mi300x_${MI300X_JOB}.log"
echo "  tail -f $LOG_DIR/bench_mm2-bench-mi355x_${MI355X_JOB}.log"
echo "  tail -f $LOG_DIR/publish_${PUBLISH_JOB}.log"
