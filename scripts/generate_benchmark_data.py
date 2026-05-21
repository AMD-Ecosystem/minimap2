#!/usr/bin/env python3
"""
generate_benchmark_data.py - Build, generate intermediates, and collect averaged timing stats
for the AMD minimap2 fork.

Usage:
    python3 scripts/generate_benchmark_data.py -r <ref.fa> -q <query.fa> [options]

Options:
    -r, --ref REF           Reference FASTA (required)
    -q, --query QUERY       Query FASTA (required)
    -n, --runs N            Number of timing runs (default: 5; 0 to skip timing)
    -t, --threads THREADS   Number of threads (default: 3)
    -o, --outdir OUTDIR     Output directory (default: ./benchmark_output)
    -p, --preset PRESET     Minimap2 preset, e.g. map-ont (default: none)
    -B, --skip-build        Skip build step
    --skip-intermediates    Skip intermediate dump generation
    --build-preset PRESET   CMake build preset (default: amd-default)
    --binary PATH           Explicit path to minimap2 binary (overrides auto-detect)
    --dump-format FMT       Dump format: JSON or FLATBUF (default: FLATBUF)
    -- [MINIMAP2_ARGS]      Extra arguments passed directly to minimap2
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import time
import zipfile
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

import zstandard as zstd
from tqdm import tqdm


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
                 intermediates=False, dump_format="FLATBUF", extra_args=None):
    """Run minimap2 with --extra-out-dir and optionally --dump-intermediates."""
    cmd = [str(binary)]
    if preset:
        cmd += ["-x", preset]
    cmd += ["-t", str(threads)]
    cmd += ["--extra-out-dir", str(outdir)]
    if intermediates:
        cmd += [f"--dump-intermediates={dump_format}"]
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


def generate_intermediates(binary, ref, query, threads, inter_dir, preset,
                           dump_format, extra_args, compress=False):
    """Step 2: Generate intermediate dumps (seeds/chains/alignments)."""
    print(f"=== Generating intermediate dump ({dump_format}) ===")
    if (inter_dir / "stats" / "timer_summary.json").exists():
        print(f"  Intermediates already exist at {inter_dir}, skipping.")
        return

    if inter_dir.exists():
        shutil.rmtree(inter_dir)
    run_minimap2(
        binary, ref, query, threads, inter_dir,
        preset=preset, intermediates=True,
        dump_format=dump_format, extra_args=extra_args,
    )
    if compress:
        _compress_intermediates(inter_dir, dump_format)
    print(f"  Intermediates written to {inter_dir}")


def _compress_one(src_path):
    """Read file and zstd-compress in memory.  Return (src_path, orig_size, compressed_bytes)."""
    src = Path(src_path)
    orig_size = src.stat().st_size
    with open(src, "rb") as f:
        raw = f.read()
    cctx = zstd.ZstdCompressor(level=3)
    return src, orig_size, cctx.compress(raw)


def _compress_intermediates(inter_dir, dump_format):
    """Parallel compress individual files, pack into a ZIP (store mode) archive."""
    if dump_format == "FLATBUF":
        files = sorted(inter_dir.glob("*.bin"))
    elif dump_format == "JSON":
        files = []
        for subdir in ("seeds", "chains", "alignments"):
            d = inter_dir / subdir
            if d.is_dir():
                files.extend(sorted(d.glob("*.json")))
    else:
        return

    if not files:
        return

    n_workers = min(os.cpu_count() or 4, len(files))
    print(f"  Compressing {len(files)} files (zstd) with {n_workers} parallel workers ...")
    t0 = time.time()

    zip_path = inter_dir / "intermediates.zip"
    total_orig = 0
    total_cmp = 0
    n_packed = 0
    to_delete = []

    with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_STORED) as zf, \
         ThreadPoolExecutor(max_workers=n_workers) as pool:
        futures = {
            pool.submit(_compress_one, f): str(f.relative_to(inter_dir)) + ".zst"
            for f in files
        }

        for future in tqdm(as_completed(futures), total=len(futures),
                           desc="Compressing", unit="file"):
            arcname = futures[future]
            src, orig_size, cmp_data = future.result()
            total_orig += orig_size
            total_cmp += len(cmp_data)
            n_packed += 1
            zf.writestr(arcname, cmp_data)
            to_delete.append(src)

    # Delete originals only after zip is fully written and closed
    for src in to_delete:
        src.unlink()

    elapsed = time.time() - t0
    orig_mb = total_orig / 1e6
    cmp_mb = total_cmp / 1e6
    zip_mb = zip_path.stat().st_size / 1e6
    ratio = (cmp_mb / orig_mb * 100) if orig_mb > 0 else 0
    print(f"  Compressed {orig_mb:.0f} MB -> {cmp_mb:.0f} MB "
          f"({ratio:.0f}%) in {elapsed:.1f}s")
    print(f"  Archive: {zip_mb:.0f} MB ({n_packed} files)")

    # Remove empty subdirs (JSON case)
    for subdir in ("seeds", "chains", "alignments"):
        d = inter_dir / subdir
        if d.is_dir() and not any(d.iterdir()):
            d.rmdir()


def run_timing(binary, ref, query, threads, outdir, n_runs, preset, extra_args):
    """Steps 3-4: Run timing iterations and compute averaged stats."""
    timing_dir = outdir / "timing_runs"
    timing_dir.mkdir(parents=True, exist_ok=True)

    print(f"=== Running {n_runs} timing iterations ===")
    for i in range(1, n_runs + 1):
        run_dir = timing_dir / f"run_{i}"
        stat_file = run_dir / "stats" / "timer_summary.json"
        if stat_file.exists():
            print(f"  Run {i}/{n_runs} already has stats, skipping.")
            continue
        run_minimap2(
            binary, ref, query, threads, run_dir,
            preset=preset, intermediates=False, extra_args=extra_args,
        )
        print(f"  Run {i}/{n_runs} done")
    print()

    print(f"=== Computing average timing stats across {n_runs} runs ===")
    summaries = collect_summaries(timing_dir, n_runs)
    if not summaries:
        print("ERROR: No timer_summary.json files found", file=sys.stderr)
        sys.exit(1)

    avg = compute_average(summaries)
    avg_path = outdir / "timer_summary_avg.json"
    with open(avg_path, "w") as f:
        json.dump(avg, f, indent=2)
    print(f"  Averaged stats written to {avg_path}")
    print_summary(avg)

    return timing_dir, avg_path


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
    parser.add_argument(
        "--dump-format", choices=["JSON", "FLATBUF"], default="FLATBUF",
        help="Dump format for intermediates: JSON or FLATBUF (default: FLATBUF)",
    )
    parser.add_argument(
        "--skip-intermediates", action="store_true",
        help="Skip intermediate dump generation (Step 2)",
    )
    parser.add_argument(
        "--compress", action="store_true",
        help="Compress intermediate dumps after generation (zstd + .zip archive)",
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
    if args.skip_intermediates:
        print("=== Skipping intermediate dump generation (--skip-intermediates) ===")
    else:
        generate_intermediates(
            binary, args.ref, args.query, args.threads, inter_dir,
            args.preset, args.dump_format, extra_mm2_args,
            compress=args.compress,
        )

    # ── Steps 3-4: Timing runs + averaging ─────────────────────────────────
    timing_dir = None
    avg_path = None
    if args.runs > 0:
        timing_dir, avg_path = run_timing(
            binary, args.ref, args.query, args.threads, outdir,
            args.runs, args.preset, extra_mm2_args,
        )
    else:
        print("=== Skipping timing runs (--runs 0) ===")

    print()
    print("=== Benchmark complete ===")
    print(f"  Intermediates: {inter_dir}")
    if timing_dir:
        print(f"  Timing runs:   {timing_dir}")
        print(f"  Average stats: {avg_path}")


if __name__ == "__main__":
    main()
