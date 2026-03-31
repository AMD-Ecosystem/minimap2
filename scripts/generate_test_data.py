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
Generate JSON test data files from minimap2 --json-dump-dir output.

Runs minimap2 with --json-dump-dir to dump structured JSON intermediate
data (seeds, chains, alignments) per query sequence, then combines them
into a single test data JSON file consumable by unit tests.

No special build flags are required -- any standard minimap2 build
supports the --json-dump-dir option.

Arguments:
  --ref PATH          Reference FASTA file (required)
  --query PATH        Query FASTA file (required)
  --output PATH       Output JSON file (required)
  --minimap2 PATH     minimap2 binary (auto-detected from build tree if omitted)
  -x, --preset NAME   minimap2 preset (e.g. map-ont, map-pb, map-hifi, sr)
  --name TEXT         Test name (auto-generated from file names if omitted)
  --description TEXT  Human-readable test description
  --dry-run           Print combined JSON to stdout without writing file

Output JSON schema:
  {
    "name": "...",
    "description": "...",
    "reference": "ref.fa",
    "query": "query.fa",
    "preset": "map-ont",
    "queries": [
      {
        "query_name": "read1",
        "seeds": [...],
        "chains": [...],
        "alignments": [
          {
            "query_name", "query_start", "query_end",
            "target_name", "target_start", "target_end",
            "strand", "mapq", "cigar", "score",
            "y_position", "NM", "blen"
          }
        ]
      }
    ]
  }

