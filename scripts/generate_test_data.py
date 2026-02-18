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
Generate JSON test data files from minimap2 debug output.

This script runs minimap2 with debug flags enabled and parses the output
to extract expected values (anchors, chains, alignments) for unit tests.

Prerequisites:
    minimap2 must be compiled with debug verbose flags enabled:
    
    cmake -B build -S . -DMM_DEBUG_SEED_VERBOSE=ON \\
                        -DMM_DEBUG_CHAIN_VERBOSE=ON \\
                        -DMM_DEBUG_ALIGN_VERBOSE=ON
    
    The debug output uses spdlog format:
    [YYYY-MM-DD HH:MM:SS.mmm] [level] [file:line] message

Usage:
    ./generate_test_data.py --ref reference.fa --query query.fa --output test_data.json
    
    # Or with explicit minimap2 binary:
    ./generate_test_data.py --ref reference.fa --query query.fa --output test_data.json \\
        --minimap2 /path/to/minimap2
"""

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple


class DebugOutputParser:
    """Parse minimap2 debug output to extract test data per query sequence.
    
    The debug output format includes spdlog timestamp and level prefix:
    [YYYY-MM-DD HH:MM:SS.mmm] [level] [file:line] message
    
    Example:
    [2026-01-29 19:16:19.824] [debug] [seed_map.c:126] === mm_map_seed OUTPUT ===
    """
    
    def __init__(self):
        self.queries = []  # List of per-query data
        self.current_query = None
        self.ref_name = None
    
    def _start_new_query(self, query_name):
        """Start tracking data for a new query sequence."""
        self.current_query = {
            "name": query_name,
            "expected_anchors": [],
            "expected_chains": [],
            "expected_alignments": []
        }
        self.queries.append(self.current_query)
    
    def parse_seed_output(self, lines: List[str]) -> None:
        """Parse mm_map_seed debug output to extract anchors per query.
        
        Expected format (with spdlog prefix):
        [timestamp] [debug] [seed_map.c:XX] qname: query_name
        [timestamp] [debug] [seed_map.c:XX] === mm_map_seed OUTPUT ===
        [timestamp] [debug] [seed_map.c:XX]   a[0]: x=12345678901234, y=16065
        """
        # Pattern: "  a[0]: x=12345678901234, y=16065" (x can be very large uint64)
        anchor_pattern = re.compile(r'\s*a\[\d+\]:\s+x=(\d+),\s+y=(\d+)')
        seed_output_pattern = re.compile(r'=== mm_map_seed OUTPUT ===')
        qname_pattern = re.compile(r'qname:\s+(\S+)')
        
        current_query_name = None
        in_seed_output = False
        
        for line in lines:
            # Check for query name in INPUT section
            qname_match = qname_pattern.search(line)
            if qname_match:
                current_query_name = qname_match.group(1)
                in_seed_output = False
            
            # Mark when we enter OUTPUT section
            if seed_output_pattern.search(line) and current_query_name:
                in_seed_output = True
                # Start new query if we haven't seen this one yet
                if not self.current_query or self.current_query["name"] != current_query_name:
                    self._start_new_query(current_query_name)
            
            # Parse anchors in OUTPUT section
            if in_seed_output and self.current_query:
                match = anchor_pattern.search(line)
                if match:
                    self.current_query["expected_anchors"].append({
                        "x": str(match.group(1)),  # Keep as string for large uint64 values
                        "y": str(match.group(2))   # Keep as string for consistency
                    })
    
    def parse_chain_output(self, lines: List[str]) -> None:
        """Parse mm_map_chain debug output to extract chains per query.
        
        Expected format (with spdlog prefix):
        [timestamp] [debug] [chain_map.c:XX] === mm_map_chain Results ===
        [timestamp] [debug] [chain_map.c:XX] Query: query_name (length: 1234)
        [timestamp] [debug] [chain_map.c:XX] Chain 0: score=100, anchors=10
        [timestamp] [debug] [chain_map.c:XX]   First anchor: qpos=100, tpos=200
        [timestamp] [debug] [chain_map.c:XX]   Last anchor:  qpos=500, tpos=600
        """
        chain_header_pattern = re.compile(r'Chain\s+\d+:\s+score=(\d+),\s+anchors=(\d+)')
        first_anchor_pattern = re.compile(r'First anchor:\s+qpos=(\d+),\s+tpos=(\d+)')
        last_anchor_pattern = re.compile(r'Last anchor:\s+qpos=(\d+),\s+tpos=(\d+)')
        chain_results_pattern = re.compile(r'=== mm_map_chain Results ===')
        # Query name with length: "Query: query_name (length: 1234)"
        qname_pattern = re.compile(r'Query:\s+(\S+)\s+\(length:')
        
        current_chain = None
        current_query_name = None
        
        for i, line in enumerate(lines):
            # Check for chain results section with query name
            if chain_results_pattern.search(line):
                # Query name is typically on the next line
                if i + 1 < len(lines):
                    qname_match = qname_pattern.search(lines[i + 1])
                    if qname_match:
                        current_query_name = qname_match.group(1)
                        # Find or create query entry
                        query_entry = next((q for q in self.queries if q["name"] == current_query_name), None)
                        if not query_entry:
                            self._start_new_query(current_query_name)
            
            if not current_query_name:
                continue
            
            # Find the query entry for current query
            query_entry = next((q for q in self.queries if q["name"] == current_query_name), None)
            if not query_entry:
                continue
            
            # Check for chain header
            match = chain_header_pattern.search(line)
            if match:
                current_chain = {
                    "score": int(match.group(1)),
                    "length": int(match.group(2)),
                    "first_qpos": 0,
                    "first_tpos": 0,
                    "last_qpos": 0,
                    "last_tpos": 0
                }
                continue
            
            # Check for first anchor
            if current_chain:
                match = first_anchor_pattern.search(line)
                if match:
                    current_chain["first_qpos"] = int(match.group(1))
                    current_chain["first_tpos"] = int(match.group(2))
                    continue
                
                # Check for last anchor
                match = last_anchor_pattern.search(line)
                if match:
                    current_chain["last_qpos"] = int(match.group(1))
                    current_chain["last_tpos"] = int(match.group(2))
                    query_entry["expected_chains"].append(current_chain)
                    current_chain = None
                    continue
    
    def parse_align_output(self, lines: List[str]) -> None:
        """Parse mm_map_align debug output to extract alignments per query.
        
        Expected format (with spdlog prefix):
        [timestamp] [debug] [align.c:XX] === mm_map_align Results ===
        [timestamp] [debug] [align.c:XX] Query: query_name (length: 1234, n_segs: 1)
        [timestamp] [debug] [align.c:XX] Segment 0: n_regs=2
        [timestamp] [debug] [align.c:XX]   Reg 0: rid=0, score=100, qs=0, qe=1000, rs=5000, re=6000, mapq=60, rev=0
        [timestamp] [debug] [align.c:XX]     CIGAR: dp_score=95, n_cigar=5
        """
        align_pattern = re.compile(
            r'Reg\s+\d+:\s+rid=(\d+),\s+score=(\d+),\s+qs=(\d+),\s+qe=(\d+),\s+'
            r'rs=(\d+),\s+re=(\d+),\s+mapq=(\d+),\s+rev=(\d+)'
        )
        cigar_pattern = re.compile(r'CIGAR:\s+dp_score=(\d+),\s+n_cigar=(\d+)')
        align_results_pattern = re.compile(r'=== mm_map_align Results ===')
        # Query name with length and n_segs: "Query: query_name (length: 1234, n_segs: 1)"
        qname_pattern = re.compile(r'Query:\s+(\S+)\s+\(length:')
        
        current_align = None
        current_query_name = None
        
        for i, line in enumerate(lines):
            # Check for align results section with query name
            if align_results_pattern.search(line):
                # Query name is typically on the next line
                if i + 1 < len(lines):
                    qname_match = qname_pattern.search(lines[i + 1])
                    if qname_match:
                        current_query_name = qname_match.group(1)
                        # Find or create query entry
                        query_entry = next((q for q in self.queries if q["name"] == current_query_name), None)
                        if not query_entry:
                            self._start_new_query(current_query_name)
            
            if not current_query_name:
                continue
            
            # Find the query entry for current query
            query_entry = next((q for q in self.queries if q["name"] == current_query_name), None)
            if not query_entry:
                continue
            
            # Check for alignment record
            match = align_pattern.search(line)
            if match:
                current_align = {
                    "score": int(match.group(2)),
                    "dp_score": 0,
                    "qs": int(match.group(3)),
                    "qe": int(match.group(4)),
                    "rs": int(match.group(5)),
                    "re": int(match.group(6)),
                    "mapq": int(match.group(7)),
                    "rev": int(match.group(8)),
                    "min_cigar_ops": 0
                }
                query_entry["expected_alignments"].append(current_align)
                continue
            
            # Check for CIGAR line (optional)
            if current_align:
                match = cigar_pattern.search(line)
                if match:
                    current_align["dp_score"] = int(match.group(1))
                    current_align["min_cigar_ops"] = int(match.group(2))
                    current_align = None
                    continue


def run_minimap2_debug(minimap2_bin: str, ref_path: str, query_path: str) -> str:
    """Run minimap2 with debug flags and capture output.
    
    The minimap2 binary must be compiled with verbose debug flags:
      -DMM_DEBUG_SEED_VERBOSE
      -DMM_DEBUG_CHAIN_VERBOSE  
      -DMM_DEBUG_ALIGN_VERBOSE
    
    Debug output is sent to stderr via spdlog in format:
    [timestamp] [level] [file:line] message
    
    Uses NO preset (default parameters) to match unit test behavior.
    Unit tests use mm_idxopt_init() and mm_mapopt_init() which set defaults.
    """
    # Use -t 1 to ensure single-threaded execution for consistent debug output
    cmd = [minimap2_bin, "-t", "1", ref_path, query_path]
    
    try:
        result = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            check=True
        )
        # Debug output goes to stderr (via spdlog)
        # Check if we got any debug output
        if "mm_map_seed" not in result.stderr and "mm_map_chain" not in result.stderr:
            print("Warning: No debug output detected. Make sure minimap2 was compiled with:", file=sys.stderr)
            print("  -DMM_DEBUG_SEED_VERBOSE", file=sys.stderr)
            print("  -DMM_DEBUG_CHAIN_VERBOSE", file=sys.stderr)
            print("  -DMM_DEBUG_ALIGN_VERBOSE", file=sys.stderr)
        return result.stderr
    except subprocess.CalledProcessError as e:
        print(f"Error running minimap2: {e}", file=sys.stderr)
        print(f"stdout: {e.stdout}", file=sys.stderr)
        print(f"stderr: {e.stderr}", file=sys.stderr)
        sys.exit(1)


def parse_debug_output(output: str) -> DebugOutputParser:
    """Parse complete debug output."""
    parser = DebugOutputParser()
    lines = output.split('\n')
    
    parser.parse_seed_output(lines)
    parser.parse_chain_output(lines)
    parser.parse_align_output(lines)
    
    return parser


def read_fasta_name(fasta_path: str) -> Optional[str]:
    """Read the sequence name from a FASTA file (first sequence only)."""
    try:
        with open(fasta_path, 'r') as f:
            for line in f:
                line = line.strip()
                if line.startswith('>'):
                    # Remove '>' and take first word
                    return line[1:].split()[0]
        return None
    except IOError as e:
        print(f"Error reading FASTA file {fasta_path}: {e}", file=sys.stderr)
        return None


def generate_test_name(ref_path: str, query_path: str) -> str:
    """Generate a test name from file paths."""
    ref_name = Path(ref_path).stem
    query_name = Path(query_path).stem
    return f"{ref_name}_vs_{query_name}"


def get_relative_path(file_path: str, json_dir: str) -> str:
    """Get relative path from JSON file location to FASTA file."""
    try:
        json_path = Path(json_dir).resolve()
        fasta_path = Path(file_path).resolve()
        return os.path.relpath(fasta_path, json_path)
    except ValueError:
        # If on different drives (Windows), use absolute path
        return str(Path(file_path).resolve())


def generate_json(
    parser: DebugOutputParser,
    ref_path: str,
    query_path: str,
    output_path: str,
    test_name: Optional[str] = None,
    description: Optional[str] = None
) -> Dict:
    """Generate JSON test data structure with per-query expectations."""
    if not test_name:
        test_name = generate_test_name(ref_path, query_path)
    
    if not description:
        description = f"Test data for {test_name}"
    
    # Get relative paths from JSON output directory
    json_dir = os.path.dirname(output_path)
    rel_ref_path = get_relative_path(ref_path, json_dir)
    rel_query_path = get_relative_path(query_path, json_dir)
    
    # Sort queries by name using natural sorting to match FASTA file order
    # e.g., q1, q2, q3, ... q10, q11, q12 (not q1, q10, q11, q12, q2, ...)
    import re
    def natural_sort_key(query):
        """Natural sort key for query names like q1, q2, ..., q10, q11."""
        parts = re.split(r'(\d+)', query["name"])
        return [int(part) if part.isdigit() else part for part in parts]
    
    sorted_queries = sorted(parser.queries, key=natural_sort_key)
    
    data = {
        "name": test_name,
        "description": description,
        "reference": {
            "file": rel_ref_path
        },
        "query": {
            "file": rel_query_path
        },
        "index_params": {
            "k": 15,
            "w": 10
        },
        "queries": sorted_queries  # Per-query expectations sorted by name
    }
    
    return data


def find_minimap2_binary() -> Optional[str]:
    """Try to find minimap2 binary.
    
    Searches common build output locations. The binary must be compiled
    with MM_DEBUG_*_VERBOSE flags to generate the debug output needed
    for test data generation.
    """
    # Try common locations in order of preference
    candidates = [
        # CMake preset builds (new structure)
        "./out/amd-default/build/bin/minimap2",
        "./out/coverage/build/bin/minimap2",
        "./out/test-cpu/build/bin/minimap2",
        # Legacy locations
        "./out/coverage/build/minimap2",
        "./out/test-cpu/build/minimap2",
        "./build/minimap2",
        "./minimap2",
        "minimap2"  # In PATH
    ]
    
    for candidate in candidates:
        try:
            result = subprocess.run(
                [candidate, "--version"],
                capture_output=True,
                text=True,
                check=False
            )
            if result.returncode == 0:
                return candidate
        except FileNotFoundError:
            continue
    
    return None


def main():
    parser = argparse.ArgumentParser(
        description="Generate JSON test data from minimap2 debug output",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="""
