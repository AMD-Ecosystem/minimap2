#!/usr/bin/env bash
# SLURM job: clone minimap2 amd-integration-2.24 fresh and build for MI300X + MI355X.
# Runs on a CPU-only node (no GPU required for compilation).
#
# A fresh per-run clone (into MM2_REPO_DIR) is used instead of pulling an
# existing shared checkout.  This ensures the build is always from a known-good
# state regardless of any developer activity on the shared filesystem, and
# prevents concurrent nightly runs from clobbering each other.
#
# Submitted by: scripts/perf_ci/submit.sh
# Dependency:   none
#
#SBATCH --job-name=mm2-build
#SBATCH --output=/scratch/users/rocm-ls/logs/build_%j.log
#SBATCH --error=/scratch/users/rocm-ls/logs/build_%j.log
#SBATCH --time=02:00:00
#SBATCH --exclude=quanta-ccs-aus-e15-[01-31],quanta-ccs-aus-f01-[19,40],quanta-ccs-aus-j02-45,quanta-ccs-aus-k09-[03-31],quanta-ccs-aus-k10-[03-31]
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=32

set -euo pipefail

# cmake is provided as a cluster module on compute nodes (not in default PATH).
# Load the default version; LMOD_CMD may not be sourced in non-interactive jobs.
if command -v module &>/dev/null; then
    module load cmake
elif [[ -f /etc/profile.d/lmod.sh ]]; then
    # shellcheck source=/dev/null
    source /etc/profile.d/lmod.sh
    module load cmake
fi

export ROCM_HOME="${ROCM_HOME:-/opt/rocm}"
export ROCM_PATH="${ROCM_PATH:-$ROCM_HOME}"
export PATH="$ROCM_HOME/bin:$PATH"
HIP_COMPILER="$ROCM_HOME/bin/amdclang++"

# MM2_REPO_DIR is a per-run clone destination set by submit.sh.
# It must not already exist — the clone creates it.
REPO_DIR="${MM2_REPO_DIR:?MM2_REPO_DIR not set — submit via submit.sh}"
REMOTE="${MM2_REMOTE:-git@github.com:AMD-AIOSS/minimap2.git}"
BRANCH="${MM2_BRANCH:-amd-integration-2.24}"

echo "=== minimap2 build job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Node:    $(hostname)"
echo "Remote:  $REMOTE"
echo "Branch:  $BRANCH"
echo "Target:  $REPO_DIR"

# Fresh shallow clone — guarantees a hermetic build regardless of any shared
# checkout state.  --depth 1 keeps the clone fast (~3 GB repo).
git clone \
    --branch "$BRANCH" \
    --depth 1 \
    --recurse-submodules \
    --shallow-submodules \
    "$REMOTE" "$REPO_DIR"

echo "Source: $BRANCH @ $(git -C "$REPO_DIR" rev-parse --short HEAD)"

cd "$REPO_DIR"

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