Key behaviors:
  - Auto-detects minimap2 binary in out/*/bin/ build tree
  - Forces -t 1 -a for deterministic single-threaded output
  - Combines per-query JSON files in natural sort order (read2 < read10)
  - Extracts y-position from the r2 field of each chain anchor
  - Alignment records include 13 fields from SAM output

Usage:
    ./generate_test_data.py --ref reference.fa --query query.fa --output test_data.json

    # Or with explicit minimap2 binary:
    ./generate_test_data.py --ref reference.fa --query query.fa --output test_data.json \
        --minimap2 /path/to/minimap2
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
import shutil
from pathlib import Path
from typing import Dict, List, Optional

from json_dump_utils import discover_query_names, load_stage_json


def run_minimap2_json_dump(minimap2_bin: str, ref_path: str, query_path: str,
                           preset: Optional[str] = None) -> str:
    """Run minimap2 with --json-dump-dir and return the dump directory path.
    
    Creates a temporary directory, runs minimap2 with --json-dump-dir pointing
    to it, and returns the path. The caller is responsible for cleaning up
    the temporary directory.
    
    The dump directory will contain:
      seeds/{qname}.json      - per-query seed/anchor data
      chains/{qname}.json     - per-query chain data
      alignments/{qname}.json - per-query alignment data
      full/{qname}.json       - combined per-query data
    
    Args:
        preset: minimap2 preset (-x), e.g. 'map-ont', 'map-pb'. None for defaults.
    """
    dump_dir = tempfile.mkdtemp(prefix="mm2_json_dump_")
    
    # Use -t 1 to ensure single-threaded execution for consistent output.
    # Use -a (SAM output) to enable MM_F_CIGAR which triggers actual DP alignment
    # and alignment filtering in align_regs(). Without -a, the JSON dump captures
    # chain-derived coordinates (no DP refinement, no mm_select_sub filtering),
    # which don't match unit tests that enable MM_F_CIGAR.
    cmd = [minimap2_bin, "-t", "1", "-a", "--json-dump-dir", dump_dir]
    if preset:
        cmd.extend(["-x", preset])
    cmd.extend([ref_path, query_path])
    
    try:
        result = subprocess.run(
            cmd,
            capture_output=True,
            text=True,
            check=True
        )
        # Verify that JSON files were produced
        seeds_dir = os.path.join(dump_dir, "seeds")
        if not os.path.isdir(seeds_dir) or not os.listdir(seeds_dir):
            print("Warning: No JSON dump files produced. Make sure minimap2 supports --json-dump-dir.", file=sys.stderr)
            print(f"stderr: {result.stderr}", file=sys.stderr)
        return dump_dir
    except subprocess.CalledProcessError as e:
        print(f"Error running minimap2: {e}", file=sys.stderr)
        print(f"stdout: {e.stdout}", file=sys.stderr)
        print(f"stderr: {e.stderr}", file=sys.stderr)
        shutil.rmtree(dump_dir, ignore_errors=True)
        sys.exit(1)


def parse_json_dump_dir(dump_dir: str) -> List[Dict]:
    """Parse per-query JSON files from --json-dump-dir output.
    
    Reads seeds, chains, and alignments subdirectories and combines
    per-query data into the test data format:
    [
        {
            "name": "query_name",
            "expected_anchors": [{"x": "123", "y": "456"}, ...],
            "expected_chains": [{"score": N, "length": N, ...}, ...],
            "expected_alignments": [{"score": N, "dp_score": N, ...}, ...]
        },
        ...
    ]
    """
    # Collect all query names from any subdirectory
    query_names = discover_query_names(dump_dir)
    
    # index_params extracted from the first seed JSON (minimap2 writes the
    # actual mi->k and mi->w used during indexing)
    index_params = None
    
    queries = []
    for qname in query_names:
        query_data = {
            "name": qname,
            "expected_anchors": [],
            "expected_chains": [],
            "expected_alignments": []
        }
        
        # Parse seeds
        seed_json = load_stage_json(dump_dir, "seeds", qname)
        if seed_json is not None:
            # Extract index_params from the first seed file we encounter
            if index_params is None and "index_params" in seed_json:
                index_params = seed_json["index_params"]
            for anchor in seed_json.get("seeds", []):
                # x is stored as full uint64 (raw mm128_t.x)
                # y is stored as full uint64 (raw mm128_t.y), but only the
                # lower 32 bits are the query position — extract that for
                # compatibility with the test loader (ExpectedAnchor.y is uint32)
                raw_y = int(anchor["y"])
                query_pos = raw_y & 0xFFFFFFFF
                query_data["expected_anchors"].append({
                    "x": str(anchor["x"]),  # Keep as string for uint64 precision
                    "y": str(query_pos)
                })
        
        # Parse chains
        chain_json = load_stage_json(dump_dir, "chains", qname)
        if chain_json is not None:
            for chain in chain_json.get("chains", []):
                query_data["expected_chains"].append({
                    "score": int(chain["score"]),
                    "length": int(chain["length"]),
                    "first_qpos": int(chain["first_qpos"]),
                    "first_tpos": int(chain["first_tpos"]),
                    "last_qpos": int(chain["last_qpos"]),
                    "last_tpos": int(chain["last_tpos"])
                })
        
        # Parse alignments
        align_json = load_stage_json(dump_dir, "alignments", qname)
        if align_json is not None:
            for aln in align_json.get("alignments", []):
                query_data["expected_alignments"].append({
                    "score": int(aln["score"]),
                    "dp_score": int(aln.get("dp_score", 0)),
                    "qs": int(aln["qs"]),
                    "qe": int(aln["qe"]),
                    "rs": int(aln["rs"]),
                    "re": int(aln["re"]),
                    "mapq": int(aln["mapq"]),
                    "rev": int(aln["rev"]),
                    "n_cigar_ops": int(aln.get("n_cigar_ops", 0)),
                    "blen": int(aln.get("blen", 0)),
                    "mlen": int(aln.get("mlen", 0)),
                    "dp_max": int(aln.get("dp_max", 0)),
                    "n_ambi": int(aln.get("n_ambi", 0))
                })
        
        queries.append(query_data)
    
    return queries, index_params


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
    queries: List[Dict],
    ref_path: str,
    query_path: str,
    output_path: str,
    test_name: Optional[str] = None,
    description: Optional[str] = None,
    preset: Optional[str] = None,
    index_params: Optional[Dict] = None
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
    def natural_sort_key(query):
        """Natural sort key for query names like q1, q2, ..., q10, q11."""
        parts = re.split(r'(\d+)', query["name"])
        return [int(part) if part.isdigit() else part for part in parts]
    
    sorted_queries = sorted(queries, key=natural_sort_key)
    
    # Use index_params from the JSON dump (actual values used by minimap2)
    # Fall back to defaults if not available
    idx_params = index_params if index_params else {"k": 15, "w": 10}
    
    data = {
        "name": test_name,
        "description": description,
        "reference": {
            "file": rel_ref_path
        },
        "query": {
            "file": rel_query_path
        },
        "index_params": idx_params,
        "queries": sorted_queries  # Per-query expectations sorted by name
    }
    
    if preset:
        data["preset"] = preset
    
    return data


def find_minimap2_binary() -> Optional[str]:
    """Try to find minimap2 binary.
    
    Searches common build output locations. Any standard minimap2 build
    supports --json-dump-dir, so no special build flags are required.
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
        description="Generate JSON test data from minimap2 --json-dump-dir output",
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
    parser.add_argument("-x", "--preset", help="minimap2 preset (e.g. map-ont, map-pb, map-hifi, sr)")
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
    
    # Run minimap2 with --json-dump-dir
    print(f"Running minimap2 with --json-dump-dir...", file=sys.stderr)
    dump_dir = run_minimap2_json_dump(minimap2_bin, args.ref, args.query, args.preset)
    
    try:
        # Parse JSON dump files
        print(f"Parsing JSON dump files from {dump_dir}...", file=sys.stderr)
        queries, index_params = parse_json_dump_dir(dump_dir)
        
        # Count totals across all queries
        total_anchors = sum(len(q["expected_anchors"]) for q in queries)
        total_chains = sum(len(q["expected_chains"]) for q in queries)
        total_alignments = sum(len(q["expected_alignments"]) for q in queries)
        
        print(f"Found {len(queries)} query sequences", file=sys.stderr)
        print(f"Found {total_anchors} total anchors", file=sys.stderr)
        print(f"Found {total_chains} total chains", file=sys.stderr)
        print(f"Found {total_alignments} total alignments", file=sys.stderr)
        
        # Generate JSON
        json_data = generate_json(
            queries,
            args.ref,
            args.query,
            args.output,
            args.name,
            args.description,
            args.preset,
            index_params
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
    finally:
        # Clean up temporary dump directory
        shutil.rmtree(dump_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
