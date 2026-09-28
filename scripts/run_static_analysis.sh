#!/bin/bash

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

# Run the standalone static analyzers (clang-tidy, cppcheck, IWYU and/or
# scan-build) over the exported compile database, with the FORK-ONLY upstream
# exclusion applied here in the script (the repo-root .clang-tidy intentionally
# does NOT exclude upstream code by default). External/FetchContent code is
# always excluded.
#
# clang-tidy covers host C/C++ AND the HIP .cu kernels; cppcheck and
# include-what-you-use are host C/C++ only (cppcheck does not parse HIP; IWYU
# needs a HIP mapping file to avoid suggesting private impl headers, so the .cu
# TUs are skipped there too). scan-build runs the Clang static analyzer over the
# host C/C++ TUs and writes an HTML report (its clang-analyzer-* checks also run
# inline via clang-tidy, so it mainly adds the report + curated alpha checkers).
# 'all' runs the bug-finders (clang-tidy + cppcheck); IWYU and scan-build are
# opt-in via --tool.
#
# Usage: ./scripts/run_static_analysis.sh [OPTIONS]
#
# Options:
#   --tool {clang-tidy|cppcheck|iwyu|scan-build|all}  Analyzer(s) to run
#                                     (default: all = clang-tidy + cppcheck;
#                                     iwyu and scan-build are opt-in)
#   --build-dir DIR                   Build dir with compile_commands.json
#                                     (default: autodetect under out/*/build)
#   --include-upstream                Do NOT exclude upstream-derived sources;
#                                     analyze the full first-party tree
#   --checks CHECKS                   clang-tidy -checks override (e.g.
#                                     '-*,bugprone-implicit-widening-of-multiplication-result')
#   -j N                              Parallelism (default: nproc)
#   -h, --help                        Show this help
#
# Prerequisites: clang-tidy-22 + run-clang-tidy-22 (apt.llvm.org llvm-22),
# cppcheck, clang-tools-22 (scan-build/analyze-build), and (for --tool iwyu)
# include-what-you-use + iwyu_tool.py built against the matching clang-22. A
# configured build dir, e.g.:
#   cmake --preset amd-default
#
# Scope: runs over the first-party tree (minimap2/, cli/, tests/, tools/),
# excluding external/ submodules and FetchContent _deps/. By default the
# original minimap2-derived .c sources/headers are also excluded; the
# heavily-rewritten ones (map.c, main.c, ksw2_dispatch.c) are intentionally KEPT
# IN so their first-party changes are analyzed.

set -euo pipefail

cd "$(dirname "$0")/.."
REPO_ROOT="$PWD"

# --- single source of truth for the fork-only exclusion -----------------------

# Upstream-v2.24 .c sources that are still mostly unchanged in the fork.
UPSTREAM_SOURCES='align|bseq|esterr|example|format|hit|index|kalloc|ksw2_extd2_sse|ksw2_exts2_sse|ksw2_extz2_sse|ksw2_ll_sse|kthread|lchain|misc|options|pe|sdust|seed|sketch|splitidx'
# Upstream-v2.24 headers (vendored klib/ksw2/minimap headers carried verbatim).
UPSTREAM_HEADERS='/(bseq|cmappy|emmintrin|kalloc|kdq|ketopt|khash|krmq|kseq|ksort|ksw2|kthread|kvec|minimap|mmpriv|sdust)\.h$'

# --- option parsing -----------------------------------------------------------

TOOL="all"
BUILD_DIR=""
INCLUDE_UPSTREAM=0
CHECKS=""
JOBS="$(nproc)"

while [[ $# -gt 0 ]]; do
	case "$1" in
		--tool) TOOL="$2"; shift 2 ;;
		--build-dir) BUILD_DIR="$2"; shift 2 ;;
		--include-upstream) INCLUDE_UPSTREAM=1; shift ;;
		--checks) CHECKS="$2"; shift 2 ;;
		-j) JOBS="$2"; shift 2 ;;
		-h|--help) sed -n '25,59p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
		*) echo "Unknown option: $1" >&2; exit 2 ;;
	esac
done

case "$TOOL" in
	clang-tidy|cppcheck|iwyu|scan-build|all) ;;
	*) echo "Invalid --tool '$TOOL' (expected clang-tidy|cppcheck|iwyu|scan-build|all)" >&2; exit 2 ;;
esac

# --- locate the compile database ----------------------------------------------

