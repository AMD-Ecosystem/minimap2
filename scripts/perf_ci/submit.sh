#!/usr/bin/env bash
# Cron entry point: submit the minimap2 performance CI pipeline to SLURM.
#
# Pipeline:
#   build_job (CPUONLY) — clones amd-integration-2.24 fresh, builds gfx942+gfx950
#     ├── bench mi300x map-hifi ─┐
#     ├── bench mi300x map-pb   ─┤
#     ├── bench mi300x map-ont  ─┤ (6 parallel bench jobs after build)
#     ├── bench mi355x map-hifi ─┤
#     ├── bench mi355x map-pb   ─┤
#     └── bench mi355x map-ont  ─┴── publish_job (afterany all 6)
#
# Two repositories involved:
#   CLONE_DIR (= MM2_REPO_DIR) - fresh per-run clone of amd-integration-2.24 (source + scripts)
#   DATA_DIR                   - checkout of perf-tracking-dashboard (benchmark_history.json + dashboard)
#
# The clone is written to a per-run scratch directory so each nightly run is hermetically
# isolated from developer activity on shared checkouts.  publish_job cleans it up after
# results are published.
#
# Cron example (nightly at 02:03 on ctr2-alola-login-03):
#   3 2 * * * MM2_DATA_DIR=... \
#     .../scripts/perf_ci/submit.sh \
#     >>/scratch/users/rocm-ls/logs/mm2_perf_ci.cron.$(date +\%d).log 2>&1
#
# Prerequisites:
#   - SSH key auth to GitHub (for git push in publish_job)
#   - Upstream baseline binary at MM2_UPSTREAM_BINARY (optional; built once manually)

set -euo pipefail

# Where benchmark history and dashboard live (a separate git checkout).
DATA_DIR="${MM2_DATA_DIR:-/scratch/users/rocm-ls/minimap2/perf-tracking}"

# Remote to clone source from.
MM2_REMOTE="${MM2_REMOTE:-git@github.com:AMD-AIOSS/minimap2.git}"
MM2_BRANCH="${MM2_BRANCH:-amd-integration-2.24}"

LOG_DIR="${MM2_LOG_DIR:-/scratch/users/rocm-ls/logs}"

UPSTREAM_BINARY="${MM2_UPSTREAM_BINARY:-/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24}"

# Input data root (ref.fa + preset_data_1pct/).
# Override via MM2_SHARED_INPUT when /scratch is unavailable.
SHARED_INPUT="${MM2_SHARED_INPUT:-/scratch/users/rocm-ls/minimap2/input}"

# Root directory for per-run staging output (perf_ci_output/<RUN_TAG>/).
# Override via MM2_OUTPUT_DIR when /scratch is unavailable.
OUTPUT_DIR="${MM2_OUTPUT_DIR:-/scratch/users/rocm-ls/minimap2/perf_ci_output}"

# ── Auto-update the pipeline scripts checkout (this repo) ────────────────────
# The cron calls submit.sh from a stable long-lived checkout at
#   /scratch/users/rocm-ls/minimap2/pipeline/
# Pull the latest scripts before submitting so that any changes merged to
# MM2_BRANCH are picked up automatically.  --ff-only is intentional: if the
# local checkout has diverged (e.g. manual edits) the update fails loudly
# rather than silently creating a merge commit.
PIPELINE_DIR="$(cd "$(dirname "$0")/../.." && pwd)"
PIPELINE_BRANCH="$(git -C "$PIPELINE_DIR" rev-parse --abbrev-ref HEAD)"
echo "--- Auto-updating pipeline scripts: $PIPELINE_DIR (branch: $PIPELINE_BRANCH) ---"
git -C "$PIPELINE_DIR" fetch origin
git -C "$PIPELINE_DIR" merge --ff-only "origin/${PIPELINE_BRANCH}" \
    || { echo "ERROR: pipeline checkout cannot be fast-forwarded — resolve manually at $PIPELINE_DIR"; exit 1; }
echo "Pipeline scripts at: $(git -C "$PIPELINE_DIR" rev-parse --short HEAD)"

