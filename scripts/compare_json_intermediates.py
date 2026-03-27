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
Compare JSON intermediate files between two minimap2 runs.

Compares per-query JSON files for seeds, chains, and alignments to
identify mismatches between CPU and GPU runs, or between different
configurations. Each stage directory is expected to contain one JSON
file per query sequence (produced by minimap2 --json-dump-dir).

Arguments:
  dir1                  First directory with JSON intermediates
  dir2                  Second directory with JSON intermediates
  -s, --stage STAGE     Stage(s) to compare: seeds, chains, alignments (default: all)
  -r, --read SUBSTR     Filter to reads whose filename contains SUBSTR
  -v, --verbose         Show all comparisons including matches
  -o, --output FILE     Export mismatches to JSON file
  --summary-only        Only show summary, skip per-file output

Expected directory layout:
  dir1/
    seeds/       query1.json, query2.json, ...
    chains/      query1.json, query2.json, ...
    alignments/  query1.json, query2.json, ...

Output:
  stdout                Per-file MATCH / mismatch report + summary table
  -o mismatches.json    Structured export of all mismatched fields

Key behaviors:
  - Compares files by name across dir1/dir2, reports missing files
  - Shows first 5 mismatches per file, then a count of remaining
  - Seed comparison: (x, y) coordinate pairs
  - Chain comparison: score, length, first/last positions, strand, rid
  - Alignment comparison: score, dp_score, coordinates, mapq, cigar
  - CIGAR strings compared by content; length-only diff if > 10 chars apart
  - Exit code 0 always (mismatches reported, not treated as errors)

Usage:
    python compare_json_intermediates.py <dir1> <dir2> [options]

Examples:
    # Compare two full intermediate directories
    python compare_json_intermediates.py /path/to/cpu_run /path/to/gpu_run

    # Compare only chains with verbose output
    python compare_json_intermediates.py dir1 dir2 --stage chains -v

    # Compare specific read
    python compare_json_intermediates.py dir1 dir2 --read "m64136_200706_123635/1008/ccs"

    # Export mismatches for further analysis
    python compare_json_intermediates.py dir1 dir2 -o mismatches.json
