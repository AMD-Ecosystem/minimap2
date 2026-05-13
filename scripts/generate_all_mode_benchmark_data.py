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
generate_all_mode_benchmark_data.py
Run generate_benchmark_data.py across multiple minimap2 execution modes
and collect timing + intermediate data for each.

Modes:
  cpu_t<N>       CPU multi-threaded  (-t N, default 3)
  cpu_t1         CPU single-threaded (-t 1)
  gpu_chain_t1   GPU chain only      (--gpu-chain --gpu-cfg <cfg>)
  gpu_chain_t<N> GPU chain only      (-t N --gpu-chain --gpu-cfg <cfg>)
  gpu_align_t1   GPU align only      (--gpu-align)
  gpu_align_t<N> GPU align only      (-t N --gpu-align)
  gpu_both_t1    GPU chain + align   (--gpu-chain --gpu-align --gpu-cfg <cfg>)
  gpu_both_t<N>  GPU chain + align   (-t N --gpu-chain --gpu-align --gpu-cfg <cfg>)

Usage:
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq [OPTIONS]

Examples:
  # All 5 modes, 3 timing runs each
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -n 3

  # CPU-only (skip GPU)
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq --skip-gpu

  # Custom thread count for multi-threaded / GPU modes
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -t 8

  # Specific modes only
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq --modes cpu_t1 gpu_both

  # Pass extra minimap2 flags
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -- --cs --MD
"""

import argparse
import json
import os
import queue
import re
import subprocess
import sys
import threading
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Dict, List, Optional


# ─────────────────────────────────────────────────────────────────────────────
# Mode definitions
# ─────────────────────────────────────────────────────────────────────────────

@dataclass
class Mode:
    name: str
    description: str
    threads: int
    extra_flags: List[str] = field(default_factory=list)
    is_gpu: bool = False
    needs_gpu_cfg: bool = False


def get_modes(threads: int) -> List[Mode]:
    """Return mode definitions using the given thread count for multi-threaded modes."""
    return [
        Mode(f"cpu_t{threads}", f"CPU Multi-threaded ({threads} threads)", threads=threads),
        Mode("cpu_t1", "CPU Single-threaded (1 thread)", threads=1),
        Mode("gpu_chain_t1", "GPU Chain Only (1 thread)", threads=1,
             extra_flags=["--gpu-chain"], is_gpu=True, needs_gpu_cfg=True),
        Mode(f"gpu_chain_t{threads}", f"GPU Chain Only ({threads} threads)", threads=threads,
             extra_flags=["--gpu-chain"], is_gpu=True, needs_gpu_cfg=True),
        Mode("gpu_align_t1", "GPU Align Only (1 thread)", threads=1,
             extra_flags=["--gpu-align"], is_gpu=True),
        Mode(f"gpu_align_t{threads}", f"GPU Align Only ({threads} threads)", threads=threads,
             extra_flags=["--gpu-align"], is_gpu=True),
        Mode("gpu_both_t1", "GPU Chain + Align (1 thread)", threads=1,
             extra_flags=["--gpu-chain", "--gpu-align"], is_gpu=True, needs_gpu_cfg=True),
        Mode(f"gpu_both_t{threads}", f"GPU Chain + Align ({threads} threads)", threads=threads,
             extra_flags=["--gpu-chain", "--gpu-align"], is_gpu=True, needs_gpu_cfg=True),
    ]


def get_mode_names(threads: int) -> List[str]:
    """Return the list of valid --modes choices for the given thread count."""
    return [m.name for m in get_modes(threads)]


# ─────────────────────────────────────────────────────────────────────────────
# Helpers
# ─────────────────────────────────────────────────────────────────────────────

class Colors:
    GREEN = '\033[0;32m'
    RED = '\033[0;31m'
    YELLOW = '\033[1;33m'
    BLUE = '\033[0;34m'
    BOLD = '\033[1m'
    NC = '\033[0m'

    @classmethod
    def disable(cls):
        cls.GREEN = cls.RED = cls.YELLOW = cls.BLUE = cls.BOLD = cls.NC = ''


def detect_gpu_count() -> int:
    """Detect the number of AMD GPUs available.

    Detection order:
      1. MM2_GPU_COUNT env var (explicit override)
      2. HIP_VISIBLE_DEVICES / ROCR_VISIBLE_DEVICES env var
      3. hipGetDeviceCount via libamdhip64.so (most accurate, respects
         ROCR_VISIBLE_DEVICES, works in containers with HIP runtime)
      4. rocminfo agent count (fallback when HIP runtime unavailable)
    """
    override = os.environ.get("MM2_GPU_COUNT")
    if override is not None:
        return int(override)

    for env_var in ("HIP_VISIBLE_DEVICES", "ROCR_VISIBLE_DEVICES"):
        val = os.environ.get(env_var)
        if val is not None:
            return len([x for x in val.split(",") if x.strip()])

    try:
        import ctypes
        hip = None
        for lib in ("libamdhip64.so", "/opt/rocm/lib/libamdhip64.so"):
            try:
                hip = ctypes.CDLL(lib)
                break
            except OSError:
                continue
        if hip is not None:
            count = ctypes.c_int(0)
            if hip.hipGetDeviceCount(ctypes.byref(count)) == 0 and count.value > 0:
                return count.value
    except (OSError, AttributeError):
        pass

    try:
        result = subprocess.run(
            ["rocminfo"],
            capture_output=True, text=True, timeout=10,
        )
        if result.returncode == 0:
            # Split rocminfo output into agent blocks (delimited by *****)
            # and count blocks that have a Vendor Name other than "CPU".
            blocks = re.split(r'\*{7,}', result.stdout)
            gpu_count = 0
            for block in blocks:
                if re.search(r'Marketing Name:', block):
                    vendor = re.search(r'Vendor Name:\s+(\S+)', block)
                    if vendor and vendor.group(1) != 'CPU':
                        gpu_count += 1
            if gpu_count > 0:
                return gpu_count
    except (FileNotFoundError, subprocess.TimeoutExpired):
        pass

    return 0


def print_header(msg: str):
    print(f"\n{Colors.BLUE}{Colors.BOLD}{'=' * 72}{Colors.NC}")
    print(f"{Colors.BLUE}{Colors.BOLD}{msg}{Colors.NC}")
    print(f"{Colors.BLUE}{Colors.BOLD}{'=' * 72}{Colors.NC}\n")


def print_mode_header(msg: str):
    print(f"\n{Colors.YELLOW}--- {msg} ---{Colors.NC}")


def load_avg_json(path: Path) -> Optional[dict]:
    if path.exists():
        with open(path) as f:
            return json.load(f)
    return None


# ─────────────────────────────────────────────────────────────────────────────
# Run a single mode
# ─────────────────────────────────────────────────────────────────────────────

def run_mode(
    mode: Mode,
    *,
    script: Path,
    ref: str,
    query: str,
    outdir: Path,
    n_runs: int,
    preset: Optional[str],
    build_preset: str,
    binary: Optional[str],
    skip_build: bool,
    gpu_cfg: Optional[str],
    extra_mm2_args: List[str],
    gpu_id: Optional[int] = None,
) -> Optional[dict]:
    """Invoke generate_benchmark_data.py for a single mode, return avg JSON."""
    mode_dir = outdir / mode.name
    print_mode_header(f"{mode.name}: {mode.description}")

    # Skip if averaged stats already exist
    avg_path = mode_dir / "timer_summary_avg.json"
    existing = load_avg_json(avg_path)
    if existing is not None:
        print(f"{Colors.GREEN}  SKIP – {avg_path} already exists "
              f"(wall {existing.get('wall_time_sec', 0):.4f}s){Colors.NC}")
        return existing

    cmd = [
        sys.executable, str(script),
        "-r", ref,
        "-q", query,
        "-n", str(n_runs),
        "-t", str(mode.threads),
        "-o", str(mode_dir),
    ]
    if preset:
        cmd += ["-p", preset]
    if skip_build:
        cmd += ["-B"]
    cmd += ["--build-preset", build_preset]
    if binary:
        cmd += ["--binary", binary]

    # Build extra minimap2 args for this mode
    mm2_extra = list(mode.extra_flags)
    if mode.needs_gpu_cfg and gpu_cfg:
        mm2_extra += ["--gpu-cfg", gpu_cfg]
    mm2_extra += extra_mm2_args

    if mm2_extra:
        cmd += ["--"]
        cmd += mm2_extra

    env = os.environ.copy()
    gpu_label = ""
    if gpu_id is not None:
        env["HIP_VISIBLE_DEVICES"] = str(gpu_id)
        gpu_label = f"  [GPU {gpu_id}]"

    print(f"{gpu_label}  Command: {' '.join(cmd)}")

    result = subprocess.run(cmd, env=env)
    if result.returncode != 0:
        print(f"{Colors.RED}{gpu_label}  FAILED (exit code {result.returncode}){Colors.NC}")
        return None

    avg_path = mode_dir / "timer_summary_avg.json"
    avg = load_avg_json(avg_path)
    if avg is None:
        print(f"{Colors.RED}{gpu_label}  WARNING: {avg_path} not found{Colors.NC}")
    else:
        print(f"{Colors.GREEN}{gpu_label}  OK – avg wall time: {avg.get('wall_time_sec', 0):.4f}s{Colors.NC}")
    return avg


# ─────────────────────────────────────────────────────────────────────────────
# Summary
# ─────────────────────────────────────────────────────────────────────────────

def print_summary(results: Dict[str, Optional[dict]], modes: List[Mode]):
    """Print a side-by-side comparison table."""
    print_header("DATA GENERATION SUMMARY")

    # Use the first mode (multi-threaded CPU) as baseline
    baseline_name = modes[0].name if modes else ""
    baseline = results.get(baseline_name)
    baseline_wall = baseline.get("wall_time_sec", 0) if baseline else 0

    # Collect all stage names from any result
    stage_names: List[str] = []
    for avg in results.values():
        if avg and "stages" in avg:
            for sn in avg["stages"]:
                if sn not in stage_names:
                    stage_names.append(sn)

    # ── Header row ──
    name_w = 20
    col_w = 16
    hdr = f"{'':>{name_w}}"
    sep = f"{'─' * name_w}"
    for m in modes:
        if m.name in results:
            hdr += f" | {m.name:^{col_w}}"
            sep += f"-+-{'─' * col_w}"
    print(hdr)
    print(sep)

    # ── Per-stage rows ──
    for sn in stage_names:
        row = f"{sn:>{name_w}}"
        for m in modes:
            avg = results.get(m.name)
            if avg and sn in avg.get("stages", {}):
                val = avg["stages"][sn].get("sum_sec", 0)
                row += f" | {val:>{col_w}.4f}"
            else:
                row += f" | {'N/A':>{col_w}}"
        print(row)

    print(sep)

    # ── Wall time ──
    row = f"{'wall_time':>{name_w}}"
    for m in modes:
        avg = results.get(m.name)
        if avg:
            val = avg.get("wall_time_sec", 0)
            row += f" | {val:>{col_w}.4f}"
        else:
            row += f" | {'N/A':>{col_w}}"
    print(row)

    # ── Speedup vs baseline ──
    if baseline_wall > 0:
        row = f"{'speedup vs ' + baseline_name:>{name_w}}"
        for m in modes:
            avg = results.get(m.name)
            if avg:
                wall = avg.get("wall_time_sec", 0)
                if wall > 0:
                    speedup = baseline_wall / wall
                    color = Colors.GREEN if speedup >= 1.0 else Colors.YELLOW
                    row += f" | {color}{speedup:>{col_w}.2f}x{Colors.NC}"
                else:
                    row += f" | {'N/A':>{col_w}}"
            else:
                row += f" | {'FAIL':>{col_w}}"
        print(row)

    print()


def export_json(results: Dict[str, Optional[dict]], modes: List[Mode], outdir: Path,
                ref: str, query: str):
    """Write combined results JSON."""
    data = {
        "metadata": {
            "timestamp": datetime.now().isoformat(),
            "reference": ref,
            "query": query,
            "output_dir": str(outdir),
        },
        "modes": {},
    }
    for m in modes:
        avg = results.get(m.name)
        data["modes"][m.name] = {
            "description": m.description,
            "threads": m.threads,
            "is_gpu": m.is_gpu,
            "avg": avg,
        }

    out_path = outdir / "all_mode_results.json"
    with open(out_path, "w") as f:
        json.dump(data, f, indent=2)
    print(f"Results exported to {out_path}")


# ─────────────────────────────────────────────────────────────────────────────
# Main
# ─────────────────────────────────────────────────────────────────────────────

def main():
    parser = argparse.ArgumentParser(
        description="Run generate_benchmark_data.py across multiple minimap2 modes "
                    "and collect timing + intermediate data for each.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
MODES:
  cpu_t<N>        CPU multi-threaded  (-t N, default 3)
  cpu_t1          CPU single-threaded (-t 1)
  gpu_chain_t1    GPU chain only      (1 thread)
  gpu_chain_t<N>  GPU chain only      (-t N threads)
  gpu_align_t1    GPU align only      (1 thread)
  gpu_align_t<N>  GPU align only      (-t N threads)
  gpu_both_t1     GPU chain + align   (1 thread)
  gpu_both_t<N>   GPU chain + align   (-t N threads)

EXAMPLES:
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -n 3
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq --skip-gpu
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -t 8
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq --modes cpu_t1 gpu_both
  python3 scripts/generate_all_mode_benchmark_data.py -r ref.fa -q reads.fq -- --cs --MD
""",
    )

    script_dir = Path(__file__).resolve().parent
    workspace_dir = script_dir.parent

    parser.add_argument("-r", "--ref", required=True, help="Reference FASTA")
    parser.add_argument("-q", "--query", required=True, help="Query FASTA/FASTQ")
    parser.add_argument(
        "-n", "--runs", type=int, default=5,
        help="Number of timing runs per mode (default: 5)",
    )
    parser.add_argument(
        "-t", "--threads", type=int, default=3,
        help="Number of threads for multi-threaded / GPU modes (default: 3)",
    )
    parser.add_argument(
        "-o", "--outdir", default=None,
        help="Root output directory (default: <repo>/all_mode_data)",
    )
    parser.add_argument(
        "-p", "--preset", default=None,
        help="Minimap2 preset, e.g. map-ont",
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
        "-B", "--skip-build", action="store_true",
        help="Skip the build step (only first mode builds by default)",
    )
    parser.add_argument(
        "--gpu-cfg", default=str(workspace_dir / "configs" / "gpu_config.json"),
        help="GPU config file path (default: configs/gpu_config.json)",
    )
    parser.add_argument(
        "--skip-gpu", action="store_true",
        help="Skip all GPU modes",
    )
    parser.add_argument(
        "--modes", nargs="+", default=None,
        help="Run only these modes (default: all). "
             "Valid names depend on -t; use --list-modes to see them.",
    )
    parser.add_argument(
        "--no-color", action="store_true",
        help="Disable colored output",
    )
    parser.add_argument(
        "--export-json", action="store_true",
        help="Export combined results to all_mode_results.json",
    )

    args, extra_mm2_args = parser.parse_known_args()
    if extra_mm2_args and extra_mm2_args[0] == "--":
        extra_mm2_args = extra_mm2_args[1:]

    if args.no_color:
        Colors.disable()

    outdir = Path(args.outdir) if args.outdir else workspace_dir / "all_mode_data"
    outdir.mkdir(parents=True, exist_ok=True)

    gen_script = script_dir / "generate_benchmark_data.py"
    if not gen_script.exists():
        print(f"ERROR: {gen_script} not found", file=sys.stderr)
        sys.exit(1)

    # Build mode list using the requested thread count
    all_modes = get_modes(args.threads)
    valid_names = get_mode_names(args.threads)

    # Validate --modes names
    if args.modes:
        bad = [n for n in args.modes if n not in valid_names]
        if bad:
            print(f"ERROR: Unknown mode(s): {', '.join(bad)}", file=sys.stderr)
            print(f"  Valid modes for -t {args.threads}: {', '.join(valid_names)}", file=sys.stderr)
            sys.exit(1)

    # Select modes
    selected_modes = []
    for m in all_modes:
        if args.modes and m.name not in args.modes:
            continue
        if args.skip_gpu and m.is_gpu:
            continue
        selected_modes.append(m)

    if not selected_modes:
        print("ERROR: No modes selected", file=sys.stderr)
        sys.exit(1)

    # ── Detect GPUs ──
    gpu_count = detect_gpu_count()
    gpu_modes = [m for m in selected_modes if m.is_gpu]
    cpu_modes = [m for m in selected_modes if not m.is_gpu]

    if gpu_modes and gpu_count == 0:
        print(f"{Colors.RED}WARNING: No GPUs detected but GPU modes requested.{Colors.NC}")
        print(f"  GPU modes will still run but without HIP_VISIBLE_DEVICES assignment.")

    print_header("Minimap2 Multi-Mode Data Generation")
    print(f"  Reference:  {args.ref}")
    print(f"  Query:      {args.query}")
    print(f"  Threads:    {args.threads}")
    print(f"  Runs/mode:  {args.runs}")
    print(f"  Output:     {outdir}")
    print(f"  GPUs:       {gpu_count}")
    print(f"  Modes:      {', '.join(m.name for m in selected_modes)}")
    print(f"  CPU modes:  {', '.join(m.name for m in cpu_modes) or 'none'}")
    print(f"  GPU modes:  {', '.join(m.name for m in gpu_modes) or 'none'}")
    if extra_mm2_args:
        print(f"  Extra args: {' '.join(extra_mm2_args)}")
    print()

    # ── Build step (sequential, before concurrent runs) ──
    if not args.skip_build and not args.binary:
        print_mode_header("Pre-build step")
        build_dir = workspace_dir / "out" / args.build_preset / "build"
        build_dir.mkdir(parents=True, exist_ok=True)

        rc = subprocess.run(
            ["cmake", "--preset", args.build_preset],
            cwd=str(workspace_dir),
            capture_output=True, text=True,
        )
        if rc.returncode != 0:
            lines = (rc.stdout + rc.stderr).strip().splitlines()
            for line in lines[-5:]:
                print(f"  {line}")
            print(f"{Colors.RED}CMake configure failed{Colors.NC}", file=sys.stderr)
            sys.exit(1)

        rc = subprocess.run(
            ["cmake", "--build", str(build_dir), "--target", "minimap2_tool",
             f"-j{os.cpu_count()}"],
            capture_output=True, text=True,
        )
        lines = (rc.stdout + rc.stderr).strip().splitlines()
        for line in lines[-3:]:
            print(f"  {line}")
        if rc.returncode != 0:
            print(f"{Colors.RED}Build failed{Colors.NC}", file=sys.stderr)
            sys.exit(1)
        print(f"{Colors.GREEN}  Build OK{Colors.NC}")
        print()

    # ── GPU ID pool — one GPU per mode at a time ──
    gpu_pool: queue.Queue[int] = queue.Queue()
    for i in range(gpu_count):
        gpu_pool.put(i)

    results: Dict[str, Optional[dict]] = {}
    results_lock = threading.Lock()

    def _run_one(mode: Mode) -> None:
        """Run a single mode, acquiring a GPU from the pool if needed."""
        gpu_id = None
        if mode.is_gpu and gpu_count > 0:
            gpu_id = gpu_pool.get()  # blocks until a GPU is free
        try:
            avg = run_mode(
                mode,
                script=gen_script,
                ref=args.ref,
                query=args.query,
                outdir=outdir,
                n_runs=args.runs,
                preset=args.preset,
                build_preset=args.build_preset,
                binary=args.binary,
                skip_build=True,  # already built above
                gpu_cfg=args.gpu_cfg,
                extra_mm2_args=extra_mm2_args,
                gpu_id=gpu_id,
            )
            with results_lock:
                results[mode.name] = avg
        finally:
            if gpu_id is not None:
                gpu_pool.put(gpu_id)

    # ── Run all modes concurrently ──
    max_workers = len(selected_modes)
    print_mode_header(f"Launching {len(selected_modes)} modes concurrently (max workers: {max_workers})")

    with ThreadPoolExecutor(max_workers=max_workers) as executor:
        futures = {executor.submit(_run_one, m): m for m in selected_modes}
        for future in as_completed(futures):
            mode = futures[future]
            try:
                future.result()
            except Exception as e:
                print(f"{Colors.RED}  {mode.name} raised: {e}{Colors.NC}")
                with results_lock:
                    results[mode.name] = None

    # Summary
    active = [m for m in selected_modes if m.name in results]
    print_summary(results, active)

    if args.export_json:
        export_json(results, active, outdir, args.ref, args.query)

    # Overall status
    failed = [m.name for m in active if results.get(m.name) is None]
    if failed:
        print(f"{Colors.RED}FAILED modes: {', '.join(failed)}{Colors.NC}")
        return 1

    print(f"{Colors.GREEN}All {len(active)} modes completed successfully.{Colors.NC}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