# ── Auto-update the data repo (perf-tracking-dashboard) ──────────────────────
# publish_job.sh also does a reset --hard, but pulling here catches obvious
# problems (e.g. SSH key issues) before we've submitted any SLURM jobs.
echo "--- Auto-updating data repo: $DATA_DIR ---"
git -C "$DATA_DIR" fetch origin
git -C "$DATA_DIR" merge --ff-only origin/perf-tracking-dashboard \
    || { echo "WARNING: data repo cannot be fast-forwarded — publish_job will reset --hard anyway"; }

# ── Commit-dedup check ────────────────────────────────────────────────────────
# Resolve the current HEAD of the source branch without cloning (ls-remote).
# If benchmark_history.json already contains a record for that commit + platform,
# skip the run to avoid wasting GPU node hours on repeated commits.
# Pass --force to override (e.g. for a rerun after a failed publish).
FORCE_RUN="${MM2_FORCE_RUN:-0}"
SOURCE_COMMIT=$(git ls-remote "$MM2_REMOTE" "refs/heads/$MM2_BRANCH" 2>/dev/null | awk '{print substr($1,1,7)}')
if [[ -n "$SOURCE_COMMIT" && "$FORCE_RUN" != "1" ]]; then
    HISTORY_FILE="$DATA_DIR/dashboard/benchmark_history.json"
    if [[ -f "$HISTORY_FILE" ]]; then
        EXISTING=$(python3 - <<EOF
import json, sys
with open("$HISTORY_FILE") as f:
    h = json.load(f)
runs = h.get("runs", [])
commit = "$SOURCE_COMMIT"
match = [r for r in runs if r.get("git_commit","").startswith(commit) or commit.startswith(r.get("git_commit",""))]
print("yes" if match else "no")
EOF
        )
        if [[ "$EXISTING" == "yes" ]]; then
            echo "SKIP: commit $SOURCE_COMMIT already in benchmark_history.json."
            echo "  Set MM2_FORCE_RUN=1 to rerun anyway."
            exit 0
        fi
    fi
    echo "Source commit: $SOURCE_COMMIT (not yet in history — proceeding)"
else
    [[ "$FORCE_RUN" == "1" ]] && echo "MM2_FORCE_RUN=1: skipping dedup check" || true
fi

RUN_TAG="$(date -u +%Y%m%dT%H%M%SZ)"

# Per-run clone directory — built fresh by build_job, consumed by benchmark_jobs,
# deleted by publish_job.  Using a tagged subdir prevents concurrent runs from
# clobbering each other.
# MM2_BUILDS_DIR can override the root (e.g. when /scratch is unavailable).
BUILDS_DIR="${MM2_BUILDS_DIR:-/scratch/users/rocm-ls/minimap2/builds}"
CLONE_DIR="${BUILDS_DIR}/${RUN_TAG}"

PRESETS=("map-hifi" "map-pb" "map-ont")

mkdir -p "$LOG_DIR"

echo "=== Submitting minimap2 perf CI: $RUN_TAG ==="
echo "Remote:    $MM2_REMOTE  branch: $MM2_BRANCH"
echo "Clone dir: $CLONE_DIR"
echo "Data repo: $DATA_DIR"

DATASET_SUBDIR="${MM2_DATASET:-preset_data_1pct}"

COMMON_EXPORT="MM2_REPO_DIR=${CLONE_DIR},MM2_DATA_DIR=${DATA_DIR},MM2_RUN_TAG=${RUN_TAG},MM2_UPSTREAM_BINARY=${UPSTREAM_BINARY},MM2_REMOTE=${MM2_REMOTE},MM2_BRANCH=${MM2_BRANCH},MM2_PIPELINE_DIR=${PIPELINE_DIR},MM2_SHARED_INPUT=${SHARED_INPUT},MM2_OUTPUT_DIR=${OUTPUT_DIR},MM2_DATASET=${DATASET_SUBDIR}"