"""

import argparse
import json
import os
import sys
from pathlib import Path
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Tuple, Any
from collections import defaultdict

from json_dump_utils import (
    load_json, CHAIN_FIELDS, SEED_FIELDS, STAGE_DIRS,
)


@dataclass
class ComparisonResult:
    """Result of comparing a single JSON file."""
    name: str
    stage: str
    match: bool = True
    missing_in_dir1: bool = False
    missing_in_dir2: bool = False
    differences: List[str] = field(default_factory=list)
    
    def __str__(self):
        if self.match:
            return f"✓ {self.stage}/{self.name}: MATCH"
        status = []
        if self.missing_in_dir1:
            status.append("missing in dir1")
        elif self.missing_in_dir2:
            status.append("missing in dir2")
        else:
            status.append(f"{len(self.differences)} differences")
        return f"✗ {self.stage}/{self.name}: {', '.join(status)}"


@dataclass 
class SummaryStats:
    """Summary statistics for comparison."""
    total: int = 0
    matches: int = 0
    mismatches: int = 0
    missing_dir1: int = 0
    missing_dir2: int = 0
    
    def add(self, result: ComparisonResult):
        self.total += 1
        if result.match:
            self.matches += 1
        else:
            self.mismatches += 1
            if result.missing_in_dir1:
                self.missing_dir1 += 1
            elif result.missing_in_dir2:
                self.missing_dir2 += 1


def compare_seeds(data1: Dict, data2: Dict, tolerance: float = 0.0) -> List[str]:
    """Compare seed data between two JSON objects."""
    differences = []
    
    # Compare basic fields
    if data1.get('name') != data2.get('name'):
        differences.append(f"name: '{data1.get('name')}' vs '{data2.get('name')}'")
    
    if data1.get('length') != data2.get('length'):
        differences.append(f"length: {data1.get('length')} vs {data2.get('length')}")
    
    n_seeds1 = data1.get('n_seeds', 0)
    n_seeds2 = data2.get('n_seeds', 0)
    if n_seeds1 != n_seeds2:
        differences.append(f"n_seeds: {n_seeds1} vs {n_seeds2}")
    
    # Compare seeds array
    seeds1 = data1.get('seeds', [])
    seeds2 = data2.get('seeds', [])
    
    if len(seeds1) != len(seeds2):
        differences.append(f"seeds array length: {len(seeds1)} vs {len(seeds2)}")
    else:
        mismatched_seeds = 0
        for i, (s1, s2) in enumerate(zip(seeds1, seeds2)):
            x1, y1 = s1.get('x'), s1.get('y')
            x2, y2 = s2.get('x'), s2.get('y')
            if x1 != x2 or y1 != y2:
                mismatched_seeds += 1
                if mismatched_seeds <= 5:  # Show first 5 mismatches
                    differences.append(f"seed[{i}]: ({x1}, {y1}) vs ({x2}, {y2})")
        if mismatched_seeds > 5:
            differences.append(f"... and {mismatched_seeds - 5} more seed mismatches")
    
    return differences


def compare_chains(data1: Dict, data2: Dict, tolerance: float = 0.0) -> List[str]:
    """Compare chain data between two JSON objects."""
    differences = []
    
    # Compare basic fields
    if data1.get('name') != data2.get('name'):
        differences.append(f"name: '{data1.get('name')}' vs '{data2.get('name')}'")
    
    n_chains1 = data1.get('n_chains', 0)
    n_chains2 = data2.get('n_chains', 0)
    if n_chains1 != n_chains2:
        differences.append(f"n_chains: {n_chains1} vs {n_chains2}")
    
    n_seeds1 = data1.get('n_seeds', 0)
    n_seeds2 = data2.get('n_seeds', 0)
    if n_seeds1 != n_seeds2:
        differences.append(f"n_seeds: {n_seeds1} vs {n_seeds2}")
    
    # Compare chains array
    chains1 = data1.get('chains', [])
    chains2 = data2.get('chains', [])
    
    if len(chains1) != len(chains2):
        differences.append(f"chains array length: {len(chains1)} vs {len(chains2)}")
    
    # Compare chain by chain
    min_len = min(len(chains1), len(chains2))
    mismatched_chains = 0
    
    for i in range(min_len):
        c1, c2 = chains1[i], chains2[i]
        chain_diffs = []
        
        # Compare chain fields
        for fld in CHAIN_FIELDS:
            v1 = c1.get(fld)
            v2 = c2.get(fld)
            if v1 != v2:
                chain_diffs.append(f"{fld}: {v1} vs {v2}")
        
        if chain_diffs:
            mismatched_chains += 1
            if mismatched_chains <= 5:
                differences.append(f"chain[{i}]: {'; '.join(chain_diffs)}")
    
    if mismatched_chains > 5:
        differences.append(f"... and {mismatched_chains - 5} more chain mismatches")
    
    return differences


def compare_alignments(data1: Dict, data2: Dict, tolerance: float = 0.0) -> List[str]:
    """Compare alignment data between two JSON objects."""
    differences = []
    
    # Compare basic fields
    if data1.get('name') != data2.get('name'):
        differences.append(f"name: '{data1.get('name')}' vs '{data2.get('name')}'")
    
    n_alns1 = data1.get('n_alignments', 0)
    n_alns2 = data2.get('n_alignments', 0)
    if n_alns1 != n_alns2:
        differences.append(f"n_alignments: {n_alns1} vs {n_alns2}")
    
    # Compare alignments array
    alns1 = data1.get('alignments', [])
    alns2 = data2.get('alignments', [])
    
    if len(alns1) != len(alns2):
        differences.append(f"alignments array length: {len(alns1)} vs {len(alns2)}")
    
    # Compare alignment by alignment
    min_len = min(len(alns1), len(alns2))
    mismatched_alns = 0
    
    for i in range(min_len):
        a1, a2 = alns1[i], alns2[i]
        aln_diffs = []
        
        # Core alignment fields
        for fld in ['rid', 'score', 'dp_score', 'qs', 'qe', 'rs', 're', 
                      'mapq', 'rev', 'rname']:
            v1 = a1.get(fld)
            v2 = a2.get(fld)
            if v1 != v2:
                aln_diffs.append(f"{fld}: {v1} vs {v2}")
        
        # CIGAR comparison (may differ slightly)
        cigar1 = a1.get('cigar', '')
        cigar2 = a2.get('cigar', '')
        if cigar1 != cigar2:
            # Check if lengths are very different
            len_diff = abs(len(cigar1) - len(cigar2))
            if len_diff > 10:
                aln_diffs.append(f"cigar length: {len(cigar1)} vs {len(cigar2)}")
            else:
                aln_diffs.append("cigar differs")
        
        if aln_diffs:
            mismatched_alns += 1
            if mismatched_alns <= 5:
                differences.append(f"alignment[{i}]: {'; '.join(aln_diffs)}")
    
    if mismatched_alns > 5:
        differences.append(f"... and {mismatched_alns - 5} more alignment mismatches")
    
    return differences


def compare_file(file1: Path, file2: Path, stage: str) -> ComparisonResult:
    """Compare two JSON files for a given stage."""
    name = file1.name
    result = ComparisonResult(name=name, stage=stage)
    
    data1 = load_json(file1)
    data2 = load_json(file2)
    
    if data1 is None and data2 is None:
        result.match = False
        result.missing_in_dir1 = True
        result.missing_in_dir2 = True
        return result
    
    if data1 is None:
        result.match = False
        result.missing_in_dir1 = True
        return result
    
    if data2 is None:
        result.match = False
        result.missing_in_dir2 = True
        return result
    
    # Compare based on stage
    if stage == 'seeds':
        result.differences = compare_seeds(data1, data2)
    elif stage == 'chains':
        result.differences = compare_chains(data1, data2)
    elif stage == 'alignments':
        result.differences = compare_alignments(data1, data2)
    else:
        # Generic JSON comparison
        if data1 != data2:
            result.differences = ["JSON content differs"]
    
    result.match = len(result.differences) == 0
    return result


def compare_directories(dir1: Path, dir2: Path, stages: List[str], 
                       read_filter: Optional[str] = None,
                       verbose: bool = False) -> Dict[str, SummaryStats]:
    """Compare all JSON files between two directories."""
    stats = {stage: SummaryStats() for stage in stages}
    results = {stage: [] for stage in stages}
    
    for stage in stages:
        stage_dir1 = dir1 / stage
        stage_dir2 = dir2 / stage
        
        if not stage_dir1.exists():
            print(f"Warning: {stage_dir1} does not exist")
            continue
        if not stage_dir2.exists():
            print(f"Warning: {stage_dir2} does not exist")
            continue
        
        # Get all JSON files from both directories
        files1 = set(f.name for f in stage_dir1.glob("*.json"))
        files2 = set(f.name for f in stage_dir2.glob("*.json"))
        all_files = files1 | files2
        
        for filename in sorted(all_files):
            # Apply read filter if specified
            if read_filter and read_filter not in filename:
                continue
            
            file1 = stage_dir1 / filename
            file2 = stage_dir2 / filename
            
            result = compare_file(file1, file2, stage)
            stats[stage].add(result)
            results[stage].append(result)
            
            # Print verbose output
            if verbose or not result.match:
                print(str(result))
                if verbose and result.differences:
                    for diff in result.differences:
                        print(f"    {diff}")
    
    return stats, results


def print_summary(stats: Dict[str, SummaryStats]):
    """Print summary statistics."""
    print("\n" + "=" * 60)
    print("COMPARISON SUMMARY")
    print("=" * 60)
    
    total_matches = 0
    total_mismatches = 0
    
    for stage, s in stats.items():
        if s.total == 0:
            continue
        match_pct = (s.matches / s.total * 100) if s.total > 0 else 0
        print(f"\n{stage.upper()}:")
        print(f"  Total files:    {s.total}")
        print(f"  Matches:        {s.matches} ({match_pct:.1f}%)")
        print(f"  Mismatches:     {s.mismatches}")
        if s.missing_dir1 > 0:
            print(f"  Missing dir1:   {s.missing_dir1}")
        if s.missing_dir2 > 0:
            print(f"  Missing dir2:   {s.missing_dir2}")
        
        total_matches += s.matches
        total_mismatches += s.mismatches
    
    print("\n" + "-" * 60)
    total = total_matches + total_mismatches
    if total > 0:
        overall_pct = total_matches / total * 100
        print(f"OVERALL: {total_matches}/{total} files match ({overall_pct:.1f}%)")
        if total_mismatches == 0:
            print("✓ All files match!")
        else:
            print(f"✗ {total_mismatches} files have differences")


def export_mismatches(results: Dict[str, List[ComparisonResult]], 
                      output_file: Path):
    """Export mismatches to a JSON file for further analysis."""
    mismatches = {}
    for stage, stage_results in results.items():
        stage_mismatches = []
        for r in stage_results:
            if not r.match:
                stage_mismatches.append({
                    'name': r.name,
                    'missing_in_dir1': r.missing_in_dir1,
                    'missing_in_dir2': r.missing_in_dir2,
                    'differences': r.differences
                })
        if stage_mismatches:
            mismatches[stage] = stage_mismatches
    
    with open(output_file, 'w') as f:
        json.dump(mismatches, f, indent=2)
    print(f"\nMismatches exported to: {output_file}")


def main():
    parser = argparse.ArgumentParser(
        description='Compare JSON intermediate files between two minimap2 runs',
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__
    )
    parser.add_argument('dir1', type=Path, 
                        help='First directory with JSON intermediates')
    parser.add_argument('dir2', type=Path,
                        help='Second directory with JSON intermediates')
    parser.add_argument('-s', '--stage', choices=['seeds', 'chains', 'alignments'],
                        action='append', dest='stages',
                        help='Stage(s) to compare (default: all)')
    parser.add_argument('-r', '--read', dest='read_filter',
                        help='Filter to specific read name (substring match)')
    parser.add_argument('-v', '--verbose', action='store_true',
                        help='Show all comparisons including matches')
    parser.add_argument('-o', '--output', type=Path,
                        help='Export mismatches to JSON file')
    parser.add_argument('--summary-only', action='store_true',
                        help='Only show summary, no per-file output')
    
    args = parser.parse_args()
    
    # Validate directories
    if not args.dir1.exists():
        print(f"Error: {args.dir1} does not exist")
        sys.exit(1)
    if not args.dir2.exists():
        print(f"Error: {args.dir2} does not exist")
        sys.exit(1)
    
    # Default to all stages
    stages = args.stages if args.stages else list(STAGE_DIRS)
    
    print(f"Comparing JSON intermediates:")
    print(f"  Dir 1: {args.dir1}")
    print(f"  Dir 2: {args.dir2}")
    print(f"  Stages: {', '.join(stages)}")
    if args.read_filter:
        print(f"  Filter: {args.read_filter}")
    print()
    
    # Run comparison
    verbose = args.verbose and not args.summary_only
    stats, results = compare_directories(
        args.dir1, args.dir2, stages,
        read_filter=args.read_filter,
        verbose=verbose
    )
    
    # Print summary
    print_summary(stats)
    
    # Export mismatches if requested
    if args.output:
        export_mismatches(results, args.output)


if __name__ == '__main__':
    main()
