#!/usr/bin/env bash
# Run a GPU binary under (device) AddressSanitizer with full, symbolized reports.
#
# Sets every environment variable needed for device ASan to load and to produce
# the most informative reports possible on AMD GPUs (ROCm):
#   * HSA_XNACK=1              - device ASan requires XNACK
#   * LD_LIBRARY_PATH          - the instrumented ROCm runtime (ROCm 10:
#                                core-asan-<X.Y> or $ROCM_ASAN_PATH; ROCm 7:
#                                rocm-asan's lib/asan) + the Clang ASan runtime,
#                                so the report path works
#                                (otherwise: "Hostcall: no handler for service 4")
#   * ASAN_SYMBOLIZER_PATH     - llvm-symbolizer, so device frames show
#                                file:line:col instead of "??:0:0"
#   * ASAN_OPTIONS             - richer reporting (full stacks, stats, module map)
#
# Build the binary first with the device-ASan preset (host + GPU, -O0):
#     cmake --preset asan-gpu && cmake --build out/asan-gpu/build -j"$(nproc)"
#
# Usage:
#     scripts/run_gpu_asan.sh <binary> [args...]
# Examples:
#     scripts/run_gpu_asan.sh out/asan-gpu/build/tests/gpu/test_gpu \
#         --gtest_filter='GpuAlign*.*'
#     scripts/run_gpu_asan.sh out/asan-gpu/build/bin/minimap2 -ax map-ont ref.fa reads.fq
#
# Set MM_ASAN_KEEP_GOING=1 to continue past the first error (requires the binary
# to have been built with -fsanitize-recover=address).
set -euo pipefail

if [[ $# -lt 1 ]]; then
    echo "usage: $0 <gpu-binary> [args...]" >&2
    exit 2
fi

ROCM_DIR="${ROCM_PATH:-/opt/rocm}"
if [[ -e "${ROCM_DIR}/lib/libamdhip64.so" ]]; then
    ROCM_REAL="$(dirname "$(readlink -f "${ROCM_DIR}/lib")")"
    [[ "$(basename "${ROCM_REAL}")" == core-[0-9]* ]] && ROCM_DIR="${ROCM_REAL}"
else
    ROCM_CORE="$(ls -d "${ROCM_DIR}"/core-[0-9]* 2>/dev/null | sort -V | tail -1)"
    [[ -n "${ROCM_CORE}" ]] && ROCM_DIR="${ROCM_CORE}"
fi

ROCM_ASAN="${ROCM_ASAN_PATH:-}"
if [[ -z "${ROCM_ASAN}" && "$(basename "${ROCM_DIR}")" == core-[0-9]* ]]; then
    ROCM_ASAN="$(dirname "${ROCM_DIR}")/core-asan-$(basename "${ROCM_DIR}" | sed 's/^core-//')"
fi
if [[ -n "${ROCM_ASAN}" ]]; then
    ASAN_LIB_DIR="${ROCM_ASAN}/lib:${ROCM_ASAN}/lib/llvm/lib:${ROCM_ASAN}/lib/rocm_sysdeps/lib"
    ASAN_HIP="${ROCM_ASAN}/lib/libamdhip64.so"
    ASAN_INSTALL="amdrocm-runtime-asan<X.Y> from https://stable.repo.amd.com/rocm/core/packages-asan/"
else
    ASAN_LIB_DIR="${ROCM_DIR}/lib/asan"
    ASAN_HIP="${ASAN_LIB_DIR}/libamdhip64.so"
    ASAN_INSTALL="rocm-asan (Ubuntu 22.04 only): sudo apt-get install rocm-asan"
fi
SYMBOLIZER="${ROCM_DIR}/llvm/bin/llvm-symbolizer"

# Locate the Clang ASan runtime directory (libclang_rt.asan-x86_64.so) via the
# ROCm clang, so the binary's rpath/loader can resolve it.
CLANG="${ROCM_DIR}/llvm/bin/amdclang"
RTL_DIR=""
if [[ -x "${CLANG}" ]]; then
    RTL="$("${CLANG}" -print-file-name=libclang_rt.asan-x86_64.so 2>/dev/null || true)"
    [[ -f "${RTL}" ]] && RTL_DIR="$(dirname "${RTL}")"
fi

if [[ ! -e "${ASAN_HIP}" ]]; then
    echo "WARNING: ${ASAN_HIP} not found - the instrumented ROCm runtime" >&2
    echo "         is not installed. Device ASan reports will not work." >&2
    echo "         Install ${ASAN_INSTALL}" >&2
fi

halt=1
[[ "${MM_ASAN_KEEP_GOING:-0}" == "1" ]] && halt=0

# Rich ASan reporting:
#   symbolize=1               - resolve frames to file:line:col
#   print_stats=1             - allocation/shadow stats at exit
#   print_module_map=1        - module map for offset-only frames
#   malloc_context_size=20    - deeper allocation/free backtraces
#   strict_string_checks=1    - catch more libc misuse
#   detect_stack_use_after_return=1
#   detect_leaks=0            - HSA/HIP runtime "leaks" are not real; suppress
# Note: fast_unwind_on_malloc is left at its default (1). Forcing the slow
# unwinder on every allocation makes startup hang under the HIP runtime, which
# performs thousands of allocations. Set MM_ASAN_SLOW_UNWIND=1 to force it.
ASAN_OPTS="halt_on_error=${halt}:symbolize=1:print_stats=1:print_module_map=1"
ASAN_OPTS+=":malloc_context_size=20:strict_string_checks=1"
ASAN_OPTS+=":detect_stack_use_after_return=1:detect_leaks=0:abort_on_error=1"
[[ "${MM_ASAN_SLOW_UNWIND:-0}" == "1" ]] && ASAN_OPTS+=":fast_unwind_on_malloc=0"

# Always tee the complete, unfiltered report to a log file so nothing is lost.
LOG="${MM_ASAN_LOG:-/tmp/mm_asan_$(date +%Y%m%d_%H%M%S)_$$.log}"
echo "[run_gpu_asan] logging full output to: ${LOG}" >&2

set +e
env \
    HSA_XNACK=1 \
    LD_LIBRARY_PATH="${ASAN_LIB_DIR}:${RTL_DIR}:${LD_LIBRARY_PATH:-}" \
    ASAN_SYMBOLIZER_PATH="${SYMBOLIZER}" \
    HIP_ENABLE_DEFERRED_LOADING=0 \
    ASAN_OPTIONS="${ASAN_OPTS}" \
    "$@" 2>&1 | tee "${LOG}"
rc=${PIPESTATUS[0]}
echo "[run_gpu_asan] exit=${rc}; full log: ${LOG}" >&2
exit "${rc}"
