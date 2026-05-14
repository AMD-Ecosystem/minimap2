#!/usr/bin/env bash
# SLURM job: merge benchmark results into benchmark_history.json and push to
# perf-tracking-dashboard, then sync the gh-pages branch for GitHub Pages.
# Finally, cleans up the per-run clone created by build_job.
#
# Args (passed via --export from submit.sh):
#   MM2_REPO_DIR  - per-run clone of amd-integration-2.24 (deleted after publish)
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

REPO_DIR="${MM2_REPO_DIR:?MM2_REPO_DIR not set}"
DATA_DIR="${MM2_DATA_DIR:-/scratch/users/rocm-ls/minimap2/perf-tracking}"
RUN_TAG="${MM2_RUN_TAG:?MM2_RUN_TAG not set}"
# Use the pipeline checkout's scripts — the per-run clone (REPO_DIR) is deleted
# at the end of this job, so we must not depend on it for script paths.
PIPELINE_DIR="${MM2_PIPELINE_DIR:-$REPO_DIR}"
STAGING_ROOT="${MM2_OUTPUT_DIR:-/scratch/users/rocm-ls/minimap2/perf_ci_output}/${RUN_TAG}"

PRESETS=("map-hifi" "map-pb" "map-ont")
PLATFORMS=("mi300x:gfx942" "mi355x:gfx950")

echo "=== minimap2 publish job: $(date -u +%Y-%m-%dT%H:%M:%SZ) ==="
echo "Run tag:  $RUN_TAG"
echo "Staging:  $STAGING_ROOT"
echo "Data dir: $DATA_DIR  [perf-tracking-dashboard]"

