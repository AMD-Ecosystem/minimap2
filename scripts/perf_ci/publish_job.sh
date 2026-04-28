#!/usr/bin/env bash
# SLURM job: merge benchmark results into benchmark_history.json and push to
# perf-tracking-dashboard, then sync the gh-pages branch for GitHub Pages.
#
# Args (passed via --export):
#   MM2_REPO_DIR  - checkout of amd-integration-2.24 (scripts live here)
#   MM2_DATA_DIR  - checkout of perf-tracking-dashboard (data written here)
#   MM2_RUN_TAG   - timestamp string matching the staging dir from benchmark jobs
#
# Submitted by: scripts/perf_ci/submit.sh
# Dependency:   all benchmark jobs (afterany — runs even if a platform failed)
#
#SBATCH --job-name=mm2-publish
#SBATCH --output=/scratch/users/rocm-ls/logs/publish_%j.log
#SBATCH --error=/scratch/users/rocm-ls/logs/publish_%j.log
#SBATCH --time=00:15:00
#SBATCH --prefer=CPUONLY
#SBATCH --nodes=1
#SBATCH --ntasks=1
#SBATCH --cpus-per-task=2

set -euo pipefail

REPO_DIR="${MM2_REPO_DIR:-/home/AMD/souchatt/work/minimap2}"
DATA_DIR="${MM2_DATA_DIR:-/home/AMD/souchatt/work/minimap2-perf-tracking}"
RUN_TAG="${MM2_RUN_TAG:?MM2_RUN_TAG not set}"
STAGING_ROOT="/scratch/users/rocm-ls/minimap2/perf_ci_output/${RUN_TAG}"

PRESETS=("map-hifi" "map-pb" "map-ont")
PLATFORMS=("mi300x:gfx942" "mi355x:gfx950")

echo "=== minimap2 publish job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Run tag:  $RUN_TAG"
echo "Staging:  $STAGING_ROOT"
echo "Data dir: $DATA_DIR  [perf-tracking-dashboard]"

# Pull latest data branch to avoid merge conflicts
cd "$DATA_DIR"
git pull --rebase origin perf-tracking-dashboard

platforms_appended=()

for platform_spec in "${PLATFORMS[@]}"; do
    platform="${platform_spec%%:*}"
    gpu_arch="${platform_spec##*:}"
    staging="$STAGING_ROOT/$platform"

    if [[ ! -d "$staging" ]]; then
        echo "WARNING: staging dir missing for $platform — benchmark job likely failed, skipping"
        continue
    fi

    echo ""
    echo "--- Appending record for $platform ---"

    input_args=()
    upstream_input_args=()

    for preset in "${PRESETS[@]}"; do
        preset_dir="${preset//:/_}"
        amd_json="$staging/amd/${preset_dir}/all_mode_results.json"
        upstream_json="$staging/upstream/${preset_dir}/all_mode_results.json"

        [[ -f "$amd_json" ]]      && input_args+=("--input" "${preset}:${amd_json}") \
                                  || echo "  WARNING: AMD results missing for $preset"
        [[ -f "$upstream_json" ]] && upstream_input_args+=("--upstream-input" "${preset}:${upstream_json}")
    done

    if [[ ${#input_args[@]} -eq 0 ]]; then
        echo "  WARNING: no AMD result files found for $platform — skipping"
        continue
    fi

    # Use the minimap2 source commit written by benchmark_job
    source_commit_args=()
    if [[ -f "$staging/source_commit.txt" ]]; then
        SRC_COMMIT=$(cat "$staging/source_commit.txt")
        SRC_BRANCH=$(cat "$staging/source_branch.txt" 2>/dev/null || echo "amd-integration-2.24")
        source_commit_args+=("--git-commit" "$SRC_COMMIT" "--git-branch" "$SRC_BRANCH")
        echo "  Source: ${SRC_BRANCH}@${SRC_COMMIT}"
    fi

    python3 "$REPO_DIR/scripts/append_benchmark_record.py" \
        --history-file "$DATA_DIR/results/benchmark_history.json" \
        --platform "$platform" \
        --gpu-arch "$gpu_arch" \
        "${input_args[@]}" \
        "${upstream_input_args[@]+"${upstream_input_args[@]}"}" \
        "${source_commit_args[@]+"${source_commit_args[@]}"}"

    platforms_appended+=("$platform")
done

if [[ ${#platforms_appended[@]} -eq 0 ]]; then
    echo ""
    echo "WARNING: no platforms produced results — nothing to publish."
    exit 0
fi

# Sync history into dashboard dir for GitHub Pages
cp "$DATA_DIR/results/benchmark_history.json" "$DATA_DIR/dashboard/benchmark_history.json"

# Commit and push to perf-tracking-dashboard
cd "$DATA_DIR"
git add results/benchmark_history.json dashboard/benchmark_history.json
if git diff --cached --quiet; then
    echo "No changes to benchmark_history.json — skipping commit."
    exit 0
fi

PLATFORMS_STR=$(IFS=", "; echo "${platforms_appended[*]}")
git commit -m "perf: add benchmark run ${RUN_TAG}

Automated nightly performance tracking run.
Platforms with results: ${PLATFORMS_STR}
Presets: map-hifi, map-pb, map-ont
Modes: cpu_t1, cpu_t3, gpu_chain, gpu_align, gpu_both

Co-Authored-By: Claude Sonnet 4 <noreply@anthropic.com>"

git push origin perf-tracking-dashboard

# ── Sync gh-pages branch for GitHub Pages serving ────────────────────────────
echo ""
echo "--- Syncing gh-pages branch ---"
GHP_WORK=$(mktemp -d)
cleanup() { git worktree remove "$GHP_WORK" --force 2>/dev/null || true; }
trap cleanup EXIT

git fetch origin gh-pages:gh-pages 2>/dev/null || true
git worktree add "$GHP_WORK" gh-pages

cp "$DATA_DIR/dashboard/benchmark_history.json" "$GHP_WORK/"
cp "$DATA_DIR/dashboard/index.html"             "$GHP_WORK/"

git -C "$GHP_WORK" add benchmark_history.json index.html
if git -C "$GHP_WORK" diff --cached --quiet; then
    echo "gh-pages: already up-to-date"
else
    git -C "$GHP_WORK" commit \
        --author="Claude Sonnet 4 <noreply@anthropic.com>" \
        -m "gh-pages: sync dashboard from perf-tracking-dashboard@$(git -C "$DATA_DIR" rev-parse --short HEAD)

Co-Authored-By: Claude Sonnet 4 <noreply@anthropic.com>"
    git -C "$GHP_WORK" push origin gh-pages
    echo "gh-pages updated → https://ubiquitous-train-o3k1r99.pages.github.io/"
fi

echo ""
echo "Published (${PLATFORMS_STR}): $(date -u +%Y-%m-%dT%H:%M:%SZ)"
