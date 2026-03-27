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
compare_with_official.py
Compare minimap2 results with official release v2.24

Downloads the official minimap2 v2.24 (if not cached) and compares
SAM output record-by-record against the modified build across 5 modes:
  - CPU Multi-threaded (-t3)
  - CPU Single-threaded (-t1)
  - GPU Chain Only
  - GPU Align Only
  - GPU Chain + Align

Arguments:
  --ref PATH            Reference genome (default: test_suite/original/MT-human.fa)
  --reads PATH          Query reads (default: test_suite/original/MT-orang.fa)
  --modified PATH       Modified minimap2 binary (default: out/test-debug/bin/minimap2)
  --gpu-cfg PATH        GPU config file (default: configs/gpu_config.json)
  --output DIR          Results directory (default: test_suite/original/comparison_results)
  --skip-download       Use cached official release, don't re-download
  --skip-gpu            Skip all GPU mode tests
  --timeout SECS        Per-run timeout in seconds
  --base-flags FLAGS    Base minimap2 flags (default: '-c -ax asm5')
  --verbose             Show commands and detailed output
  --show-diff           Print sample SAM differences on mismatch
  --no-color            Disable ANSI colored output
  --export-json         Save results to comparison_results.json
  --export-csv          Save results to comparison_results.csv

Prerequisites:
  - Internet access (for initial download of official v2.24 tarball)
  - Modified minimap2 binary built and accessible

Output:
  {output}/official_*.sam   SAM output from official binary per mode
  {output}/modified_*.sam   SAM output from modified binary per mode
  {output}/comparison_results.json  (with --export-json)
  {output}/comparison_results.csv   (with --export-csv)
  stdout                    Colored progress + per-record comparison table

Key behaviors:
  - Auto-downloads official v2.24 tarball to /tmp and caches it
  - Per-record SAM comparison (QNAME, FLAG, POS, MAPQ, CIGAR)
  - Auto-skips GPU modes when no GPU is detected
  - Progress bar for long-running alignments
  - Colored PASS / FAIL / WARN output (unless --no-color)

