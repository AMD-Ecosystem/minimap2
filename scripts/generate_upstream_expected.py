#!/usr/bin/env python3

# MIT License
#
# Copyright (c) 2026 Advanced Micro Devices, Inc. All rights reserved.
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

"""Generate the upstream-minimap2 expected outputs used by the CLI tests.

Runs every command in tests/cli/upstream/manifest.json with an upstream
minimap2 binary on the deterministic inputs written by simulate() in
tests/cli/cli_cases.py, and writes tests/cli/upstream/<name>.out.gz (SAM @PG
lines removed, since they carry the version and command line). The CLI cases
upstream_cpu_output_identical and gpu_exact_output_matches_upstream compare
this fork's output against these files.

Usage:
  # Build upstream at the given git ref in a temporary worktree and use it
  generate_upstream_expected.py --ref 3c28777

  # Or use an existing upstream binary
  generate_upstream_expected.py --minimap2 /path/to/upstream/minimap2
"""

import argparse
import gzip
import json
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "tests", "cli", "upstream")
sys.path.insert(0, os.path.join(REPO, "tests", "cli"))
import cli_cases  # noqa: E402


def expand(args, work):
    return [a.replace("{src}", REPO).replace("{work}", work) for a in args]


def strip_pg(text):
    return "".join(l for l in text.splitlines(keepends=True) if not l.startswith("@PG"))


def build_upstream(ref, workdir):
    tree = os.path.join(workdir, "upstream")
    subprocess.run(["git", "-C", REPO, "worktree", "add", "--detach", tree, ref], check=True,
                   stdout=subprocess.DEVNULL)
    try:
        subprocess.run(["make", "-C", tree, f"-j{os.cpu_count() or 4}"], check=True,
                       stdout=subprocess.DEVNULL)
        binary = os.path.join(workdir, "minimap2")
        shutil.copy2(os.path.join(tree, "minimap2"), binary)
        return binary
    finally:
        subprocess.run(["git", "-C", REPO, "worktree", "remove", "--force", tree], check=False)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    src = ap.add_mutually_exclusive_group(required=True)
    src.add_argument("--minimap2", help="upstream minimap2 binary")
    src.add_argument("--ref", help="git ref of upstream minimap2 to build (e.g. 3c28777 for v2.31)")
    args = ap.parse_args()

    with open(os.path.join(OUT_DIR, "manifest.json")) as f:
        cases = json.load(f)["cases"]

    with tempfile.TemporaryDirectory() as tmp:
        binary = os.path.abspath(args.minimap2) if args.minimap2 else build_upstream(args.ref, tmp)
        version = subprocess.run([binary, "--version"], capture_output=True, text=True, check=True).stdout.strip()
        work = os.path.join(tmp, "inputs")
        os.makedirs(work)
        cli_cases.simulate(cli_cases.Env(binary, REPO, work, False))
        for c in cases:
            p = subprocess.run([binary, "-t", "1", *expand(c["args"], work)], capture_output=True, text=True)
            if p.returncode != 0:
                sys.exit(f"{c['name']}: upstream exited {p.returncode}\n{p.stderr[-2000:]}")
            with open(os.path.join(OUT_DIR, c["name"] + ".out.gz"), "wb") as f:
                f.write(gzip.compress(strip_pg(p.stdout).encode(), mtime=0))
            print(f"{c['name']}: {len(p.stdout.splitlines())} lines")
        with open(os.path.join(OUT_DIR, "UPSTREAM_VERSION"), "w") as f:
            f.write(version + "\n")
    print(f"wrote {len(cases)} expected outputs from minimap2 {version}")


if __name__ == "__main__":
    main()
