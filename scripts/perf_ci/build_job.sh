#!/usr/bin/env bash
# SLURM job: build minimap2 AMD fork for MI300X and MI355X (release presets).
# Runs on a CPU-only node (no GPU required for compilation).
#
# Submitted by: scripts/perf_ci/submit.sh
# Dependency:   none
#
#SBATCH --job-name=mm2-build
#SBATCH --output=/scratch/users/rocm-ls/minimap2/perf_ci_logs/build_%j.log
#SBATCH --error=/scratch/users/rocm-ls/minimap2/perf_ci_logs/build_%j.log
#SBATCH --time=01:00:00
#SBATCH --prefer=CPUONLY
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=32

set -euo pipefail

export ROCM_HOME="${ROCM_HOME:-/opt/rocm}"
export ROCM_PATH="${ROCM_PATH:-$ROCM_HOME}"
export PATH="$ROCM_HOME/bin:$PATH"
HIP_COMPILER="$ROCM_HOME/bin/amdclang++"

REPO_DIR="${MM2_REPO_DIR:-/home/AMD/souchatt/work/minimap2}"

echo "=== minimap2 build job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Node: $(hostname)"
echo "Repo: $REPO_DIR"

cd "$REPO_DIR"

# Pull latest amd-integration-2.24 — this is the primary dev branch.
# amd-integration is a manual pointer updated for downstream consumers.
git fetch origin
git pull --ff-only origin amd-integration-2.24
echo "Source: amd-integration-2.24 @ $(git rev-parse --short HEAD)"

# Build MI300X binary (gfx942)
echo ""
echo "--- Building release-gfx942 ---"
cmake --fresh --preset release-gfx942 -DCMAKE_HIP_COMPILER="$HIP_COMPILER"
cmake --build --preset release-gfx942 -j"${SLURM_CPUS_PER_TASK:-32}"

echo ""
echo "--- Building release-gfx950 ---"
cmake --fresh --preset release-gfx950 -DCMAKE_HIP_COMPILER="$HIP_COMPILER"
cmake --build --preset release-gfx950 -j"${SLURM_CPUS_PER_TASK:-32}"

echo ""
echo "Build complete: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
echo "  MI300X binary: $REPO_DIR/out/release-gfx942/build/bin/minimap2"
echo "  MI355X binary: $REPO_DIR/out/release-gfx950/build/bin/minimap2"