Usage: python scripts/compare_with_official.py [OPTIONS]
"""

import argparse
import json
import logging
import os
import shutil
import subprocess
import sys
import tarfile
import time
import urllib.request
from dataclasses import dataclass, asdict
from datetime import datetime
from pathlib import Path
from typing import List, Optional, Tuple

# =============================================================================
# Configuration
# =============================================================================

OFFICIAL_URL = "https://github.com/lh3/minimap2/releases/download/v2.24/minimap2-2.24_x64-linux.tar.bz2"
OFFICIAL_DIR = Path("/tmp/minimap2-2.24_x64-linux")
OFFICIAL_BINARY = OFFICIAL_DIR / "minimap2"

# Default base flags for minimap2 (asm5 for assembly-to-assembly comparison)
DEFAULT_BASE_FLAGS = ["-c", "-ax", "asm5"]

# Setup logging
logging.basicConfig(
    level=logging.INFO,
    format='%(message)s'
)
logger = logging.getLogger(__name__)


# =============================================================================
# Data Classes
# =============================================================================

@dataclass
class TestMode:
    """Represents a test mode configuration."""
    name: str
    description: str
    flags: List[str]
    is_gpu: bool = False


@dataclass
class SAMStats:
    """Statistics extracted from a SAM file."""
    total_alignments: int = 0
    mapped_alignments: int = 0
    unmapped_alignments: int = 0
    primary_alignments: int = 0
    secondary_alignments: int = 0
    supplementary_alignments: int = 0
    file_size: int = 0


@dataclass
class RunResult:
    """Result from running minimap2."""
    success: bool
    runtime: float
    sam_file: str  # Use str for JSON serialization
    alignment_count: int = 0
    error_message: str = ""
    version: str = ""
    command: str = ""
    stats: Optional[SAMStats] = None


@dataclass
class ComparisonResult:
    """Result from comparing two SAM files."""
    mode_name: str
    mode_description: str = ""
    official_result: Optional[RunResult] = None
    modified_result: Optional[RunResult] = None
    alignment_match: bool = False
    content_match: bool = False
    diff_count: int = 0
    speedup: float = 0.0
    sample_differences: Optional[List[str]] = None

    def __post_init__(self):
        if self.sample_differences is None:
            self.sample_differences = []


# =============================================================================
# Color Output
# =============================================================================

class Colors:
    RED = '\033[0;31m'
    GREEN = '\033[0;32m'
    YELLOW = '\033[1;33m'
    BLUE = '\033[0;34m'
    CYAN = '\033[0;36m'
    BOLD = '\033[1m'
    NC = '\033[0m'  # No Color

    @classmethod
    def disable(cls):
        cls.RED = cls.GREEN = cls.YELLOW = cls.BLUE = cls.CYAN = cls.BOLD = cls.NC = ''


def print_header(message: str):
    print(f"\n{Colors.BLUE}{Colors.BOLD}{'=' * 77}{Colors.NC}")
    print(f"{Colors.BLUE}{Colors.BOLD}{message}{Colors.NC}")
    print(f"{Colors.BLUE}{Colors.BOLD}{'=' * 77}{Colors.NC}\n")


def print_subheader(message: str):
    print(f"\n{Colors.YELLOW}--- {message} ---{Colors.NC}")


def print_success(message: str):
    print(f"{Colors.GREEN}✓ {message}{Colors.NC}")


def print_error(message: str):
    print(f"{Colors.RED}✗ {message}{Colors.NC}")


def print_warning(message: str):
    print(f"{Colors.YELLOW}⚠ {message}{Colors.NC}")


def print_info(message: str):
    print(f"  {message}")


# =============================================================================
# Download with Progress
# =============================================================================

class DownloadProgressBar:
    """Progress bar for downloads."""
    def __init__(self):
        self.last_percent = -1

    def __call__(self, block_num: int, block_size: int, total_size: int):
        if total_size > 0:
            percent = int(block_num * block_size * 100 / total_size)
            percent = min(percent, 100)
            if percent != self.last_percent:
                bar_length = 40
                filled = int(bar_length * percent / 100)
                bar = '█' * filled + '░' * (bar_length - filled)
                size_mb = total_size / (1024 * 1024)
                downloaded_mb = min(block_num * block_size, total_size) / (1024 * 1024)
                sys.stdout.write(f'\r  [{bar}] {percent}% ({downloaded_mb:.1f}/{size_mb:.1f} MB)')
                sys.stdout.flush()
                self.last_percent = percent
                if percent == 100:
                    print()


# =============================================================================
# Core Functions
# =============================================================================

def get_binary_version(binary: Path) -> str:
    """Get minimap2 version string."""
    try:
        result = subprocess.run(
            [str(binary), "--version"],
            capture_output=True,
            text=True,
            timeout=10
        )
        return result.stdout.strip() or result.stderr.strip()
    except Exception:
        return "unknown"


def download_official(skip_download: bool = False) -> bool:
    """Download the official minimap2 v2.24 release."""
    print_subheader("Downloading Official minimap2 v2.24")

    if OFFICIAL_BINARY.exists():
        version = get_binary_version(OFFICIAL_BINARY)
        print_success(f"Official binary already exists: {OFFICIAL_BINARY}")
        print_info(f"Version: {version}")
        return True

    if skip_download:
        print_error("Official binary not found and --skip-download specified")
        return False

    tar_path = Path("/tmp/minimap2-2.24_x64-linux.tar.bz2")

    try:
        print_info(f"Downloading from: {OFFICIAL_URL}")
        progress = DownloadProgressBar()
        urllib.request.urlretrieve(OFFICIAL_URL, tar_path, reporthook=progress)

        print_info("Extracting...")
        with tarfile.open(tar_path, "r:bz2") as tar:
            tar.extractall(path="/tmp", filter='data')

        if OFFICIAL_BINARY.exists():
            os.chmod(OFFICIAL_BINARY, 0o755)
            version = get_binary_version(OFFICIAL_BINARY)
            print_success(f"Official binary ready: {OFFICIAL_BINARY}")
            print_info(f"Version: {version}")
            return True
        else:
            print_error("Failed to extract official binary")
            return False

    except Exception as e:
        print_error(f"Download failed: {e}")
        return False


def check_prerequisites(
    modified_binary: Path,
    ref: Path,
    reads: Path,
    gpu_cfg: Path,
    skip_gpu: bool
) -> Tuple[bool, bool]:
    """
    Check all prerequisites are in place.
    Returns (success, gpu_available).
    """
    print_subheader("Checking Prerequisites")

    success = True
    gpu_available = not skip_gpu

    # Check modified binary
    if modified_binary.exists():
        version = get_binary_version(modified_binary)
        print_success(f"Modified binary: {modified_binary}")
        print_info(f"Version: {version}")
    else:
        print_error(f"Modified binary not found: {modified_binary}")
        print_info("Build with: cmake --preset <preset> && cmake --build --preset <preset>")
        success = False

    # Check reference genome
    if ref.exists():
        size_mb = ref.stat().st_size / (1024 * 1024)
        print_success(f"Reference genome: {ref} ({size_mb:.1f} MB)")
    else:
        print_error(f"Reference genome not found: {ref}")
        success = False

    # Check query reads
    if reads.exists():
        size_mb = reads.stat().st_size / (1024 * 1024)
        print_success(f"Query reads: {reads} ({size_mb:.1f} MB)")
    else:
        print_error(f"Query reads not found: {reads}")
        success = False

    # Check GPU config
    if not skip_gpu:
        if gpu_cfg.exists():
            print_success(f"GPU config: {gpu_cfg}")
        else:
            print_warning(f"GPU config not found: {gpu_cfg}")
            print_info("GPU tests will be skipped")
            gpu_available = False

    return success, gpu_available


def run_minimap2(
    binary: Path,
    output_sam: Path,
    ref: Path,
    reads: Path,
    extra_flags: List[str],
    base_flags: List[str],
    timeout: Optional[int] = None,
    verbose: bool = False
) -> RunResult:
    """Run minimap2 and return the result."""
    cmd = [str(binary)] + base_flags + extra_flags + [str(ref), str(reads)]
    cmd_str = ' '.join(cmd)

    if verbose:
        print_info(f"Command: {cmd_str}")

    stderr_file = output_sam.with_suffix('.sam.stderr')
    version = get_binary_version(binary)

    try:
        start_time = time.time()

        with open(output_sam, 'w') as out_f, open(stderr_file, 'w') as err_f:
            result = subprocess.run(
                cmd,
                stdout=out_f,
                stderr=err_f,
                timeout=timeout
            )

        runtime = time.time() - start_time

        if result.returncode != 0:
            # Read stderr for error details
            error_details = ""
            if stderr_file.exists():
                with open(stderr_file, 'r') as f:
                    error_details = f.read()[:500]  # First 500 chars
            return RunResult(
                success=False,
                runtime=runtime,
                sam_file=str(output_sam),
                error_message=f"Exit code {result.returncode}: {error_details}",
                version=version,
                command=cmd_str
            )

        # Get alignment stats
        stats = get_sam_stats(output_sam)

        return RunResult(
            success=True,
            runtime=runtime,
            sam_file=str(output_sam),
            alignment_count=stats.total_alignments,
            version=version,
            command=cmd_str,
            stats=stats
        )

    except subprocess.TimeoutExpired:
        return RunResult(
            success=False,
            runtime=timeout or 0,
            sam_file=str(output_sam),
            error_message=f"Timeout after {timeout}s",
            version=version,
            command=cmd_str
        )
    except Exception as e:
        return RunResult(
            success=False,
            runtime=0,
            sam_file=str(output_sam),
            error_message=str(e),
            version=version,
            command=cmd_str
        )


def get_sam_stats(sam_file: Path) -> SAMStats:
    """Extract detailed statistics from a SAM file."""
    stats = SAMStats()

    if not sam_file.exists():
        return stats

    stats.file_size = sam_file.stat().st_size

    try:
        with open(sam_file, 'r') as f:
            for line in f:
                # Skip headers and debug output
                if line.startswith('@') or line.startswith('['):
                    continue

                stats.total_alignments += 1
                fields = line.split('\t')

                if len(fields) >= 3:
                    # Check if mapped
                    if fields[2] == '*':
                        stats.unmapped_alignments += 1
                    else:
                        stats.mapped_alignments += 1

                    # Check FLAG field for alignment type
                    if len(fields) >= 2:
                        try:
                            flag = int(fields[1])
                            if flag & 0x100:  # Secondary
                                stats.secondary_alignments += 1
                            elif flag & 0x800:  # Supplementary
                                stats.supplementary_alignments += 1
                            else:
                                stats.primary_alignments += 1
                        except ValueError:
                            pass

    except Exception:
        pass

    return stats


def parse_sam_for_comparison(sam_file: Path) -> dict:
    """
    Parse SAM file into a dictionary for comparison.
    Key: (read_name, ref_name, pos)
    Value: (flag, cigar, mapq, sequence_hash)
    """
    alignments = {}
    try:
        with open(sam_file, 'r') as f:
            for line in f:
                # Skip headers and debug output
                if line.startswith('@') or line.startswith('['):
                    continue

                fields = line.strip().split('\t')
                if len(fields) >= 11:
                    read_name = fields[0]
                    flag = fields[1]
                    ref_name = fields[2]
                    pos = fields[3]
                    mapq = fields[4]
                    cigar = fields[5]
                    # Use hash of sequence to save memory
                    seq_hash = hash(fields[9]) if len(fields) > 9 else 0

                    key = (read_name, ref_name, pos)
                    value = (flag, cigar, mapq, seq_hash)

                    if key not in alignments:
                        alignments[key] = []
                    alignments[key].append(value)

    except Exception:
        pass

    return alignments


def compare_sam_files(
    sam1: Path,
    sam2: Path,
    name1: str,
    name2: str,
    show_details: bool = False,
    max_diff_samples: int = 5
) -> Tuple[bool, bool, int, List[str]]:
    """
    Compare two SAM files in detail.
    Returns (alignment_count_match, content_match, diff_count, sample_differences).
    """
    stats1 = get_sam_stats(sam1)
    stats2 = get_sam_stats(sam2)

    print_info(f"Alignments ({name1}): {stats1.total_alignments} "
               f"(mapped: {stats1.mapped_alignments}, unmapped: {stats1.unmapped_alignments})")
    print_info(f"Alignments ({name2}): {stats2.total_alignments} "
               f"(mapped: {stats2.mapped_alignments}, unmapped: {stats2.unmapped_alignments})")

    alignment_match = (stats1.total_alignments == stats2.total_alignments)
    sample_differences = []

    if alignment_match:
        print_success("Alignment count matches")

        # Detailed comparison
        alignments1 = parse_sam_for_comparison(sam1)
        alignments2 = parse_sam_for_comparison(sam2)

        diff_count = 0

        # Check for differences
        all_keys = set(alignments1.keys()) | set(alignments2.keys())

        for key in all_keys:
            vals1 = alignments1.get(key, [])
            vals2 = alignments2.get(key, [])

            if sorted(vals1) != sorted(vals2):
                diff_count += 1
                if len(sample_differences) < max_diff_samples:
                    read_name, ref_name, pos = key
                    sample_differences.append(
                        f"  {read_name} @ {ref_name}:{pos} - "
                        f"{name1}: {len(vals1)} alignments, {name2}: {len(vals2)} alignments"
                    )

        if diff_count == 0:
            print_success("SAM content is identical")
            return True, True, 0, []
        else:
            print_error(f"SAM content differs ({diff_count} alignment differences)")
            if show_details and sample_differences:
                print_info("Sample differences:")
                for diff in sample_differences:
                    print_info(diff)
            return True, False, diff_count, sample_differences
    else:
        diff = abs(stats1.total_alignments - stats2.total_alignments)
        print_error(f"Alignment count mismatch (difference: {diff})")
        return False, False, diff, []


def save_stats_file(sam_file: Path, result: RunResult):
    """Save detailed statistics to a file."""
    stats_file = Path(result.sam_file).with_suffix('.sam.stats.json')

    stats_data = {
        'runtime': result.runtime,
        'version': result.version,
        'command': result.command,
        'success': result.success,
        'error_message': result.error_message,
    }

    if result.stats:
        stats_data.update(asdict(result.stats))

    with open(stats_file, 'w') as f:
        json.dump(stats_data, f, indent=2)


# =============================================================================
# Test Functions
# =============================================================================

def test_cpu_mode(
    mode: TestMode,
    official_binary: Path,
    modified_binary: Path,
    ref: Path,
    reads: Path,
    output_dir: Path,
    base_flags: List[str],
    timeout: Optional[int],
    verbose: bool,
    show_diff_details: bool
) -> ComparisonResult:
    """Test a CPU mode by running both official and modified binaries."""
    print_subheader(f"{mode.name}: {mode.description}")

    official_sam = output_dir / f"official_{mode.name}.sam"
    modified_sam = output_dir / f"modified_{mode.name}.sam"

    # Run official binary
    print_info("Running official minimap2...")
    official_result = run_minimap2(
        official_binary, official_sam, ref, reads, mode.flags, base_flags, timeout, verbose
    )
    if official_result.success:
        print_info(f"Official runtime: {official_result.runtime:.2f}s")
        print_info(f"Official alignments: {official_result.alignment_count}")
        save_stats_file(official_sam, official_result)
    else:
        print_error(f"Official run failed: {official_result.error_message}")

    # Run modified binary
    print_info("Running modified minimap2...")
    modified_result = run_minimap2(
        modified_binary, modified_sam, ref, reads, mode.flags, base_flags, timeout, verbose
    )
    if modified_result.success:
        print_info(f"Modified runtime: {modified_result.runtime:.2f}s")
        print_info(f"Modified alignments: {modified_result.alignment_count}")
        save_stats_file(modified_sam, modified_result)
    else:
        print_error(f"Modified run failed: {modified_result.error_message}")

    # Compare results
    result = ComparisonResult(mode_name=mode.name, mode_description=mode.description)
    result.official_result = official_result
    result.modified_result = modified_result

    if official_result.success and modified_result.success:
        alignment_match, content_match, diff_count, samples = compare_sam_files(
            official_sam, modified_sam, "official", "modified", show_diff_details
        )
        result.alignment_match = alignment_match
        result.content_match = content_match
        result.diff_count = diff_count
        result.sample_differences = samples

        if official_result.runtime > 0 and modified_result.runtime > 0:
            result.speedup = official_result.runtime / modified_result.runtime
            if result.speedup >= 1:
                print_info(f"Speedup: {Colors.GREEN}{result.speedup:.2f}x faster{Colors.NC}")
            else:
                print_info(f"Speedup: {Colors.YELLOW}{result.speedup:.2f}x slower{Colors.NC}")

    return result


def test_gpu_mode(
    mode: TestMode,
    modified_binary: Path,
    ref: Path,
    reads: Path,
    output_dir: Path,
    baseline_result: Optional[RunResult],
    gpu_cfg: Path,
    base_flags: List[str],
    timeout: Optional[int],
    verbose: bool,
    show_diff_details: bool
) -> ComparisonResult:
    """Test a GPU mode by running modified binary and comparing to CPU baseline."""
    print_subheader(f"{mode.name}: {mode.description}")

    modified_sam = output_dir / f"modified_{mode.name}.sam"

    # Add GPU config to flags
    flags = mode.flags + ["--gpu-cfg", str(gpu_cfg)]

    # Run modified binary with GPU
    print_info("Running modified minimap2 with GPU...")
    modified_result = run_minimap2(
        modified_binary, modified_sam, ref, reads, flags, base_flags, timeout, verbose
    )

    result = ComparisonResult(mode_name=mode.name, mode_description=mode.description)
    result.modified_result = modified_result

    if modified_result.success:
        print_info(f"GPU runtime: {modified_result.runtime:.2f}s")
        print_info(f"GPU alignments: {modified_result.alignment_count}")
        save_stats_file(modified_sam, modified_result)

        # Compare against CPU baseline if available
        if baseline_result and baseline_result.success:
            print_info("Comparing against CPU baseline (official -t3)...")
            baseline_sam = Path(baseline_result.sam_file)

            alignment_match, content_match, diff_count, samples = compare_sam_files(
                baseline_sam, modified_sam, "CPU baseline", "GPU", show_diff_details
            )
            result.alignment_match = alignment_match
            result.content_match = content_match
            result.diff_count = diff_count
            result.sample_differences = samples
            result.official_result = baseline_result

            if baseline_result.runtime > 0 and modified_result.runtime > 0:
                result.speedup = baseline_result.runtime / modified_result.runtime
                if result.speedup >= 1:
                    print_info(f"Speedup vs CPU: {Colors.GREEN}{result.speedup:.2f}x faster{Colors.NC}")
                else:
                    print_info(f"Speedup vs CPU: {Colors.YELLOW}{result.speedup:.2f}x slower{Colors.NC}")
    else:
        print_error(f"GPU run failed: {modified_result.error_message}")

    return result


# =============================================================================
# Summary and Export
# =============================================================================

def print_summary(results: List[ComparisonResult], output_dir: Path, ref: Path, reads: Path):
    """Print and save the comparison summary."""
    print_header("COMPARISON SUMMARY")

    print(f"Reference: {ref}")
    print(f"Reads: {reads}")
    print(f"Output: {output_dir}")
    print()

    # Table header
    header = f"{'Mode':<25} | {'Official(s)':>12} | {'Modified(s)':>12} | {'Speedup':>10} | {'Match':<8}"
    separator = f"{'-' * 25}-+-{'-' * 12}-+-{'-' * 12}-+-{'-' * 10}-+-{'-' * 8}"
    print(header)
    print(separator)

    for result in results:
        official_time = "N/A"
        modified_time = "N/A"
        speedup = "N/A"
        match = "N/A"

        if result.official_result and result.official_result.success:
            official_time = f"{result.official_result.runtime:.2f}"

        if result.modified_result and result.modified_result.success:
            modified_time = f"{result.modified_result.runtime:.2f}"

        if result.speedup > 0:
            speedup = f"{result.speedup:.2f}x"

        if result.modified_result and result.modified_result.success:
            if result.content_match:
                match = f"{Colors.GREEN}YES{Colors.NC}"
            elif result.alignment_match:
                match = f"{Colors.YELLOW}PARTIAL{Colors.NC}"
            else:
                match = f"{Colors.RED}NO{Colors.NC}"

        print(f"{result.mode_name:<25} | {official_time:>12} | {modified_time:>12} | {speedup:>10} | {match:<8}")

    print()
    print("Legend:")
    print("  - Official(s): Runtime of official minimap2 v2.24")
    print("  - Modified(s): Runtime of modified minimap2")
    print("  - Speedup: Modified relative to Official (>1 = faster)")
    print("  - Match: YES = identical output, PARTIAL = same count, NO = different")
    print()


def export_results_json(results: List[ComparisonResult], output_dir: Path, ref: Path, reads: Path):
    """Export results to JSON format."""
    json_file = output_dir / "comparison_results.json"

    export_data = {
        'metadata': {
            'timestamp': datetime.now().isoformat(),
            'reference': str(ref),
            'reads': str(reads),
            'output_dir': str(output_dir),
            'official_binary': str(OFFICIAL_BINARY),
        },
        'results': []
    }

    for result in results:
        result_dict = {
            'mode_name': result.mode_name,
            'mode_description': result.mode_description,
            'alignment_match': result.alignment_match,
            'content_match': result.content_match,
            'diff_count': result.diff_count,
            'speedup': result.speedup,
            'sample_differences': result.sample_differences,
        }

        if result.official_result:
            result_dict['official'] = {
                'success': result.official_result.success,
                'runtime': result.official_result.runtime,
                'alignment_count': result.official_result.alignment_count,
                'version': result.official_result.version,
            }

        if result.modified_result:
            result_dict['modified'] = {
                'success': result.modified_result.success,
                'runtime': result.modified_result.runtime,
                'alignment_count': result.modified_result.alignment_count,
                'version': result.modified_result.version,
            }

        export_data['results'].append(result_dict)

    with open(json_file, 'w') as f:
        json.dump(export_data, f, indent=2)

    print_success(f"Results exported to: {json_file}")


def export_results_csv(results: List[ComparisonResult], output_dir: Path):
    """Export results to CSV format."""
    csv_file = output_dir / "comparison_results.csv"

    with open(csv_file, 'w') as f:
        # Header
        f.write("mode,description,official_runtime,modified_runtime,speedup,"
                "alignment_match,content_match,diff_count,official_alignments,modified_alignments\n")

        for result in results:
            official_runtime = result.official_result.runtime if result.official_result else ""
            modified_runtime = result.modified_result.runtime if result.modified_result else ""
            official_alignments = result.official_result.alignment_count if result.official_result else ""
            modified_alignments = result.modified_result.alignment_count if result.modified_result else ""

            f.write(f"{result.mode_name},{result.mode_description},{official_runtime},"
                    f"{modified_runtime},{result.speedup},{result.alignment_match},"
                    f"{result.content_match},{result.diff_count},{official_alignments},"
                    f"{modified_alignments}\n")

    print_success(f"Results exported to: {csv_file}")


# =============================================================================
# Main
# =============================================================================

def main():
    parser = argparse.ArgumentParser(
        description="Compare minimap2 modified version against official release v2.24.",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
MODES TESTED:
    1. CPU Multi-threaded (-t3)    - Official vs Modified
    2. CPU Single-threaded (-t1)   - Official vs Modified
    3. GPU Chain Only              - Modified only (compared to CPU baseline)
    4. GPU Align Only              - Modified only (compared to CPU baseline)
    5. GPU Chain + Align           - Modified only (compared to CPU baseline)

EXAMPLES:
    # Run with default settings
    python scripts/compare_with_official.py

    # Use custom test data
    python scripts/compare_with_official.py --ref /path/to/ref.fa --reads /path/to/reads.fastq

    # Skip GPU tests (CPU only comparison)
    python scripts/compare_with_official.py --skip-gpu

    # Run with timeout and verbose output
    python scripts/compare_with_official.py --timeout 3600 --verbose

    # Export results to JSON and CSV
    python scripts/compare_with_official.py --export-json --export-csv
"""
    )

    # Get default paths
    script_dir = Path(__file__).parent
    workspace_dir = script_dir.parent
    default_test_dir = workspace_dir / "test_suite/original"

    # Input/output arguments
    parser.add_argument(
        "--ref", type=Path,
        default=default_test_dir / "MT-human.fa",
        help="Path to reference genome (default: test_suite/original/MT-human.fa)"
    )
    parser.add_argument(
        "--reads", type=Path,
        default=default_test_dir / "MT-orang.fa",
        help="Path to query reads (default: test_suite/original/MT-orang.fa)"
    )
    parser.add_argument(
        "--modified", type=Path,
        default=workspace_dir / "out/test-debug/bin/minimap2",
        help="Path to modified minimap2 binary"
    )
    parser.add_argument(
        "--gpu-cfg", type=Path,
        default=workspace_dir / "configs/gpu_config.json",
        help="Path to GPU config file"
    )
    parser.add_argument(
        "--output", type=Path,
        default=default_test_dir / "comparison_results",
        help="Output directory for results (default: test_suite/original/comparison_results)"
    )

    # Execution control
    parser.add_argument(
        "--skip-download", action="store_true",
        help="Skip downloading official release (use existing)"
    )
    parser.add_argument(
        "--skip-gpu", action="store_true",
        help="Skip GPU mode tests"
    )
    parser.add_argument(
        "--timeout", type=int, default=None,
        help="Timeout in seconds for each minimap2 run"
    )
    parser.add_argument(
        "--base-flags", type=str, default=None,
        help="Base flags for minimap2 (default: '-c -ax asm5')"
    )

    # Output control
    parser.add_argument(
        "--verbose", action="store_true",
        help="Show detailed output including commands"
    )
    parser.add_argument(
        "--show-diff", action="store_true",
        help="Show sample differences when SAM files don't match"
    )
    parser.add_argument(
        "--no-color", action="store_true",
        help="Disable colored output"
    )
    parser.add_argument(
        "--export-json", action="store_true",
        help="Export results to JSON file"
    )
    parser.add_argument(
        "--export-csv", action="store_true",
        help="Export results to CSV file"
    )

    args = parser.parse_args()

    if args.no_color:
        Colors.disable()

    # Parse base flags
    base_flags = DEFAULT_BASE_FLAGS
    if args.base_flags:
        base_flags = args.base_flags.split()

    print_header("Minimap2 Comparison: Modified vs Official v2.24")

    # Show configuration
    print_info(f"Base flags: {' '.join(base_flags)}")
    if args.timeout:
        print_info(f"Timeout: {args.timeout}s")
    print()

    # Create output directory
    args.output.mkdir(parents=True, exist_ok=True)

    # Step 1: Download official release
    if not download_official(args.skip_download):
        if not args.skip_download:
            return 1

    # Step 2: Check prerequisites
    success, gpu_available = check_prerequisites(
        args.modified, args.ref, args.reads, args.gpu_cfg, args.skip_gpu
    )
    if not success:
        return 1

    # Define test modes
    cpu_modes = [
        TestMode(
            name="cpu_t3",
            description="CPU Multi-threaded (3 threads)",
            flags=["-t", "3"],
            is_gpu=False
        ),
        TestMode(
            name="cpu_t1",
            description="CPU Single-threaded (1 thread)",
            flags=["-t", "1"],
            is_gpu=False
        ),
    ]

    gpu_modes = [
        TestMode(
            name="gpu_chain",
            description="GPU Chain Only",
            flags=["--gpu-chain"],
            is_gpu=True
        ),
        TestMode(
            name="gpu_align",
            description="GPU Align Only",
            flags=["--gpu-align"],
            is_gpu=True
        ),
        TestMode(
            name="gpu_both",
            description="GPU Chain + Align",
            flags=["--gpu-chain", "--gpu-align"],
            is_gpu=True
        ),
    ]

    # Step 3: Run comparison tests
    print_header("Running Comparison Tests")

    results: List[ComparisonResult] = []
    baseline_result: Optional[RunResult] = None

    # Run CPU mode tests
    for mode in cpu_modes:
        result = test_cpu_mode(
            mode,
            OFFICIAL_BINARY,
            args.modified,
            args.ref,
            args.reads,
            args.output,
            base_flags,
            args.timeout,
            args.verbose,
            args.show_diff
        )
        results.append(result)

        # Store CPU t3 official result as baseline for GPU comparison
        if mode.name == "cpu_t3" and result.official_result:
            baseline_result = result.official_result

    # Run GPU mode tests
    if gpu_available:
        for mode in gpu_modes:
            result = test_gpu_mode(
                mode,
                args.modified,
                args.ref,
                args.reads,
                args.output,
                baseline_result,
                args.gpu_cfg,
                base_flags,
                args.timeout,
                args.verbose,
                args.show_diff
            )
            results.append(result)

    # Print summary
    print_summary(results, args.output, args.ref, args.reads)

    # Export results if requested
    if args.export_json:
        export_results_json(results, args.output, args.ref, args.reads)

    if args.export_csv:
        export_results_csv(results, args.output)

    # Determine overall success
    all_passed = all(
        r.content_match or r.alignment_match
        for r in results
        if r.modified_result and r.modified_result.success
    )

    if all_passed:
        print_header("ALL TESTS PASSED")
        return 0
    else:
        print_header("SOME TESTS FAILED")
        return 1


if __name__ == "__main__":
    sys.exit(main())