Examples:
  # Generate test data for medium dataset
  ./generate_test_data.py \\
      --ref test_suite/medium/t0.fa \\
      --query test_suite/medium/q0.fa \\
      --output test_suite/medium/expected/medium_t0_q0.json

  # With custom test name and description
  ./generate_test_data.py \\
      --ref test_suite/medium/t0.fa \\
      --query test_suite/medium/q0.fa \\
      --output test_suite/medium/expected/medium_t0_q0.json \\
      --name "medium-test-case" \\
      --description "Medium-sized test case for performance testing"
        """
    )
    
    parser.add_argument("--ref", required=True, help="Reference FASTA file")
    parser.add_argument("--query", required=True, help="Query FASTA file")
    parser.add_argument("--output", required=True, help="Output JSON file")
    parser.add_argument("--minimap2", help="Path to minimap2 binary (auto-detect if not provided)")
    parser.add_argument("--name", help="Test name (auto-generate if not provided)")
    parser.add_argument("--description", help="Test description")
    parser.add_argument("--dry-run", action="store_true", help="Print JSON without writing file")
    
    args = parser.parse_args()
    
    # Validate input files
    if not os.path.exists(args.ref):
        print(f"Error: Reference file not found: {args.ref}", file=sys.stderr)
        sys.exit(1)
    
    if not os.path.exists(args.query):
        print(f"Error: Query file not found: {args.query}", file=sys.stderr)
        sys.exit(1)
    
    # Find minimap2 binary
    minimap2_bin = args.minimap2
    if not minimap2_bin:
        minimap2_bin = find_minimap2_binary()
        if not minimap2_bin:
            print("Error: Could not find minimap2 binary. Please specify with --minimap2", file=sys.stderr)
            sys.exit(1)
        print(f"Using minimap2: {minimap2_bin}", file=sys.stderr)
    
    # Run minimap2 with debug flags
    print(f"Running minimap2 with debug flags...", file=sys.stderr)
    debug_output = run_minimap2_debug(minimap2_bin, args.ref, args.query)
    
    # Parse debug output
    print(f"Parsing debug output...", file=sys.stderr)
    parsed = parse_debug_output(debug_output)
    
    # Count totals across all queries
    total_anchors = sum(len(q["expected_anchors"]) for q in parsed.queries)
    total_chains = sum(len(q["expected_chains"]) for q in parsed.queries)
    total_alignments = sum(len(q["expected_alignments"]) for q in parsed.queries)
    
    print(f"Found {len(parsed.queries)} query sequences", file=sys.stderr)
    print(f"Found {total_anchors} total anchors", file=sys.stderr)
    print(f"Found {total_chains} total chains", file=sys.stderr)
    print(f"Found {total_alignments} total alignments", file=sys.stderr)
    
    # Generate JSON
    json_data = generate_json(
        parsed,
        args.ref,
        args.query,
        args.output,
        args.name,
        args.description
    )
    
    # Output
    json_str = json.dumps(json_data, indent=2)
    
    if args.dry_run:
        print(json_str)
    else:
        # Create output directory if needed
        os.makedirs(os.path.dirname(args.output), exist_ok=True)
        
        with open(args.output, 'w') as f:
            f.write(json_str)
        
        print(f"Generated: {args.output}", file=sys.stderr)


if __name__ == "__main__":
    main()