if [[ -z "$BUILD_DIR" ]]; then
	for d in out/amd-default/build out/*/build; do
		if [[ -f "$d/compile_commands.json" ]]; then BUILD_DIR="$d"; break; fi
	done
fi
if [[ -z "$BUILD_DIR" || ! -f "$BUILD_DIR/compile_commands.json" ]]; then
	echo "error: no compile_commands.json found." >&2
	echo "       configure a build first, e.g.: cmake --preset amd-default" >&2
	echo "       or pass --build-dir <dir>" >&2
	exit 1
fi
echo "Using compile database: $BUILD_DIR/compile_commands.json"
if [[ "$INCLUDE_UPSTREAM" -eq 1 ]]; then
	echo "Scope: full first-party tree (upstream INCLUDED)"
else
	echo "Scope: fork-only (upstream-derived sources/headers excluded)"
fi

STATUS=0

# --- clang-tidy ---------------------------------------------------------------

run_clang_tidy() {
	local exe
	exe="$(command -v run-clang-tidy-22 || command -v run-clang-tidy || true)"
	if [[ -z "$exe" ]]; then
		echo "error: run-clang-tidy(-22) not found on PATH" >&2
		return 1
	fi
	local -a args=("-p" "$BUILD_DIR" "-j" "$JOBS"
		"-header-filter" "minimap2/(align|chain|seed|core|src|include)/")
	[[ -n "$CHECKS" ]] && args+=("-checks=$CHECKS")

	local files_regex
	# Exclude vendored TUs (external/ submodules + FetchContent _deps/) by path;
	# the compile database otherwise contains only first-party TUs. (Matching is
	# on the absolute path, so this does not depend on the repo directory name.)
	if [[ "$INCLUDE_UPSTREAM" -eq 1 ]]; then
		files_regex='^(?!.*/(external|_deps)/).*\.(c|cc|cpp|cu)$'
	else
		# Negative-lookahead also drops the upstream .c sources; -exclude-header-filter
		# drops the upstream headers (.clang-tidy keeps them by default).
		files_regex="^(?!.*/(external|_deps)/)(?!.*/($UPSTREAM_SOURCES)\.(c|cc|cpp)$).*\.(c|cc|cpp|cu)$"
		args+=("-exclude-header-filter" "$UPSTREAM_HEADERS")
	fi

	echo "==> clang-tidy ($exe)"
	"$exe" "${args[@]}" "$files_regex"
}

# --- cppcheck -----------------------------------------------------------------

run_cppcheck() {
	if ! command -v cppcheck >/dev/null 2>&1; then
		echo "error: cppcheck not found on PATH" >&2
		return 1
	fi
	echo "==> cppcheck (host C/C++ only; HIP .cu covered by clang-tidy)"
	# cppcheck's -i/--file-filter are unreliable with --project, so restrict to
	# first-party code by post-filtering the output: keep first-party prefixes
	# (drops vendored external/ + _deps/), then drop upstream-derived basenames.
	local log; log="$(mktemp)"
	# syntaxError is suppressed: cppcheck's parser false-positives on valid C++
	# the compiler accepts (e.g. GoogleTest TEST_F macros), and on such a parse
	# failure it skips the TU anyway -- clang-tidy still covers it.
	cppcheck --project="$BUILD_DIR/compile_commands.json" \
		--enable=warning,portability -j"$JOBS" --quiet --inline-suppr \
		--suppress=syntaxError \
		--template='{file}:{line}: {severity}: {id}: {message}' \
		2>"$log" 1>/dev/null || true

	if [[ "$INCLUDE_UPSTREAM" -eq 1 ]]; then
		grep -E '^(minimap2|cli|tests|tools)/' "$log" | sort -u || true
	else
		grep -E '^(minimap2|cli|tests|tools)/' "$log" \
			| grep -vE "/($UPSTREAM_SOURCES)\.(c|cc|cpp):" | sort -u || true
	fi
	rm -f "$log"
}

# --- include-what-you-use -----------------------------------------------------

