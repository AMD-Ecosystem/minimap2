#!/usr/bin/env bash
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

# Verify that --gpu-align produces byte-identical SAM to the CPU path for each
# of the three KSW2 DP kernels selected by mm_align_pair():
#
#   extd2  dual-affine (default)
#   extz2  affine, selected when q == q2 && e == e2
#   exts2  spliced, selected when MM_F_SPLICE is set
#
# This is an end-to-end check on purpose. Unit tests that drive a single read
# through mm_map_align() do not reproduce the extension boundaries the full
# pipeline produces, and have been observed to pass while the binary emitted
# divergent SAM (a lost row maximum at the last DP column cost one base at the
# end of an extension).
#
# Usage: check_gpu_align_parity.sh <minimap2> <ref.fa> <query.fa> [workdir]

set -u -o pipefail

MM=${1:?usage: $0 <minimap2> <ref.fa> <query.fa> [workdir]}
REF=${2:?usage: $0 <minimap2> <ref.fa> <query.fa> [workdir]}
QRY=${3:?usage: $0 <minimap2> <ref.fa> <query.fa> [workdir]}
WORK=${4:-$(mktemp -d)}

mkdir -p "$WORK"

# name:flags -- flags must force the intended kernel in mm_align_pair()
MODES=(
	"extd2:-ax map-ont"
	"extz2:-ax map-ont -O4,4 -E2,2"
	"exts2:-ax splice"
)

status=0
for mode in "${MODES[@]}"; do
	name=${mode%%:*}
	flags=${mode#*:}
	cpu="$WORK/$name.cpu.sam"
	gpu="$WORK/$name.gpu.sam"

	# @PG carries the command line, which necessarily differs between runs.
	# shellcheck disable=SC2086
	"$MM" $flags -t1 "$REF" "$QRY" 2>/dev/null | grep -v '^@PG' >"$cpu"
	# shellcheck disable=SC2086
	"$MM" $flags --gpu-align -t1 "$REF" "$QRY" 2>/dev/null | grep -v '^@PG' >"$gpu"

	if [[ ! -s $cpu ]]; then
		echo "FAIL $name: CPU run produced no alignments"
		status=1
		continue
	fi

	if diff -q "$cpu" "$gpu" >/dev/null; then
		echo "PASS $name: GPU matches CPU ($(grep -vc '^@' "$cpu") records)"
	else
		echo "FAIL $name: GPU diverges from CPU"
		diff "$cpu" "$gpu" | head -20
		status=1
	fi
done

exit $status
