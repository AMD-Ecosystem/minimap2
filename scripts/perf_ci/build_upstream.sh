#!/usr/bin/env bash
#SBATCH --job-name=mm2-upstream-build
#SBATCH --output=/home/AMD/souchatt/minimap2-perf-ci/logs/upstream_build_%j.log
#SBATCH --error=/home/AMD/souchatt/minimap2-perf-ci/logs/upstream_build_%j.log
#SBATCH --time=01:00:00
#SBATCH --prefer=CPUONLY
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=8
#SBATCH --exclude=quanta-ccs-aus-e15-[01-31],quanta-ccs-aus-f01-[19,40],quanta-ccs-aus-j02-45,quanta-ccs-aus-k09-[03-31],quanta-ccs-aus-k10-[03-31]

set -euo pipefail

BUILD_DIR="/tmp/upstream_build_${SLURM_JOB_ID}"
DEST="/home/AMD/souchatt/minimap2-perf-ci/bin/minimap2-upstream-v2.24"

echo "=== upstream v2.24 build: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Build dir: $BUILD_DIR"

# upstream_v2.24_with_benchmarking uses plain make (no CMakePresets.json).
git clone --branch upstream_v2.24_with_benchmarking \
    --recurse-submodules --shallow-submodules \
    git@github.com:AMD-AIOSS/minimap2.git "$BUILD_DIR"

cd "$BUILD_DIR"
make -j"$(nproc)"

mkdir -p "$(dirname "$DEST")"
cp minimap2 "$DEST"
chmod 755 "$DEST"

echo "Installed: $DEST"
"$DEST" --version 2>&1 || true

rm -rf "$BUILD_DIR"
echo "Done: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
