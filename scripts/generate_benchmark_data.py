#!/usr/bin/env python3
"""
generate_benchmark_data.py - Build, generate intermediates, and collect averaged timing stats
for the AMD minimap2 fork.

Usage:
    python3 scripts/generate_benchmark_data.py -r <ref.fa> -q <query.fa> [options]

Options:
    -r, --ref REF           Reference FASTA (required)
    -q, --query QUERY       Query FASTA (required)
    -n, --runs N            Number of timing runs (default: 5)
    -t, --threads THREADS   Number of threads (default: 3)
    -o, --outdir OUTDIR     Output directory (default: ./benchmark_output)
    -p, --preset PRESET     Minimap2 preset, e.g. map-ont (default: none)
    -B, --skip-build        Skip build step
    --build-preset PRESET   CMake build preset (default: amd-default)
    --binary PATH           Explicit path to minimap2 binary (overrides auto-detect)
    -- [MINIMAP2_ARGS]      Extra arguments passed directly to minimap2
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path


def run_cmd(cmd, check=True, capture=False):
    """Run a shell command, printing it first."""
    if capture:
        result = subprocess.run(cmd, check=check, capture_output=True, text=True)
        return result
    return subprocess.run(cmd, check=check)


def build(root_dir, build_preset):
    """Build minimap2 AMD fork with CMake."""
    print(f"=== Building minimap2 (preset: {build_preset}) ===")
    build_dir = root_dir / "out" / build_preset / "build"
    build_dir.mkdir(parents=True, exist_ok=True)

    # Configure
    result = subprocess.run(
        ["cmake", "--preset", build_preset],
        cwd=str(root_dir),
        capture_output=True, text=True,
    )
    if result.returncode != 0:
        lines = (result.stdout + result.stderr).strip().splitlines()
        for line in lines[-5:]:
            print(f"  {line}")
        print("ERROR: CMake configure failed", file=sys.stderr)
        sys.exit(1)

    # Build
    result = subprocess.run(
        ["cmake", "--build", str(build_dir), "--target", "minimap2_tool",
         f"-j{os.cpu_count()}"],
        capture_output=True, text=True,
    )
    lines = (result.stdout + result.stderr).strip().splitlines()
    for line in lines[-3:]:
        print(f"  {line}")
    if result.returncode != 0:
        print("ERROR: Build failed", file=sys.stderr)
        sys.exit(1)
    print()


def find_binary(root_dir, build_preset):
    """Auto-detect minimap2 binary from the build tree."""
    candidates = [
        root_dir / "out" / build_preset / "build" / "bin" / "minimap2",
        root_dir / "out" / build_preset / "install" / "bin" / "minimap2",
        root_dir / "build" / "bin" / "minimap2",
    ]
    for c in candidates:
        if c.exists() and os.access(str(c), os.X_OK):
            return c
    return None


def run_minimap2(binary, ref, query, threads, outdir, preset=None,
                 intermediates=False, extra_args=None):
    """Run minimap2 with JSON dump enabled."""
    cmd = [str(binary)]
    if preset:
        cmd += ["-x", preset]
    cmd += ["-t", str(threads)]
    cmd += ["--json-dump-dir", str(outdir)]
    if intermediates:
        cmd += ["--json-dump-intermediates"]
    if extra_args:
        cmd += extra_args
    cmd += ["-a", str(ref), str(query)]
    outdir_path = Path(outdir)
    outdir_path.mkdir(parents=True, exist_ok=True)
    stdout_file = outdir_path / "minimap2.stdout"
    stderr_file = outdir_path / "minimap2.stderr"
    with open(stdout_file, "w") as fout, open(stderr_file, "w") as ferr:
        subprocess.run(cmd, check=True, stdout=fout, stderr=ferr)


def collect_summaries(timing_dir, n_runs):
    """Load timer_summary.json from each run directory."""
    summaries = []
    for i in range(1, n_runs + 1):
        path = timing_dir / f"run_{i}" / "stats" / "timer_summary.json"
        if not path.exists():
            print(f"  WARNING: {path} not found, skipping", file=sys.stderr)
            continue
        with open(path) as f:
            summaries.append(json.load(f))
    return summaries


def compute_average(summaries):
    """Compute averaged timing stats across runs."""
    n = len(summaries)
    if n == 0:
        return None

    root_numeric = [
        "wall_time_sec", "cpu_time_sec", "peak_rss_gb",
        "stage_total_sum_sec", "stage_per_thread_equiv_sec",
        "avg_total_per_thread_per_batch_sec", "avg_total_per_query_sec",
        "approx_non_stage_overhead_sec",
    ]
    stage_numeric = [
        "sum_sec", "total_per_thread_sec", "min_thread_batch_sec",
        "max_thread_batch_sec", "avg_thread_batch_sec",
    ]

    avg = {}
    for key in root_numeric:
        vals = [s[key] for s in summaries if key in s]
        avg[key] = sum(vals) / len(vals) if vals else 0.0

    avg["n_threads"] = summaries[0].get("n_threads", 0)
    avg["batch_count"] = summaries[0].get("batch_count", "0")
    avg["query_count"] = summaries[0].get("query_count", "0")
    avg["n_runs"] = n

    stages_template = summaries[0].get("stages", {})
    avg["stages"] = {}
    for stage_name in stages_template:
        avg["stages"][stage_name] = {}
        for sk in stage_numeric:
            vals = [
                s["stages"][stage_name][sk]
                for s in summaries
                if stage_name in s.get("stages", {})
                and sk in s["stages"][stage_name]
            ]
            avg["stages"][stage_name][sk] = (
                sum(vals) / len(vals) if vals else 0.0
            )

    per_run = []
    for i, s in enumerate(summaries):
        entry = {"run": i + 1, "wall_time_sec": s.get("wall_time_sec", 0)}
        for stage_name in stages_template:
            entry[f"{stage_name}_sum"] = (
                s.get("stages", {}).get(stage_name, {}).get("sum_sec", 0)
            )
        per_run.append(entry)
    avg["per_run"] = per_run

    return avg


def print_summary(avg):
    """Print a formatted summary table."""
    print(f"\n  Runs: {avg['n_runs']}")
    print(f"  Threads: {avg['n_threads']}")
    print(f"  {'':15s} {'Avg Sum (s)':>12s} {'Avg/Thread (s)':>15s}")
    print(f"  {'─' * 44}")
    for stage_name, stage_data in avg["stages"].items():
        print(
            f"  {stage_name:15s} "
            f"{stage_data['sum_sec']:12.4f} "
            f"{stage_data['total_per_thread_sec']:15.4f}"
        )
    print(f"  {'─' * 44}")
    print(
        f"  {'Total':15s} "
        f"{avg['stage_total_sum_sec']:12.4f} "
        f"{avg['stage_per_thread_equiv_sec']:15.4f}"
    )
    print(f"  Avg wall time:  {avg['wall_time_sec']:.4f} s")
    print(f"  Avg overhead:   {avg['approx_non_stage_overhead_sec']:.4f} s")


def main():
    parser = argparse.ArgumentParser(
        description="Benchmark AMD minimap2 fork: build, generate intermediates, "
                    "and collect averaged timing stats.",
    )
    parser.add_argument("-r", "--ref", required=True, help="Reference FASTA")
    parser.add_argument("-q", "--query", required=True, help="Query FASTA")
    parser.add_argument(
        "-n", "--runs", type=int, default=5,
        help="Number of timing runs (default: 5)",
    )
    parser.add_argument(
        "-t", "--threads", type=int, default=3,
        help="Number of threads (default: 3)",
    )
    parser.add_argument(
        "-o", "--outdir", default=None,
        help="Output directory (default: <repo>/benchmark_output)",
    )
    parser.add_argument(
        "-p", "--preset", default=None,
        help="Minimap2 preset, e.g. map-ont",
    )
    parser.add_argument(
        "-B", "--skip-build", action="store_true",
        help="Skip the build step",
    )
    parser.add_argument(
        "--build-preset", default="amd-default",
        help="CMake build preset (default: amd-default)",
    )
    parser.add_argument(
        "--binary", default=None,
        help="Explicit path to minimap2 binary (overrides auto-detect)",
    )
    args, extra_mm2_args = parser.parse_known_args()
    # Strip leading '--' separator if present
    if extra_mm2_args and extra_mm2_args[0] == "--":
        extra_mm2_args = extra_mm2_args[1:]

    script_dir = Path(__file__).resolve().parent
    root_dir = script_dir.parent
    outdir = Path(args.outdir) if args.outdir else root_dir / "benchmark_output"

    # ── Step 1: Build ──────────────────────────────────────────────────────
    if not args.skip_build:
        build(root_dir, args.build_preset)

    if args.binary:
        binary = Path(args.binary)
    else:
        binary = find_binary(root_dir, args.build_preset)

    if not binary or not binary.exists():
        print(f"ERROR: minimap2 binary not found (tried build preset "
              f"'{args.build_preset}')", file=sys.stderr)
        sys.exit(1)

    print(f"Using binary: {binary}")
    if extra_mm2_args:
        print(f"Extra minimap2 args: {' '.join(extra_mm2_args)}")
    outdir.mkdir(parents=True, exist_ok=True)

    # ── Step 2: Generate intermediates (single run) ────────────────────────
    inter_dir = outdir / "intermediates"
    print("=== Generating intermediate JSON (seeds/chains/alignments) ===")
    if (inter_dir / "stats" / "timer_summary.json").exists():
        print(f"  Intermediates already exist at {inter_dir}, skipping.")
    else:
        if inter_dir.exists():
            shutil.rmtree(inter_dir)
        run_minimap2(
            binary, args.ref, args.query, args.threads, inter_dir,
            preset=args.preset, intermediates=True, extra_args=extra_mm2_args,
        )
        print(f"  Intermediates written to {inter_dir}")

    # ── Step 3: Timing runs ────────────────────────────────────────────────
    timing_dir = outdir / "timing_runs"
    timing_dir.mkdir(parents=True, exist_ok=True)

    print(f"=== Running {args.runs} timing iterations ===")
    for i in range(1, args.runs + 1):
        run_dir = timing_dir / f"run_{i}"
        stat_file = run_dir / "stats" / "timer_summary.json"
        if stat_file.exists():
            print(f"  Run {i}/{args.runs} already has stats, skipping.")
            continue
        run_minimap2(
            binary, args.ref, args.query, args.threads, run_dir,
            preset=args.preset, intermediates=False, extra_args=extra_mm2_args,
        )
        print(f"  Run {i}/{args.runs} done")
    print()

    # ── Step 4: Average timing stats ───────────────────────────────────────
    print(f"=== Computing average timing stats across {args.runs} runs ===")
    summaries = collect_summaries(timing_dir, args.runs)
    if not summaries:
        print("ERROR: No timer_summary.json files found", file=sys.stderr)
        sys.exit(1)

    avg = compute_average(summaries)
    avg_path = outdir / "timer_summary_avg.json"
    with open(avg_path, "w") as f:
        json.dump(avg, f, indent=2)
    print(f"  Averaged stats written to {avg_path}")
    print_summary(avg)

    print()
    print("=== Benchmark complete ===")
    print(f"  Intermediates: {inter_dir}")
    print(f"  Timing runs:   {timing_dir}")
    print(f"  Average stats: {avg_path}")


if __name__ == "__main__":
    main()
