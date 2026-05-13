#!/usr/bin/env python3

# MIT License
#
# Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

"""
append_benchmark_record.py — Merge per-preset benchmark outputs into benchmark_history.json.

Reads one or more all_mode_results.json files produced by generate_all_mode_benchmark_data.py
and appends a single consolidated record (one per platform/commit) to:
  dashboard/benchmark_history.json

Record schema:
  {
    "timestamp":    ISO8601 string,
    "git_commit":   short SHA,
    "git_branch":   branch name,
    "platform":     "mi300x" | "mi355x" | ...,
    "gpu_arch":     "gfx942" | "gfx950" | ...,
    "comparison_status": "comparison_passed" | "comparison_failed" | "skipped",
    "datasets": {
      "map-hifi": {
        "n_queries": 601,
        "modes": {
          "upstream_t1": {"wall_time_s": 98.3, "stages": {"seed_s": 0.84, "chain_s": 2.03, "align_s": 6.11}},
          "cpu_t1":      {"wall_time_s": ..., "stages": {...}},
          "cpu_t3":      {...},
          "gpu_chain":   {...},
          "gpu_align":   {...},
          "gpu_both":    {...}
        },
        "comparison": {
          "cpu_t1":    {"seeds": {"total": 601, "matches": 601, "mismatches": 0}, ...},
          "gpu_chain": {...},
          ...
        }
      },
      ...
    }
  }

Usage:
  python3 scripts/append_benchmark_record.py \\
    --platform mi300x --gpu-arch gfx942 \\
    --input map-hifi:/path/to/map_hifi/all_mode_results.json \\
    --input map-pb:/path/to/map_pb/all_mode_results.json \\
    --input map-ont:/path/to/map_ont/all_mode_results.json \\
    [--upstream-input map-hifi:/path/to/upstream_map_hifi/all_mode_results.json ...] \\
    [--comparison-result map-hifi:/path/to/comparison.json ...] \\
    [--comparison-status comparison_passed|comparison_failed|skipped]

  # Dry run (print record without writing):
  python3 scripts/append_benchmark_record.py --platform mi300x --gpu-arch gfx942 \\
    --input map-hifi:data.json --dry-run
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path

# Default path — resolved relative to this script so it lands in the source repo.
# When called from publish_job.sh the caller always passes --history-file explicitly,
# pointing to DATA_DIR (the perf-tracking-dashboard checkout).  The default is only
# useful for local manual runs from the minimap2 source tree.
_DEFAULT_HISTORY_FILE = Path(__file__).resolve().parent.parent / "dashboard" / "benchmark_history.json"

# Map from generate_all_mode_benchmark_data mode names to history schema mode names.
# The upstream baseline run uses mode name "cpu_t1" in the upstream all_mode_results.json;
# we store it as "upstream_t1" to distinguish it from the AMD fork cpu_t1.
AMD_MODE_MAP = {
    # CPU single-threaded (always emitted by generate_all_mode_benchmark_data.py --modes cpu_t1)
    "cpu_t1":  "cpu_t1",
    # CPU multi-threaded sweep: benchmark_job emits these after merging per-thread scratch dirs.
    # Thread counts currently benchmarked: 16, 32, 64 (CPU_THREAD_COUNTS in benchmark_job.sh).
    "cpu_t16": "cpu_t16",
    "cpu_t32": "cpu_t32",
    "cpu_t64": "cpu_t64",
    # Legacy cpu_t3 key (kept for existing history records from earlier pipeline runs)
    "cpu_t3":  "cpu_t3",
    # GPU modes — pre-PR#59 naming (kept for existing history records)
    "gpu_chain": "gpu_chain",
    "gpu_align": "gpu_align",
    "gpu_both":  "gpu_both",
    # GPU modes — post-PR#59 naming (t1 and tN variants)
    "gpu_chain_t1": "gpu_chain_t1",
    "gpu_chain_t3": "gpu_chain_t3",
    "gpu_align_t1": "gpu_align_t1",
    "gpu_align_t3": "gpu_align_t3",
    "gpu_both_t1":  "gpu_both_t1",
    "gpu_both_t3":  "gpu_both_t3",
}

UPSTREAM_MODE_MAP = {
    # Single-threaded baseline (stored separately from AMD cpu_t1 to distinguish sources)
    "cpu_t1":  "upstream_t1",
    # Multi-threaded upstream baselines from the thread sweep
    "cpu_t16": "upstream_t16",
    "cpu_t32": "upstream_t32",
    "cpu_t64": "upstream_t64",
}

QUERY_COUNTS = {
    "map-hifi": 601,
    "map-pb":   1543,
    "map-ont":  512,
}


def git_info(repo_root: Path):
    def run(args):
        try:
            return subprocess.check_output(args, cwd=repo_root, text=True).strip()
        except subprocess.CalledProcessError:
            return "unknown"

    return {
        "commit": run(["git", "rev-parse", "--short", "HEAD"]),
        "branch": run(["git", "rev-parse", "--abbrev-ref", "HEAD"]),
    }


def extract_mode_entry(mode_data: dict, preset: str, mode_name: str) -> dict | None:
    """Pull wall_time_s and per-stage seconds from a timer_summary_avg dict."""
    avg = mode_data.get("avg") or {}
    if not avg:
        print(
            f"WARNING: [{preset}/{mode_name}] 'avg' key missing or empty in mode data "
            f"— timing entry skipped",
            file=sys.stderr,
        )
        return None

    stages_raw = avg.get("stages", {})
    stages = {}
    for stage_name in ("seed", "chain", "align"):
        s = stages_raw.get(stage_name, {})
        # sum_sec is the summed-across-threads stage time; fall back to wall_sec
        val = s.get("sum_sec") or s.get("wall_sec") or 0.0
        stages[f"{stage_name}_s"] = round(val, 4)

    return {
        "wall_time_s": round(avg.get("wall_time_sec", 0.0), 4),
        "cpu_time_s":  round(avg.get("cpu_time_sec", 0.0), 4),
        "peak_rss_gb": round(avg.get("peak_rss_gb", 0.0), 3),
        "stages": stages,
    }


def load_all_mode_results(path: Path, mode_map: dict, preset: str) -> dict:
    """Load an all_mode_results.json and return {history_mode_name: entry}."""
    with open(path) as f:
        data = json.load(f)

    modes_data = data.get("modes", {})
    result = {}
    for src_name, dst_name in mode_map.items():
        if src_name not in modes_data:
            continue
        entry = extract_mode_entry(modes_data[src_name], preset, src_name)
        if entry:
            result[dst_name] = entry
    return result


def load_comparison_result(path: Path) -> dict:
    """Load a comparison.json exported by compare_benchmark_data.py -o.

    Returns {mode_label: {stage: {total, matches, mismatches, ...}}} from
    the 'intermediates' section, plus speedup from the 'timing' section.
    """
    with open(path) as f:
        data = json.load(f)

    result = {}
    for mode_label, stage_stats in data.get("intermediates", {}).items():
        result[mode_label] = {
            stage: {
                "total":            s.get("total", 0),
                "matches":          s.get("matches", 0),
                "mismatches":       s.get("mismatches", 0),
                "missing_baseline": s.get("missing_baseline", 0),
                "missing_test":     s.get("missing_test", 0),
            }
            for stage, s in stage_stats.items()
        }

    # Attach speedup from timing if available
    for mode_label, timing in data.get("timing", {}).items():
        speedup = timing.get("speedup")
        if speedup is not None and mode_label in result:
            result[mode_label]["speedup_vs_upstream"] = round(speedup, 4)

    return result


def parse_input_arg(s: str):
    """Parse 'preset:/path/to/file.json' → (preset, Path)."""
    parts = s.split(":", 1)
    if len(parts) != 2:
        raise argparse.ArgumentTypeError(
            f"argument must be 'preset:path', got: {s!r}"
        )
    preset, path = parts
    return preset.strip(), Path(path.strip())


def build_record(args) -> dict:
    repo_root = Path(__file__).parent.parent
    git = git_info(repo_root)
    # Allow caller to override with the actual minimap2 source commit/branch,
    # which differs from the perf-tracking repo HEAD (perf-tracking-dashboard branch).
    if getattr(args, "git_commit", None):
        git["commit"] = args.git_commit
    if getattr(args, "git_branch", None):
        git["branch"] = args.git_branch
    timestamp = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")

    datasets = {}

    # AMD fork results
    for preset, path in (args.input or []):
        if not path.exists():
            print(f"WARNING: {path} not found, skipping {preset}", file=sys.stderr)
            continue
        modes = load_all_mode_results(path, AMD_MODE_MAP, preset)
        if preset not in QUERY_COUNTS:
            print(f"WARNING: unknown preset '{preset}' — n_queries will be 0", file=sys.stderr)
        datasets.setdefault(preset, {"n_queries": QUERY_COUNTS.get(preset, 0), "modes": {}})
        datasets[preset]["modes"].update(modes)

    # Upstream baseline results (optional)
    for preset, path in (args.upstream_input or []):
        if not path.exists():
            print(f"WARNING: upstream {path} not found, skipping {preset}", file=sys.stderr)
            continue
        modes = load_all_mode_results(path, UPSTREAM_MODE_MAP, preset)
        datasets.setdefault(preset, {"n_queries": QUERY_COUNTS.get(preset, 0), "modes": {}})
        datasets[preset]["modes"].update(modes)

    # Correctness comparison results (optional)
    for preset, path in (args.comparison_result or []):
        if not path.exists():
            print(f"WARNING: comparison result {path} not found, skipping {preset}", file=sys.stderr)
            continue
        comparison = load_comparison_result(path)
        datasets.setdefault(preset, {"n_queries": QUERY_COUNTS.get(preset, 0), "modes": {}})
        datasets[preset]["comparison"] = comparison

    return {
        "timestamp":          timestamp,
        "git_commit":         git["commit"],
        "git_branch":         git["branch"],
        "platform":           args.platform,
        "gpu_arch":           args.gpu_arch,
        "comparison_status":  getattr(args, "comparison_status", None) or "skipped",
        "datasets":           datasets,
    }


def append_to_history(record: dict, history_file: Path):
    if history_file.exists():
        with open(history_file) as f:
            history = json.load(f)
    else:
        history = {"schema_version": 1, "runs": []}

    history["runs"].append(record)

    # Write atomically: dump to a sibling temp file then os.replace() so a crash
    # mid-write never leaves benchmark_history.json in a partial state.
    tmp_fd, tmp_path = tempfile.mkstemp(
        dir=history_file.parent, prefix=".benchmark_history_tmp_"
    )
    try:
        with os.fdopen(tmp_fd, "w") as f:
            json.dump(history, f, indent=2)
            f.write("\n")
        os.replace(tmp_path, history_file)
    except Exception:
        os.unlink(tmp_path)
        raise

    print(f"Appended record to {history_file} ({len(history['runs'])} total runs)")


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--platform", required=True,
        help="GPU platform identifier, e.g. 'mi300x' or 'mi355x'",
    )
    parser.add_argument(
        "--gpu-arch", required=True,
        help="GPU architecture, e.g. 'gfx942' or 'gfx950'",
    )
    parser.add_argument(
        "--input", metavar="PRESET:PATH", action="append", type=parse_input_arg,
        help="AMD fork all_mode_results.json: 'map-hifi:/path/to/file.json' (repeatable)",
    )
    parser.add_argument(
        "--upstream-input", metavar="PRESET:PATH", action="append", type=parse_input_arg,
        help="Upstream baseline all_mode_results.json (repeatable, stored as upstream_t1)",
    )
    parser.add_argument(
        "--comparison-result", metavar="PRESET:PATH", action="append", type=parse_input_arg,
        help="comparison.json from compare_benchmark_data.py -o (repeatable)",
    )
    parser.add_argument(
        "--comparison-status",
        choices=["comparison_passed", "comparison_failed", "skipped"],
        default="skipped",
        help="Overall correctness comparison result for this platform run",
    )
    parser.add_argument(
        "--history-file", type=Path, default=_DEFAULT_HISTORY_FILE,
        help=(
            f"Path to benchmark_history.json "
            f"(default: {_DEFAULT_HISTORY_FILE}; when calling from publish_job.sh "
            f"always pass --history-file pointing to DATA_DIR/results/)"
        ),
    )
    parser.add_argument(
        "--git-commit", default=None,
        help="Override recorded git commit SHA (use minimap2 source commit, not perf-tracking HEAD)",
    )
    parser.add_argument(
        "--git-branch", default=None,
        help="Override recorded git branch (e.g. 'amd-integration-2.24')",
    )
    parser.add_argument(
        "--dry-run", action="store_true",
        help="Print the record that would be appended without writing",
    )

    args = parser.parse_args()

    if not args.input and not args.upstream_input:
        parser.error("At least one --input or --upstream-input is required")

    record = build_record(args)

    if args.dry_run:
        print(json.dumps(record, indent=2))
        return

    append_to_history(record, args.history_file)


if __name__ == "__main__":
    main()