# MI355X nodes are in Austin CCS; they cannot access /home NFS but CAN access /scratch.
# These overrides route MI355X jobs to /scratch paths that are Austin-accessible.
# /scratch/users/rocm-ls/minimap2/input/preset_data_1pct/ has the required 1% query files.
MI355X_SCRATCH_INPUT="${MM2_MI355X_SHARED_INPUT:-/scratch/users/rocm-ls/minimap2/input}"
MI355X_SCRATCH_OUTPUT="${MM2_MI355X_OUTPUT_DIR:-/scratch/users/rocm-ls/minimap2/perf_ci_output}"
MI355X_SCRATCH_LOG="${MM2_MI355X_LOG_DIR:-/scratch/users/rocm-ls/logs}"
# The build artifacts (REPO_DIR) are also on /home — MI355X cannot read them from /scratch.
# build_job.sh writes the per-run clone to BUILDS_DIR; MI355X needs its own scratch clone path.
MI355X_SCRATCH_BUILDS="${MM2_MI355X_BUILDS_DIR:-/scratch/users/rocm-ls/minimap2/builds}"
MI355X_CLONE_DIR="${MI355X_SCRATCH_BUILDS}/${RUN_TAG}"
MI355X_UPSTREAM_BINARY="${MM2_MI355X_UPSTREAM_BINARY:-/scratch/users/rocm-ls/minimap2/bin/minimap2-upstream-v2.24}"

MI355X_EXPORT="MM2_REPO_DIR=${MI355X_CLONE_DIR},MM2_DATA_DIR=${DATA_DIR},MM2_RUN_TAG=${RUN_TAG},MM2_UPSTREAM_BINARY=${MI355X_UPSTREAM_BINARY},MM2_REMOTE=${MM2_REMOTE},MM2_BRANCH=${MM2_BRANCH},MM2_PIPELINE_DIR=${PIPELINE_DIR},MM2_SHARED_INPUT=${MI355X_SCRATCH_INPUT},MM2_OUTPUT_DIR=${MI355X_SCRATCH_OUTPUT}"

mkdir -p "$MI355X_SCRATCH_LOG" 2>/dev/null || true

# ── Step 1: Build (CPU-only node, clones latest amd-integration-2.24) ────────
# build_job.sh writes to MM2_REPO_DIR (= CLONE_DIR on /home).
# A separate MI355X build into MI355X_CLONE_DIR on /scratch is submitted in parallel.
BUILD_JOB=$(sbatch \
    --parsable \
    --output="${LOG_DIR}/build_%j.log" \
    --error="${LOG_DIR}/build_%j.log" \
    --export="${COMMON_EXPORT}" \
    "$(dirname "$0")/build_job.sh")
echo "Build job (MI300X, /home): $BUILD_JOB"

# ── Step 1b: Parallel build for MI355X (writes to /scratch) ──────────────────
MI355X_BUILD_JOB=$(sbatch \
    --parsable \
    --output="${MI355X_SCRATCH_LOG}/build_mi355x_%j.log" \
    --error="${MI355X_SCRATCH_LOG}/build_mi355x_%j.log" \
    --export="${MI355X_EXPORT}" \
    "$(dirname "$0")/build_job.sh")
echo "Build job (MI355X, /scratch): $MI355X_BUILD_JOB"

# ── Step 2a: MI300X benchmark jobs (one per preset, run in parallel) ──────────
declare -A MI300X_BENCH_JOBS
for preset in "${PRESETS[@]}"; do
    job_id=$(sbatch \
        --parsable \
        --dependency="afterok:${BUILD_JOB}" \
        --time=03:00:00 \
        --job-name="mm2-bench-mi300x-${preset}" \
        --gres="gpu:gfx942-mi300x:1" \
        --output="${LOG_DIR}/bench_mm2-bench-mi300x-${preset}_%j.log" \
        --error="${LOG_DIR}/bench_mm2-bench-mi300x-${preset}_%j.log" \
        --export="${COMMON_EXPORT},MM2_PLATFORM=mi300x,MM2_GPU_ARCH=gfx942,MM2_PRESET=${preset}" \
        "$(dirname "$0")/benchmark_job.sh")
    MI300X_BENCH_JOBS["$preset"]="$job_id"
    echo "MI300X bench job [$preset]: $job_id"
done