run_iwyu() {
	local tool
	tool="$(command -v iwyu_tool.py || command -v iwyu_tool || true)"
	if ! command -v include-what-you-use >/dev/null 2>&1 || [[ -z "$tool" ]]; then
		echo "error: include-what-you-use / iwyu_tool.py not found on PATH" >&2
		return 1
	fi
	local mapping="$REPO_ROOT/scripts/iwyu/hip.imp"
	echo "==> include-what-you-use (host C/C++ + HIP .cu via $mapping)"
	# IWYU runs per-TU, so build the first-party file list from the compile
	# database here: drop only the vendored trees; in fork-only mode also drop
	# the upstream-derived basenames. The HIP mapping file (below) maps the
	# private clang/HIP impl headers to <hip/hip_runtime.h>, so the .cu and
	# HIP-language .cpp TUs now get usable advice and are included.
	local files
	files="$(python3 - "$BUILD_DIR/compile_commands.json" "$INCLUDE_UPSTREAM" "$UPSTREAM_SOURCES" <<'PY'
import json, sys, os, re
db, inc_up, up = sys.argv[1], sys.argv[2] == "1", sys.argv[3]
upset = set(up.split('|'))
seen = set()
for e in json.load(open(db)):
    f = e['file']
    if '/external/' in f or '/_deps/' in f:
        continue
    if not re.search(r'\.(c|cc|cpp|cu)$', f):
        continue
    base = os.path.basename(f).rsplit('.', 1)[0]
    if not inc_up and base in upset:
        continue
    if f not in seen:
        seen.add(f)
        print(f)
PY
)"
	if [[ -z "$files" ]]; then
		echo "(no first-party TUs found)"
		return 0
	fi
	# -w silences the pass-through compiler warnings (the analysis build enables
	# -Wshorten-64-to-32 etc.); IWYU's own add/remove advice is unaffected.
	# --mapping_file collapses the HIP/clang private headers onto the public
	# <hip/hip_runtime.h> umbrella so GPU TUs get advice that compiles.
	# shellcheck disable=SC2086
	"$tool" -p "$BUILD_DIR" -j "$JOBS" $files -- -w -Xiwyu --mapping_file="$mapping"
}

# --- scan-build (Clang static analyzer) ---------------------------------------

run_scan_build() {
	local ab
	for cand in /usr/lib/llvm-22/bin/analyze-build analyze-build-22 analyze-build; do
		if command -v "$cand" >/dev/null 2>&1 || [[ -x "$cand" ]]; then ab="$cand"; break; fi
	done
	if [[ -z "${ab:-}" ]]; then
		echo "error: analyze-build not found (install clang-tools-22)" >&2
		return 1
	fi
	local analyzer; analyzer="$(command -v clang-22 || command -v clang)"
	echo "==> scan-build / Clang static analyzer (host C/C++ only; HIP TUs excluded)"
	echo "    note: the clang-analyzer-* checks also run inline via clang-tidy; this"
	echo "    adds the HTML report plus a curated alpha/security checker set."
	# Build a pure-host-C/C++ compile DB: drop vendored, .cu, and HIP-language TUs
	# (the analyzer is host-clang and cannot consume hipcc/offload commands), and
	# in fork-only mode the upstream-derived basenames.
	local cdb; cdb="$(mktemp --suffix=.json)"
	python3 - "$BUILD_DIR/compile_commands.json" "$INCLUDE_UPSTREAM" "$UPSTREAM_SOURCES" "$cdb" <<'PY'
import json, sys, os
src, inc_up, up, out = sys.argv[1], sys.argv[2] == "1", sys.argv[3], sys.argv[4]
upset = set(up.split('|'))
keep = []
for e in json.load(open(src)):
    f = e['file']
    cmd = e.get('command', '') + ' '.join(e.get('arguments', []))
    if '/external/' in f or '/_deps/' in f:
        continue
    if f.endswith('.cu'):
        continue
    if 'offload-arch' in cmd or 'hipcc' in cmd or '-x hip' in cmd:  # HIP-language TUs
        continue
    base = os.path.basename(f).rsplit('.', 1)[0]
    if not inc_up and base in upset:
        continue
    keep.append(e)
json.dump(keep, open(out, 'w'))
print(f"    host C/C++ TUs analyzed: {len(keep)}")
PY
	local outdir="${SB_OUTPUT:-$BUILD_DIR/scan-build-report}"
	rm -rf "$outdir"; mkdir -p "$outdir"
	# Curated checkers beyond the on-by-default set (validated clean on this tree).
	"$ab" --cdb "$cdb" --output "$outdir" --use-analyzer "$analyzer" \
		--enable-checker optin.portability.UnixAPI \
		--enable-checker alpha.security.ArrayBoundV2 \
		--enable-checker alpha.unix.cstring.OutOfBounds \
		--enable-checker alpha.core.CastSize || true
	local n; n="$(find "$outdir" -name 'report-*.html' 2>/dev/null | wc -l)"
	if [[ "$n" -eq 0 ]]; then
		echo "    no analyzer findings."
		rm -rf "$outdir"
	else
		echo "    $n finding(s); open the report under $outdir (run scan-view <subdir>)."
	fi
	rm -f "$cdb"
}

if [[ "$TOOL" == "clang-tidy" || "$TOOL" == "all" ]]; then
	run_clang_tidy || STATUS=1
fi
if [[ "$TOOL" == "cppcheck" || "$TOOL" == "all" ]]; then
	run_cppcheck || STATUS=1
fi
if [[ "$TOOL" == "iwyu" ]]; then
	run_iwyu || STATUS=1
fi
if [[ "$TOOL" == "scan-build" ]]; then
	run_scan_build || STATUS=1
fi

exit "$STATUS"