# Reset the data branch to the remote to avoid conflicts from partial prior
# runs.  This is safe because DATA_DIR is written exclusively by publish_job;
# no developer commits land here directly.
cd "$DATA_DIR"
git fetch origin
git reset --hard origin/perf-tracking-dashboard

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
    comparison_args=()

    for preset in "${PRESETS[@]}"; do
        amd_json="$staging/amd/${preset}/all_mode_results.json"
        upstream_json="$staging/upstream/${preset}/all_mode_results.json"
        compare_json="$staging/comparison/${preset}/comparison.json"

        if [[ -f "$amd_json" ]]; then
            input_args+=("--input" "${preset}:${amd_json}")
        else
            echo "  WARNING: AMD results missing for $preset"
        fi

        [[ -f "$upstream_json" ]] && upstream_input_args+=("--upstream-input" "${preset}:${upstream_json}")
        [[ -f "$compare_json"  ]] && comparison_args+=("--comparison-result" "${preset}:${compare_json}")
    done

    if [[ ${#input_args[@]} -eq 0 ]]; then
        echo "  WARNING: no AMD result files found for $platform — skipping"
        continue
    fi

    # Aggregate comparison status from per-preset status files (parallel mode)
    # or fall back to the top-level status.txt (sequential/legacy mode).
    comparison_status_args=()
    aggregate_status=""
    for preset in "${PRESETS[@]}"; do
        pf="$staging/comparison/$preset/status.txt"
        [[ -f "$pf" ]] || continue
        s=$(cat "$pf")
        if [[ "$s" == "comparison_failed" ]]; then
            aggregate_status="comparison_failed"
        elif [[ "$s" == "comparison_passed" && "$aggregate_status" != "comparison_failed" ]]; then
            aggregate_status="comparison_passed"
        elif [[ "$s" == "skipped" && -z "$aggregate_status" ]]; then
            aggregate_status="skipped"
        fi
    done
    if [[ -z "$aggregate_status" && -f "$staging/comparison/status.txt" ]]; then
        aggregate_status=$(cat "$staging/comparison/status.txt")
    fi
    if [[ -n "$aggregate_status" ]]; then
        comparison_status_args+=("--comparison-status" "$aggregate_status")
        echo "  Comparison status: $aggregate_status"
    fi

    # Use the minimap2 source commit recorded by benchmark_job.
    source_commit_args=()
    if [[ -f "$staging/source_commit.txt" ]]; then
        SRC_COMMIT=$(cat "$staging/source_commit.txt")
        SRC_BRANCH=$(cat "$staging/source_branch.txt" 2>/dev/null || echo "amd-integration-2.24")
        source_commit_args+=("--git-commit" "$SRC_COMMIT" "--git-branch" "$SRC_BRANCH")
        echo "  Source: ${SRC_BRANCH}@${SRC_COMMIT}"
    fi

    # bash set -u safe expansion for potentially-empty arrays: the
    # ${arr[@]+"${arr[@]}"} idiom avoids "unbound variable" on empty arrays.
    python3 "$PIPELINE_DIR/scripts/append_benchmark_record.py" \
        --history-file "$DATA_DIR/dashboard/benchmark_history.json" \
        --platform "$platform" \
        --gpu-arch "$gpu_arch" \
        "${input_args[@]}" \
        "${upstream_input_args[@]+"${upstream_input_args[@]}"}" \
        "${comparison_args[@]+"${comparison_args[@]}"}" \
        "${comparison_status_args[@]+"${comparison_status_args[@]}"}" \
        "${source_commit_args[@]+"${source_commit_args[@]}"}"

    platforms_appended+=("$platform")
done

if [[ ${#platforms_appended[@]} -eq 0 ]]; then
    echo ""
    echo "WARNING: no platforms produced results — nothing to publish."
    exit 0
fi

# Commit and push to perf-tracking-dashboard
cd "$DATA_DIR"
git add dashboard/benchmark_history.json
if git diff --cached --quiet; then
    echo "No changes to benchmark_history.json — skipping commit."
else
    PLATFORMS_STR=$(IFS=", "; echo "${platforms_appended[*]}")
    git commit -m "perf: add benchmark run ${RUN_TAG}

Automated nightly performance tracking run.
Platforms with results: ${PLATFORMS_STR}
Presets: map-hifi, map-pb, map-ont
Modes: cpu_t1, cpu_t16, cpu_t32, cpu_t64, gpu_chain, gpu_align

Co-Authored-By: Claude Sonnet 4 <noreply@anthropic.com>"

    git push origin perf-tracking-dashboard
fi

# ── Sync gh-pages branch for GitHub Pages serving ────────────────────────────
echo ""
echo "--- Syncing gh-pages branch ---"

# Prune any stale worktrees left by a previous publish run that crashed before
# cleanup.  Without this, 'worktree add' below fails with "already in use".
git -C "$DATA_DIR" worktree prune 2>/dev/null || true
# Force-remove any /tmp/mm2_ghp_* worktrees still registered after prune
# (prune only removes worktrees whose directories are gone; if the dir still
# exists from a prior run on the same node, we must remove it explicitly).
while IFS= read -r wt_path; do
    [[ "$wt_path" == /tmp/mm2_ghp_* ]] || continue
    echo "  Removing stale gh-pages worktree: $wt_path"
    git -C "$DATA_DIR" worktree remove "$wt_path" --force 2>/dev/null || true
    rm -rf "$wt_path"
done < <(git -C "$DATA_DIR" worktree list --porcelain | awk '/^worktree /{print $2}')

GHP_WORK=$(mktemp -d -t mm2_ghp_XXXXXX)

# Two separate cleanup concerns — both run on EXIT so neither is silently skipped:
# 1. Remove the git worktree (git tracks it; must use git worktree remove, not rm).
# 2. Remove the mktemp dir if the worktree add never ran (or add failed).
cleanup_ghp() {
    git -C "$DATA_DIR" worktree remove "$GHP_WORK" --force 2>/dev/null || true
    rm -rf "$GHP_WORK"
}
trap cleanup_ghp EXIT

git -C "$DATA_DIR" fetch origin gh-pages:gh-pages 2>/dev/null || true
git -C "$DATA_DIR" worktree add "$GHP_WORK" gh-pages

\cp "$DATA_DIR/dashboard/benchmark_history.json" "$GHP_WORK/"
\cp "$DATA_DIR/dashboard/index.html"             "$GHP_WORK/"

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

# ── Clean up per-run clone created by build_job ───────────────────────────────
# The clone at REPO_DIR was used by build_job (compile) and benchmark_job (binary + scripts).
# Now that results are published it's safe to remove it.  Failure here is non-fatal.
echo ""
echo "--- Cleaning up per-run clone: $REPO_DIR ---"
rm -rf "$REPO_DIR" && echo "Clone removed." || echo "WARNING: failed to remove $REPO_DIR (manual cleanup needed)"

PLATFORMS_STR=$(IFS=", "; echo "${platforms_appended[*]}")
echo ""
echo "Published (${PLATFORMS_STR}): $(date -u +%Y-%m-%dT%H:%M:%SZ)"