# ── Step 2b: MI355X benchmark jobs (one per preset, Austin CCS /scratch) ──────
# MI355X nodes do not mount /home. Both the build artifacts (REPO_DIR) and all
# I/O paths must be on /scratch, which is accessible from Austin. A separate
# build job (Step 1b) writes the clone to MI355X_CLONE_DIR on /scratch.
declare -A MI355X_BENCH_JOBS
for preset in "${PRESETS[@]}"; do
    job_id=$(sbatch \
        --parsable \
        --dependency="afterok:${MI355X_BUILD_JOB}" \
        --time=03:00:00 \
        --job-name="mm2-bench-mi355x-${preset}" \
        --gres="gpu:gfx950-mi355x:1" \
        --output="${MI355X_SCRATCH_LOG}/bench_mm2-bench-mi355x-${preset}_%j.log" \
        --error="${MI355X_SCRATCH_LOG}/bench_mm2-bench-mi355x-${preset}_%j.log" \
        --export="${MI355X_EXPORT},MM2_PLATFORM=mi355x,MM2_GPU_ARCH=gfx950,MM2_PRESET=${preset}" \
        "$(dirname "$0")/benchmark_job.sh")
    MI355X_BENCH_JOBS["$preset"]="$job_id"
    echo "MI355X bench job [$preset]: $job_id"
done

# ── Step 3: Publish (afterany — skips missing platforms/presets, never blocks) ─
ALL_BENCH_IDS=""
for preset in "${PRESETS[@]}"; do
    ALL_BENCH_IDS="${ALL_BENCH_IDS:+${ALL_BENCH_IDS}:}${MI300X_BENCH_JOBS[$preset]}"
done
for preset in "${PRESETS[@]}"; do
    ALL_BENCH_IDS="${ALL_BENCH_IDS}:${MI355X_BENCH_JOBS[$preset]}"
done
PUBLISH_JOB=$(sbatch \
    --parsable \
    --dependency="afterany:${ALL_BENCH_IDS}" \
    --prefer=CPUONLY \
    --output="${LOG_DIR}/publish_%j.log" \
    --error="${LOG_DIR}/publish_%j.log" \
    --export="${COMMON_EXPORT}" \
    "$(dirname "$0")/publish_job.sh")
echo "Publish job: $PUBLISH_JOB"

echo ""
echo "Pipeline submitted. Monitor with:"
echo "  squeue -u \$USER"
echo "  tail -f ${LOG_DIR}/build_${BUILD_JOB}.log"
echo "  tail -f ${MI355X_SCRATCH_LOG}/build_mi355x_${MI355X_BUILD_JOB}.log"
for preset in "${PRESETS[@]}"; do
    echo "  tail -f ${LOG_DIR}/bench_mm2-bench-mi300x-${preset}_${MI300X_BENCH_JOBS[$preset]}.log"
done
for preset in "${PRESETS[@]}"; do
    echo "  tail -f ${MI355X_SCRATCH_LOG}/bench_mm2-bench-mi355x-${preset}_${MI355X_BENCH_JOBS[$preset]}.log"
done
echo "  tail -f ${LOG_DIR}/publish_${PUBLISH_JOB}.log"

# ── Write .jobs file for monitor_pipeline.py ─────────────────────────────────
JOBS_FILE="${LOG_DIR}/${RUN_TAG}.jobs"
{
    cat <<EOF
RUN_TAG=${RUN_TAG}
DATA_DIR=${DATA_DIR}
MM2_OUTPUT_DIR=${OUTPUT_DIR}
build_mi300x=${BUILD_JOB}
build_mi355x=${MI355X_BUILD_JOB}
EOF
    for preset in "${PRESETS[@]}"; do
        echo "bench_mi300x_${preset}=${MI300X_BENCH_JOBS[$preset]}"
    done
    for preset in "${PRESETS[@]}"; do
        echo "bench_mi355x_${preset}=${MI355X_BENCH_JOBS[$preset]}"
    done
    echo "publish=${PUBLISH_JOB}"
} > "$JOBS_FILE"
echo ""
echo "Jobs file written: $JOBS_FILE"
echo ""
echo "To monitor live status and push to dashboard (run in a tmux window):"
echo "  python3 $PIPELINE_DIR/scripts/perf_ci/monitor_pipeline.py $JOBS_FILE"
