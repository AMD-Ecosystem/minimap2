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

cmake_minimum_required(VERSION 3.18)

# Unified version management — single source of truth is the VERSION file
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.cmake)
project(minimap2 VERSION ${MM_CMAKE_VERSION} LANGUAGES C CXX)

# Options
option(BUILD_EXTRA "Build extra programs (sdust, minimap2-lite)" OFF)
option(BUILD_TESTING "Build unit tests" OFF)
option(BUILD_CLI_TOOLS "Build CLI tools for staged mapping (mm2_seed, mm2_chain, mm2_align)" ON)
option(BUILD_GPU_BENCH "Build GPU kernel config benchmark tool" OFF)
option(BUILD_PYTHON "Build Python bindings (mappy module)" OFF)
option(BUILD_PYTHON_ONLY "Build only Python module (skip shared lib and executables)" OFF)
option(ENABLE_COVERAGE "Enable code coverage" OFF)
option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
# Device (GPU) ASan policy when ENABLE_ASAN=ON on a GPU build:
#   AUTO - enable device-side ASan automatically if the toolchain supports it,
#          otherwise fall back to host-only ASan (default)
#   ON   - force device ASan; warn and fall back to host-only if unsupported
#   OFF  - host-only ASan even on a GPU build
set(GPU_ASAN "AUTO" CACHE STRING "Device (GPU) AddressSanitizer policy: AUTO, ON, or OFF")
set_property(CACHE GPU_ASAN PROPERTY STRINGS AUTO ON OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(ENABLE_UBSAN "Enable UndefinedBehaviorSanitizer (host code)" OFF)
option(MM_ENABLE_WARNINGS "Enable an extended compiler warning set (narrowing/overflow checks)" OFF)
option(MM_ENABLE_HARDENING "Enable runtime hardening (FORTIFY_SOURCE, stack protector, CF protection) on host C/C++ code" OFF)
option(ENABLE_PROFILING "Enable profiling instrumentation (ITT/NVTX/ROCTX)" OFF)
option(ENABLE_TRACE "Enable trace logging with timing" OFF)
option(MM_ENABLE_CLANG_TIDY "Run clang-tidy on first-party C++/HIP sources during the build (requires clang-tidy on PATH)" OFF)
set(MM_CLANG_TIDY_CHECKS "" CACHE STRING "Optional clang-tidy -checks override (e.g. '-*,bugprone-implicit-widening-of-multiplication-result'); empty uses .clang-tidy")
option(MM_ENABLE_CPPCHECK "Run cppcheck on first-party C/C++ sources during the build (requires cppcheck on PATH)" OFF)
option(MM_DEBUG_SEED_VERBOSE "Enable verbose debug output for mm_map_seed" OFF)
option(MM_DEBUG_CHAIN_VERBOSE "Enable verbose debug output for mm_map_chain" OFF)
option(MM_DEBUG_ALIGN_VERBOSE "Enable verbose debug output for mm_map_align" OFF)
option(MM_ENABLE_SEED_GPU "Enable GPU support for mm_map_seed" OFF)
set(GPU "AMD" CACHE STRING "GPU backend: AMD, NVIDIA, or NONE for CPU-only")
set_property(CACHE GPU PROPERTY STRINGS AMD NVIDIA NONE)
set(GPUARCH "" CACHE STRING "GPU architecture (e.g., gfx942, gfx90a)")
set(MAX_MICRO_BATCH "" CACHE STRING "Maximum micro batch size")
set(DEBUG_MODE "NONE" CACHE STRING "Debug mode: NONE, info, analyze, verbose")
set(SUFFIX "" CACHE STRING "Suffix for executable name")

# Architecture options
option(SSE2_ONLY "Build for SSE2 only (no SSE4.1)" OFF)

# Detect ARM / aarch64 so the SSE kernels can be built through the sse2neon
# shim (mirrors the upstream Makefile arm_neon / aarch64 targets).
set(MM_ARM_NEON OFF)
set(MM_AARCH64 OFF)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|armv8|armv7|^arm")
    set(MM_ARM_NEON ON)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|armv8")
        set(MM_AARCH64 ON)
    endif()
endif()
option(ARM_NEON "Build the SSE kernels for ARM via sse2neon (auto-detected)" ${MM_ARM_NEON})

# Set C standard
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Set C++ standard
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# HIP executables are linked by ROCm clang, which defaults to PIE from ROCm 10;
# host objects must be PIC/PIE even where GCC does not default to it (RHEL).
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Always export compile_commands.json. It includes every first-party translation
# unit, INCLUDING the HIP ones (.cu kernels and the -x hip host .cpp), so the
# standard `run-clang-tidy -p <build>` / clangd / clang-tidy can analyze the GPU
# code using the repo-root .clang-tidy. (CMake has no CMAKE_HIP_CLANG_TIDY, so the
# build-time integration below cannot reach HIP TUs; the compile database can.)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# clang-tidy integration (opt-in; default OFF so normal builds are unaffected).
# When ON, CMake runs clang-tidy inline on every first-party C++ translation unit
# using the repo-root .clang-tidy config. This is host-C++ only (CXX language);
# the GPU/HIP sources are not reached this way -- analyze those with
# `run-clang-tidy -p <build> /gpu/` against the exported compile_commands.json.
if(MM_ENABLE_CLANG_TIDY)
    find_program(MM_CLANG_TIDY_EXE NAMES clang-tidy-22 clang-tidy
        HINTS /opt/rocm/llvm/bin /opt/rocm/bin)
    if(MM_CLANG_TIDY_EXE)
        # The -extra-arg flags make clang-tidy tolerant of the hipcc/clang
        # compile flags it re-parses each TU with (HIP offload flags etc. it
        # would otherwise report as unknown/unused), and pin the C++ standard.
        set(_mm_clang_tidy_cmd
            "${MM_CLANG_TIDY_EXE}"
            "-extra-arg=-Wno-unknown-warning-option"
            "-extra-arg=-Wno-ignored-optimization-argument"
            "-extra-arg=-Wno-unused-command-line-argument"
            "-extra-arg=-std=c++${CMAKE_CXX_STANDARD}")
        # Optional focused run: override .clang-tidy's check set from the cache.
        if(MM_CLANG_TIDY_CHECKS)
            list(APPEND _mm_clang_tidy_cmd "-checks=${MM_CLANG_TIDY_CHECKS}")
        endif()
        # Host C++ inline checking only. The GPU/HIP TUs are covered separately
        # via run-clang-tidy against compile_commands.json (see note above).
        set(CMAKE_CXX_CLANG_TIDY ${_mm_clang_tidy_cmd})
        message(STATUS "clang-tidy enabled (inline, host C++ only; GPU/HIP via run-clang-tidy -p): ${MM_CLANG_TIDY_EXE}")
    else()
        message(WARNING "MM_ENABLE_CLANG_TIDY=ON but clang-tidy was not found on PATH; skipping")
    endif()
endif()

# cppcheck integration (opt-in; default OFF). When ON, CMake runs cppcheck inline
# on every first-party C and C++ TU, reusing each TU's real compile flags. It
# complements clang-tidy with data-flow/pattern checks the Clang tooling lacks.
# The .cu HIP TUs are not reached (cppcheck does not parse HIP) -- clang-tidy
# covers those. See docs/CODE_ANALYSIS_GUIDE.md.
if(MM_ENABLE_CPPCHECK)
    find_program(MM_CPPCHECK_EXE NAMES cppcheck)
    if(MM_CPPCHECK_EXE)
        # High-signal set (style/performance left off as noise). Vendored trees
        # are suppressed; unmatchedSuppression tolerates per-TU non-matches.
        set(_mm_cppcheck_cmd
            "${MM_CPPCHECK_EXE}"
            "--template=gcc"
            "--enable=warning,portability"
            "--quiet"
            "--inline-suppr"
            "--suppress=unmatchedSuppression"
            "--suppress=*:${CMAKE_BINARY_DIR}/_deps/*"
            "--suppress=*:${CMAKE_SOURCE_DIR}/external/*")
        set(CMAKE_C_CPPCHECK ${_mm_cppcheck_cmd})
        set(CMAKE_CXX_CPPCHECK ${_mm_cppcheck_cmd})
        message(STATUS "cppcheck enabled (inline, C and C++; HIP .cu via clang-tidy): ${MM_CPPCHECK_EXE}")
    else()
        message(WARNING "MM_ENABLE_CPPCHECK=ON but cppcheck was not found on PATH; skipping")
    endif()
endif()

# The inline analyzers (CMAKE_<LANG>_CLANG_TIDY / _CPPCHECK) are global, so they
# would also scan the in-tree third-party code added later. Run them on the whole
# first-party repo (upstream included) but exclude vendored code: this walks the
# build system after all targets exist and clears the analyzer properties on every
# target whose sources live under external/ or _deps/, plus named vendored targets
# (e.g. cjson). Invoked near the end of configuration.
function(mm_exclude_vendored_from_inline_analyzers _root)
    get_property(_subs DIRECTORY "${_root}" PROPERTY SUBDIRECTORIES)
    foreach(_sub IN LISTS _subs)
        mm_exclude_vendored_from_inline_analyzers("${_sub}")
    endforeach()
    get_property(_tgts DIRECTORY "${_root}" PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_tgt IN LISTS _tgts)
        get_target_property(_tgt_src ${_tgt} SOURCE_DIR)
        if(_tgt_src MATCHES "/external/" OR _tgt_src MATCHES "/_deps/" OR _tgt STREQUAL "cjson")
            set_target_properties(${_tgt} PROPERTIES
                C_CPPCHECK "" CXX_CPPCHECK ""
                C_CLANG_TIDY "" CXX_CLANG_TIDY "")
        endif()
    endforeach()
endfunction()


# Base definitions
add_compile_definitions(HAVE_KALLOC)

# ARM NEON build flags (mirrors the upstream Makefile arm_neon / aarch64 targets).
if(ARM_NEON)
    add_compile_definitions(_FILE_OFFSET_BITS=64)
    add_compile_options(-fsigned-char)
    if(NOT MM_AARCH64)
        add_compile_options(-mfpu=neon)
    endif()
    message(STATUS "ARM NEON build enabled (SSE kernels via sse2neon)")
endif()

# Debug verbose flags for split kernel functions
if(MM_DEBUG_SEED_VERBOSE)
    add_compile_definitions(MM_DEBUG_SEED_VERBOSE)
    message(STATUS "MM_DEBUG_SEED_VERBOSE enabled")
endif()
if(MM_DEBUG_CHAIN_VERBOSE)
    add_compile_definitions(MM_DEBUG_CHAIN_VERBOSE)
    message(STATUS "MM_DEBUG_CHAIN_VERBOSE enabled")
endif()
if(MM_DEBUG_ALIGN_VERBOSE)
    add_compile_definitions(MM_DEBUG_ALIGN_VERBOSE)
    message(STATUS "MM_DEBUG_ALIGN_VERBOSE enabled")
endif()

# MAX_MICRO_BATCH definition
if(MAX_MICRO_BATCH)
    add_compile_definitions(MAX_MICRO_BATCH=${MAX_MICRO_BATCH})
    set(CONFIG_DEFS "-DMICRO_BATCH=${MAX_MICRO_BATCH}")
endif()

# =============================================================================
# Build Configuration
# =============================================================================
# CMAKE_BUILD_TYPE controls optimization and debug symbols (standard CMake):
#   - Release: -O3 -DNDEBUG (default, optimized, no debug symbols)
#   - RelWithDebInfo: -O2 -g -DNDEBUG (optimized with debug symbols for profiling/VTune)
#   - Debug: -O0 -g (debug symbols, no optimization)
#
# DEBUG_MODE controls minimap2-specific debug defines (independent of build type):
#   - info: DEBUG_PRINT (enables debug print statements)
#   - analyze: DEBUG_PRINT + DEBUG_CHECK (adds runtime checks)
#   - verbose: DEBUG_PRINT + DEBUG_CHECK + DEBUG_VERBOSE (full debug output)
# =============================================================================

# Set default build type if not specified
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

# DEBUG_MODE: Only adds debug defines, does NOT affect optimization/symbols
if(DEBUG_MODE STREQUAL "info")
    add_compile_definitions(DEBUG_PRINT)
    message(STATUS "Debug mode: info (DEBUG_PRINT enabled)")
elseif(DEBUG_MODE STREQUAL "analyze")
    add_compile_definitions(DEBUG_PRINT DEBUG_CHECK)
    message(STATUS "Debug mode: analyze (DEBUG_PRINT + DEBUG_CHECK enabled)")
elseif(DEBUG_MODE STREQUAL "verbose")
    add_compile_definitions(DEBUG_PRINT DEBUG_CHECK DEBUG_VERBOSE)
    message(STATUS "Debug mode: verbose (DEBUG_PRINT + DEBUG_CHECK + DEBUG_VERBOSE enabled)")
endif()

# Code Coverage
# LLVM/Clang path supports GPU=AMD: HIP sources are instrumented on the HOST
# compilation pass only (via -Xarch_host) on ROCm 7, which ships no device-side
# profile runtime. ROCm 10 also instruments device code (see enable_language(HIP)).
# GCC path stays CPU-only (GPU=NONE): GCC's gcov cannot consume the .gcno files
# that ROCm clang emits for HIP sources.
if(ENABLE_COVERAGE)
    if(COVERAGE_TYPE STREQUAL "LLVM" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        # Non-HIP (C/C++) sources: instrument normally.
        add_compile_options(
            $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-g>
            $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-O0>
            $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fprofile-instr-generate>
            $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fcoverage-mapping>
        )
        # HIP sources: instrument the host pass only; the amdgcn device pass has
        # no profile runtime (would fail with undefined __llvm_profile_* symbols).
        add_compile_options(
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-g -O0 -Xarch_host -fprofile-instr-generate -Xarch_host -fcoverage-mapping>"
        )
        add_link_options(-fprofile-instr-generate)
        message(STATUS "Code coverage enabled (LLVM/Clang, GPU host code instrumented)")
    else()
        # GCC coverage flags (CPU-only build)
        add_compile_options(-g -O0 --coverage -fprofile-arcs -ftest-coverage)
        add_link_options(--coverage)
        message(STATUS "Code coverage enabled (GCC/gcov)")
    endif()
endif()

# Sanitizers
if(ENABLE_ASAN)
    # Auto-detect whether full device (GPU) ASan can be enabled. Requirements:
    #   * GPU=AMD (there is HIP device code to instrument),
    #   * an all-Clang host toolchain (amdclang/clang) — mixing GCC's libasan
    #     with Clang's device ASan runtime aborts at startup with a shadow-memory
    #     conflict, so the host C/C++ TUs must use the same Clang runtime, and
    #   * the Clang ASan device runtime (libclang_rt.asan) shipped with the
    #     compiler.
    # The clang-built binary links the shared libclang_rt.asan; at RUN time the
    # ASan-instrumented ROCm runtime must be on LD_LIBRARY_PATH (resolved and
    # checked in the GPU setup block below). Set GPU_ASAN=OFF to force host-only.
    set(_mm_gpu_asan OFF)
    if(GPU STREQUAL "AMD" AND NOT GPU_ASAN STREQUAL "OFF")
        set(_mm_gpu_asan_reason "")
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            set(_mm_gpu_asan_reason "host C/C++ compiler is '${CMAKE_CXX_COMPILER_ID}', not Clang (use the ROCm amdclang/amdclang++ toolchain, e.g. the 'asan-gpu' preset)")
        else()
            execute_process(COMMAND ${CMAKE_CXX_COMPILER} -print-file-name=libclang_rt.asan-x86_64.so
                OUTPUT_VARIABLE _mm_asan_rtl OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(NOT _mm_asan_rtl OR NOT EXISTS "${_mm_asan_rtl}")
                set(_mm_gpu_asan_reason "Clang AddressSanitizer runtime (libclang_rt.asan-x86_64.so) not found for ${CMAKE_CXX_COMPILER}")
            endif()
        endif()
        if(_mm_gpu_asan_reason STREQUAL "")
            set(_mm_gpu_asan ON)
        elseif(GPU_ASAN STREQUAL "ON")
            message(WARNING "GPU_ASAN=ON but device ASan is unavailable: ${_mm_gpu_asan_reason}. Falling back to host-only ASan.")
        else()
            message(STATUS "Device ASan not available (${_mm_gpu_asan_reason}); using host-only ASan.")
        endif()
    endif()

    # Host instrumentation (always applied to non-HIP TUs and the host pass).
    add_compile_options(
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fsanitize=address>
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fno-omit-frame-pointer>
    )
    add_link_options(-fsanitize=address)

    if(_mm_gpu_asan)
        # Instrument both host and device passes of HIP TUs. -shared-libsan links
        # the shared ASan runtime so host and device share one runtime. xnack+ is
        # forced onto the GPU arch in the GPU setup block below (device ASan
        # requires XNACK; run with HSA_XNACK=1).
        get_filename_component(_mm_asan_rtl_dir "${_mm_asan_rtl}" DIRECTORY)
        add_compile_options(
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-fsanitize=address -shared-libsan -fno-omit-frame-pointer>"
        )
        add_link_options(-shared-libsan "-Wl,-rpath,${_mm_asan_rtl_dir}")
        set(MM_GPU_ASAN_ACTIVE ON)   # consumed by the GPU arch block (xnack+)
        message(STATUS "AddressSanitizer enabled (host + GPU device code)")
    else()
        # Host-only: leave the HIP device pass uninstrumented (host pass only).
        add_compile_options(
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xarch_host -fsanitize=address>"
        )
        message(STATUS "AddressSanitizer enabled (host code only)")
    endif()
endif()

if(ENABLE_TSAN)
    # TSan needs ONE consistent runtime in the process. A mixed GCC-host /
    # Clang-HIP build links two incompatible libtsan runtimes (the Clang HIP
    # objects emit __tsan_memcpy/memset/memmove that GCC's libtsan lacks), so on
    # a GPU build TSan requires an all-Clang toolchain — the 'tsan' preset uses
    # amdclang for both host and HIP. The amdgcn device pass has no TSan support,
    # so only the host pass of HIP TUs is instrumented (-Xarch_host); this also
    # covers the GPU-dispatch worker threading. NOTE: TSan needs
    # vm.mmap_rnd_bits<=28 (sudo sysctl -w vm.mmap_rnd_bits=28) or 'setarch -R';
    # run with TSAN_OPTIONS=suppressions=$PWD/tsan.supp.
    if(GPU STREQUAL "AMD" AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(WARNING "ENABLE_TSAN on a GPU build requires an all-Clang toolchain (use the 'tsan' preset). Mixing a GCC host with the Clang HIP pass links incompatible TSan runtimes.")
    endif()
    add_compile_options(
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fsanitize=thread>
        "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xarch_host -fsanitize=thread>"
    )
    add_link_options(-fsanitize=thread)
endif()

# UndefinedBehaviorSanitizer — host code only. The amdgcn device pass has no
# UBSan runtime, so HIP device compilation is excluded (same pattern as the
# coverage block). This keeps ENABLE_UBSAN usable on GPU builds to catch
# host-side integer-overflow / UB in the CPU pipeline at runtime.
if(ENABLE_UBSAN)
    # The vptr/function sub-checks are RTTI-dependent and emit toolchain-specific
    # runtime symbols (e.g. __ubsan_vptr_type_cache). This is a mixed-toolchain
    # build (GCC host TUs + Clang HIP host pass), and HIP executables are linked
    # by Clang while plain C/C++ executables are linked by GCC — so each linker
    # sees the other compiler's vptr symbols as undefined. We therefore disable
    # vptr on both passes (GCC accepts -fno-sanitize=vptr) and additionally the
    # Clang-only 'function' check on the HIP host pass. This keeps the build
    # linkable while retaining the valuable integer-overflow / bounds / shift /
    # alignment / null checks. The amdgcn device pass has no UBSan runtime at all,
    # so HIP device code is excluded.
    add_compile_options(
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fsanitize=undefined>
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fno-sanitize=vptr>
        $<$<NOT:$<COMPILE_LANGUAGE:HIP>>:-fno-omit-frame-pointer>
        "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xarch_host -fsanitize=undefined -Xarch_host -fno-sanitize=vptr,function>"
    )
    add_link_options(-fsanitize=undefined)
    message(STATUS "UndefinedBehaviorSanitizer enabled (host code)")
endif()

# Extended compiler warnings (opt-in; default OFF). -Wall/-Wextra are portable;
# the precise narrowing/overflow warnings — the class behind the GA-4 32-bit
# index bug (a 32-bit value multiplied into a >2 GB device buffer) — are
# Clang-only, so they are gated on an all-Clang toolchain. Warnings only, never
# errors, so the build is unaffected during incremental adoption.
if(MM_ENABLE_WARNINGS)
    add_compile_options(-Wall -Wextra)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_compile_options(-Wshorten-64-to-32 -Wimplicit-int-conversion -Wfloat-conversion)
    endif()
    message(STATUS "Extended compiler warnings enabled")
endif()

# Runtime hardening (opt-in). A cheap "checked" build that complements the
# sanitizers and can run in far more configs: _FORTIFY_SOURCE adds libc
# overflow checks (high value for the C code; needs optimization, so skipped in
# Debug), _GLIBCXX_ASSERTIONS bounds-checks std containers in the C++/GPU-host
# code, plus standard stack/control-flow exploit mitigations. Applied to host
# C/C++ only -- on the amdgcn (HIP) device pass these host/glibc/libstdc++
# mitigations are inert and -fcf-protection is a hard error, so the device pass
# is excluded the same way the UBSan block scopes its flags. Kept ON for the
# everyday amd-default preset and OFF for release/profile presets where the
# small runtime cost matters.
if(MM_ENABLE_HARDENING)
    include(CheckCXXCompilerFlag)
    set(_mm_harden -fstack-protector-strong -D_GLIBCXX_ASSERTIONS)
    if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
        list(APPEND _mm_harden -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=3)
    endif()
    foreach(_mm_harden_flag -fstack-clash-protection -fcf-protection)
        string(MAKE_C_IDENTIFIER "MM_HAS_${_mm_harden_flag}" _mm_harden_var)
        check_cxx_compiler_flag("${_mm_harden_flag}" ${_mm_harden_var})
        if(${_mm_harden_var})
            list(APPEND _mm_harden ${_mm_harden_flag})
        endif()
    endforeach()
    foreach(_mm_harden_opt IN LISTS _mm_harden)
        # Host C/C++ TUs get the flags directly; HIP TUs (incl. the GPU-host .cpp)
        # get them on the host sub-compilation only via -Xarch_host, mirroring the
        # UBSan scoping above, so the amdgcn device pass is untouched.
        add_compile_options($<$<NOT:$<COMPILE_LANGUAGE:HIP>>:${_mm_harden_opt}>)
        add_compile_options("$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xarch_host ${_mm_harden_opt}>")
    endforeach()
    add_link_options(-fstack-protector-strong)
    message(STATUS "Hardening enabled (host C/C++): ${_mm_harden}")
endif()

# Find required packages
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# GPU compiler setup
if(GPU STREQUAL "AMD")
    # Set ROCm path - can be overridden via -DROCM_PATH=...
    if(NOT DEFINED ROCM_PATH)
        if(DEFINED ENV{ROCM_PATH})
            set(ROCM_PATH $ENV{ROCM_PATH})
        elseif(EXISTS "/opt/rocm")
            set(ROCM_PATH "/opt/rocm")
        else()
            message(FATAL_ERROR "ROCM_PATH not found. Please set ROCM_PATH or install ROCm.")
        endif()
    endif()
    # ROCm 10+ packages install into <prefix>/core-<major>.<minor>/ and do not
    # populate <prefix>/{bin,lib}; descend into the newest such tree.
    if(NOT EXISTS "${ROCM_PATH}/lib/libamdhip64.so")
        file(GLOB _mm_rocm_cores LIST_DIRECTORIES true "${ROCM_PATH}/core-[0-9]*")
        list(SORT _mm_rocm_cores COMPARE NATURAL ORDER DESCENDING)
        foreach(_mm_rocm_core IN LISTS _mm_rocm_cores)
            if(EXISTS "${_mm_rocm_core}/lib/libamdhip64.so")
                set(ROCM_PATH "${_mm_rocm_core}")
                break()
            endif()
        endforeach()
    endif()
    # The ROCm 10 docker images symlink /opt/rocm/{bin,lib,...} into core-<X.Y>
    # (without .info); use the real tree so the version and RPATH are right.
    get_filename_component(_mm_rocm_real "${ROCM_PATH}/lib" REALPATH)
    get_filename_component(_mm_rocm_real "${_mm_rocm_real}" DIRECTORY)
    get_filename_component(_mm_rocm_real_name "${_mm_rocm_real}" NAME)
    if(_mm_rocm_real_name MATCHES "^core-[0-9]")
        set(ROCM_PATH "${_mm_rocm_real}")
    endif()
    set(MM_ROCM_VERSION "")
    if(EXISTS "${ROCM_PATH}/.info/version")
        file(STRINGS "${ROCM_PATH}/.info/version" MM_ROCM_VERSION LIMIT_COUNT 1)
    endif()
    string(REGEX MATCH "^[0-9]+\\.[0-9]+" MM_ROCM_VERSION_MAJOR_MINOR "${MM_ROCM_VERSION}")
    message(STATUS "ROCm: ${ROCM_PATH} (version ${MM_ROCM_VERSION})")

    # Runtime package names for CPack: ROCm 10 renamed and versioned them.
    if(MM_ROCM_VERSION_MAJOR_MINOR VERSION_GREATER_EQUAL "10.0")
        set(MM_ROCM_RUNTIME_PKG "amdrocm-runtime${MM_ROCM_VERSION_MAJOR_MINOR}")
        set(MM_ROCM_PROFILER_PKG "amdrocm-profiler-base${MM_ROCM_VERSION_MAJOR_MINOR}")
    else()
        set(MM_ROCM_RUNTIME_PKG "hip-runtime-amd")
        set(MM_ROCM_PROFILER_PKG "roctracer")
    endif()

    # Point CMake's HIP detection at the ROCm clang directly; it otherwise
    # relies on `hipconfig` being on PATH, which ROCm 10 packages do not set up.
    if(NOT CMAKE_HIP_COMPILER AND NOT DEFINED ENV{HIPCXX})
        foreach(_mm_hip_clang "${ROCM_PATH}/llvm/bin/clang++" "${ROCM_PATH}/lib/llvm/bin/clang++")
            if(EXISTS "${_mm_hip_clang}")
                set(CMAKE_HIP_COMPILER "${_mm_hip_clang}")
                break()
            endif()
        endforeach()
    endif()
    
    # Detect GPU architecture if not specified
    if(NOT GPUARCH)
        execute_process(
            COMMAND bash -c "'${ROCM_PATH}/bin/rocminfo' | grep -m 1 -E 'gfx[^0]{1}' | sed -e 's/ *Name: *//'"
            OUTPUT_VARIABLE GPUARCH
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(NOT GPUARCH)
            set(GPUARCH "gfx942")
            message(WARNING "Could not detect GPU architecture, defaulting to ${GPUARCH}")
        endif()
        # Cache the detected architecture
        set(GPUARCH "${GPUARCH}" CACHE STRING "GPU architecture" FORCE)
    endif()
    # Device ASan requires XNACK: append xnack+ to the base arch (see the
    # Sanitizers block). Only gfx942/gfx950 support it; skip if already suffixed.
    if(MM_GPU_ASAN_ACTIVE AND GPUARCH MATCHES "^(gfx942|gfx950)$")
        set(GPUARCH "${GPUARCH}:xnack+" CACHE STRING "GPU architecture" FORCE)
        message(STATUS "Device ASan: GPU architecture set to ${GPUARCH}")
    endif()
    if(MM_GPU_ASAN_ACTIVE)
        # ASan-instrumented ROCm runtime: ROCm 10+ installs it as a sibling
        # core-asan-<X.Y> tree (or a tarball at $ROCM_ASAN_PATH), ROCm 7 as lib/asan.
        if(DEFINED ENV{ROCM_ASAN_PATH})
            set(_mm_rocm_asan "$ENV{ROCM_ASAN_PATH}")
        elseif(MM_ROCM_VERSION_MAJOR_MINOR VERSION_GREATER_EQUAL "10.0")
            get_filename_component(_mm_rocm_parent "${ROCM_PATH}" DIRECTORY)
            set(_mm_rocm_asan "${_mm_rocm_parent}/core-asan-${MM_ROCM_VERSION_MAJOR_MINOR}")
        endif()
        if(_mm_rocm_asan)
            set(_mm_asan_libs "${_mm_rocm_asan}/lib:${_mm_rocm_asan}/lib/llvm/lib:${_mm_rocm_asan}/lib/rocm_sysdeps/lib")
            set(_mm_asan_hip "${_mm_rocm_asan}/lib/libamdhip64.so")
            set(_mm_asan_pkg "amdrocm-runtime-asan${MM_ROCM_VERSION_MAJOR_MINOR} from https://stable.repo.amd.com/rocm/core/packages-asan/")
        else()
            set(_mm_asan_libs "${ROCM_PATH}/lib/asan")
            set(_mm_asan_hip "${ROCM_PATH}/lib/asan/libamdhip64.so")
            set(_mm_asan_pkg "'rocm-asan' (Ubuntu 22.04 only)")
        endif()
        if(NOT EXISTS "${_mm_asan_hip}")
            message(WARNING "Device ASan enabled but the instrumented ROCm runtime '${_mm_asan_hip}' is missing. Install ${_mm_asan_pkg} to run; build will still complete.")
        endif()
        message(STATUS "  Run GPU binaries with: HSA_XNACK=1 LD_LIBRARY_PATH=${_mm_asan_libs}:${_mm_asan_rtl_dir} ASAN_OPTIONS=detect_leaks=0 (or scripts/run_gpu_asan.sh)")
    endif()
    message(STATUS "GPU Architecture: ${GPUARCH}")
    
    # Enable HIP language support (CMake 3.21+)
    # Note: CMAKE_HIP_ARCHITECTURES must be set BEFORE enable_language(HIP)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.21")
        set(CMAKE_HIP_ARCHITECTURES ${GPUARCH})
        enable_language(HIP)
        message(STATUS "HIP language enabled (CMake ${CMAKE_VERSION})")
    else()
        message(STATUS "CMake < 3.21: Using hipcc via CXX compiler path")
    endif()

    # ROCm 10 host code registers device profile sections, so HIP coverage must
    # instrument the device too (same recipe as rccl's cmake/DeviceLinker.cmake).
    if(ENABLE_COVERAGE AND CMAKE_HIP_COMPILER AND MM_ROCM_VERSION_MAJOR_MINOR VERSION_GREATER_EQUAL "10.0")
        execute_process(COMMAND "${CMAKE_HIP_COMPILER}" -print-resource-dir
            OUTPUT_VARIABLE _mm_clang_res OUTPUT_STRIP_TRAILING_WHITESPACE)
        set(_mm_dev_prof_rt "${_mm_clang_res}/lib/amdgcn-amd-amdhsa/libclang_rt.profile.a")
        if(NOT EXISTS "${_mm_dev_prof_rt}")
            message(FATAL_ERROR "Coverage: device profile runtime not found: ${_mm_dev_prof_rt}")
        endif()
        # Empty profile sections so device links of TUs without kernels resolve
        # __start/__stop___llvm_prf_{cnts,data,names}.
        set(_mm_prf_anchor_src "${CMAKE_BINARY_DIR}/mm_prf_section_anchor.c")
        set(_mm_prf_anchor_bc "${CMAKE_BINARY_DIR}/mm_prf_section_anchor.bc")
        file(WRITE "${_mm_prf_anchor_src}" "")
        foreach(_mm_prf_sec cnts data names)
            file(APPEND "${_mm_prf_anchor_src}"
                "__attribute__((used, retain, section(\"__llvm_prf_${_mm_prf_sec}\"))) static char mm_prf_${_mm_prf_sec}[0];\n")
        endforeach()
        execute_process(
            COMMAND "${CMAKE_HIP_COMPILER}" --target=amdgcn-amd-amdhsa -c -emit-llvm -O1
                    -o "${_mm_prf_anchor_bc}" "${_mm_prf_anchor_src}"
            RESULT_VARIABLE _mm_prf_anchor_rc ERROR_VARIABLE _mm_prf_anchor_err)
        if(NOT _mm_prf_anchor_rc EQUAL 0)
            message(FATAL_ERROR "Coverage: failed to build profile section anchor:\n${_mm_prf_anchor_err}")
        endif()
        # Internalization would drop the runtime's hidden __llvm_profile_instrument_gpu.
        add_compile_options(
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-fprofile-instr-generate -fcoverage-mapping>"
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xoffload-linker -plugin-opt=-amdgpu-internalize-symbols=false>"
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xoffload-linker ${_mm_prf_anchor_bc}>"
            "$<$<COMPILE_LANGUAGE:HIP>:SHELL:-Xoffload-linker ${_mm_dev_prof_rt}>"
        )
        # The exit-time device profile drain needs an HSA queue created before exit (see mm_gpu_create_device_list).
        add_compile_definitions(MM_HIP_DEVICE_COVERAGE)
        # ROCm 10.1+ splits the host device-profile drain into profile_rocm, which the driver links only with --hip-link.
        if(EXISTS "${_mm_clang_res}/lib/linux/libclang_rt.profile_rocm-x86_64.a")
            add_link_options(--hip-link)
        endif()
        message(STATUS "Code coverage: HIP device code instrumented (${_mm_dev_prof_rt})")
    endif()
    
    # Fallback compiler and flags (for CMake < 3.21)
    find_program(HIPCC hipcc HINTS "${ROCM_PATH}/bin" REQUIRED)
    set(GPU_COMPILER ${HIPCC})
    # One --offload-arch per architecture: GPUARCH is a list for multi-arch builds
    # and a bare ${GPUARCH} would expand into separate arguments.
    set(GPU_FLAGS -DUSEHIP)
    foreach(_gpuarch IN LISTS GPUARCH)
        list(APPEND GPU_FLAGS "--offload-arch=${_gpuarch}")
    endforeach()
    set(GPU_ANALYZE_FLAGS -Rpass-analysis=kernel-resource-usage)
    set(GPU_TEST_FLAGS -ggdb)
    
    # Note: MM_ENABLE_HIP is passed only to GPU sources and files that need it,
    # not globally, to avoid SSE files trying to include hip_runtime.h
    
    # Find HIP runtime library (required)
    # CMAKE_PREFIX_PATH outranks HINTS and may name the unversioned /opt/rocm of another ROCm release.
    find_library(HIP_RT_LIB amdhip64 HINTS ${ROCM_PATH}/lib NO_DEFAULT_PATH)
    find_library(HIP_RT_LIB amdhip64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib REQUIRED)
    set(GPU_LIBS ${HIP_RT_LIB})
    
    # Find ROCm profiling libraries (optional – only needed when profiling is enabled)
    if(ENABLE_PROFILING)
        find_library(ROCTX_LIB roctx64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib)
        find_library(ROCTRACER_LIB roctracer64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib)
        if(ROCTX_LIB AND ROCTRACER_LIB)
            list(APPEND GPU_LIBS ${ROCTX_LIB} ${ROCTRACER_LIB})
            set(HAVE_ROCTX TRUE CACHE BOOL "ROCm profiling libraries found")
            message(STATUS "Found ROCm profiling libraries")
        else()
            set(HAVE_ROCTX FALSE CACHE BOOL "ROCm profiling libraries not found")
            message(STATUS "ROCm profiling libraries not found (optional)")
        endif()
    else()
        set(HAVE_ROCTX FALSE CACHE BOOL "Profiling disabled – ROCm profiling libraries not linked")
    endif()

    # Backend-agnostic variables used by chain/align/seed/minimap2 CMakeLists.
    # GPU_LANG / GPU_ARCH_PROPERTY let the same set_source_files_properties /
    # set_target_properties calls work for either backend.
    set(GPU_LANG "HIP")
    set(GPU_ARCH_PROPERTY "HIP_ARCHITECTURES")
    set(GPU_INCLUDE_DIR "${ROCM_PATH}/include")
    set(GPU_RPATH_DIR "${ROCM_PATH}/lib")
elseif(GPU STREQUAL "NVIDIA")
    # Set CUDA toolkit path - can be overridden via -DCUDA_PATH=...
    if(NOT DEFINED CUDA_PATH)
        if(DEFINED ENV{CUDA_PATH})
            set(CUDA_PATH $ENV{CUDA_PATH})
        elseif(DEFINED ENV{CUDA_HOME})
            set(CUDA_PATH $ENV{CUDA_HOME})
        elseif(EXISTS "/usr/local/cuda")
            set(CUDA_PATH "/usr/local/cuda")
        else()
            message(FATAL_ERROR "CUDA toolkit not found. Please set CUDA_PATH or install the CUDA toolkit.")
        endif()
    endif()

    # GPUARCH is reused for CUDA as SM architecture numbers (e.g. "90" for
    # H100, "80" for A100). Unlike gfx codes, CMAKE_CUDA_ARCHITECTURES takes
    # bare numbers, so no "gfxNNN"-style default makes sense here; default to
    # H100's SM90 since that is this port's primary validation target.
    if(NOT GPUARCH)
        set(GPUARCH "90")
        message(WARNING "No GPUARCH given for GPU=NVIDIA, defaulting to ${GPUARCH} (H100). Pass -DGPUARCH=<SM version> to override.")
        set(GPUARCH "${GPUARCH}" CACHE STRING "GPU architecture" FORCE)
    endif()
    message(STATUS "GPU Architecture (CUDA SM): ${GPUARCH}")

    set(CMAKE_CUDA_ARCHITECTURES ${GPUARCH})
    set(CMAKE_CUDA_COMPILER "${CUDA_PATH}/bin/nvcc")
    enable_language(CUDA)
    message(STATUS "CUDA language enabled (CMake ${CMAKE_VERSION}, nvcc at ${CMAKE_CUDA_COMPILER})")

    set(GPU_COMPILER ${CMAKE_CUDA_COMPILER})
    # No -DUSEHIP and no --offload-arch: architecture targeting goes through
    # CMAKE_CUDA_ARCHITECTURES / the CUDA_ARCHITECTURES target property instead.
    set(GPU_FLAGS "")
    set(GPU_ANALYZE_FLAGS "")
    set(GPU_TEST_FLAGS -G -g)

    find_package(CUDAToolkit REQUIRED)
    set(GPU_LIBS CUDA::cudart)
    set(HAVE_ROCTX FALSE CACHE BOOL "ROCm profiling libraries not applicable on CUDA builds")

    set(GPU_LANG "CUDA")
    set(GPU_ARCH_PROPERTY "CUDA_ARCHITECTURES")
    set(GPU_INCLUDE_DIR "${CUDA_PATH}/include")
    set(GPU_RPATH_DIR "${CUDA_PATH}/lib64")
elseif(GPU STREQUAL "NONE")
    message(STATUS "Building CPU-only version (no GPU support)")
    set(GPU_COMPILER ${CMAKE_C_COMPILER})
    set(GPU_FLAGS "")
    set(GPU_LIBS "")
else()
    message(FATAL_ERROR "Invalid GPU option: ${GPU}. Must be AMD, NVIDIA, or NONE")
endif()

# Add analyze/verbose flags if needed
if(DEBUG_MODE STREQUAL "analyze" OR DEBUG_MODE STREQUAL "verbose")
    list(APPEND GPU_FLAGS ${GPU_ANALYZE_FLAGS})
endif()
if(DEBUG_MODE STREQUAL "verbose")
    list(APPEND GPU_FLAGS ${GPU_TEST_FLAGS})
endif()

# =============================================================================
# Helper: detect flatc version from its --version output
# Both v2.x (apt/Ubuntu) and v25.x (FetchContent/latest) share identical
# flag syntax (--cpp, --python, -o PATH). Version detection is used for
# logging and future-proofing only.
# =============================================================================
function(detect_flatc_version FLATC_EXECUTABLE_PATH FLATC_VERSION_OUT)
    execute_process(
        COMMAND ${FLATC_EXECUTABLE_PATH} --version
        OUTPUT_VARIABLE FLATC_VERSION_STR
        ERROR_VARIABLE  FLATC_VERSION_ERR
        RESULT_VARIABLE FLATC_VERSION_RESULT
    )
    if(NOT FLATC_VERSION_RESULT EQUAL 0)
        message(WARNING "Could not detect flatc version: ${FLATC_VERSION_ERR}")
        set(${FLATC_VERSION_OUT} "unknown" PARENT_SCOPE)
        return()
    endif()
    # Parse "flatc version X.Y.Z" or bare "X.Y.Z"
    string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" FLATC_VERSION_MATCH "${FLATC_VERSION_STR}")
    if(FLATC_VERSION_MATCH)
        set(${FLATC_VERSION_OUT} "${FLATC_VERSION_MATCH}" PARENT_SCOPE)
        message(STATUS "FlatBuffers flatc version detected: ${FLATC_VERSION_MATCH}")
    else()
        message(WARNING "Could not parse flatc version from: ${FLATC_VERSION_STR}")
        set(${FLATC_VERSION_OUT} "unknown" PARENT_SCOPE)
    endif()
endfunction()

find_package(FlatBuffers QUIET)
if(NOT FlatBuffers_FOUND)
    message(STATUS "System FlatBuffers not found — fetching via FetchContent")
    include(FetchContent)
    set(FLATBUFFERS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(FLATBUFFERS_BUILD_FLATLIB ON CACHE BOOL "" FORCE)
    set(FLATBUFFERS_BUILD_FLATC ON CACHE BOOL "" FORCE)
    set(FLATBUFFERS_BUILD_FLATHASH OFF CACHE BOOL "" FORCE)
    # Build-time only: keep flatc, its headers and static library out of our install and packages.
    set(FLATBUFFERS_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        flatbuffers
        GIT_REPOSITORY https://github.com/google/flatbuffers.git
        GIT_TAG        v25.12.19
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(flatbuffers)
    if(NOT TARGET flatbuffers::flatbuffers)
        add_library(flatbuffers::flatbuffers ALIAS flatbuffers)
    endif()
    set(FLATC_TARGET flatc)
    set(FLATC_VERSION "25.12.19")
else()
    find_program(FLATC_EXECUTABLE flatc REQUIRED)
    set(FLATC_TARGET)
    detect_flatc_version(${FLATC_EXECUTABLE} FLATC_VERSION)
endif()

# Generate C++ and Python bindings from FlatBuffers schema at build time.
set(FLATBUF_SCHEMA "${CMAKE_SOURCE_DIR}/schemas/query_dump.fbs")
set(FLATBUF_CPP_OUT "${CMAKE_SOURCE_DIR}/minimap2/core/include/generated")
set(FLATBUF_PY_OUT  "${CMAKE_SOURCE_DIR}/scripts/generated")
set(FLATBUF_CPP_HEADER "${FLATBUF_CPP_OUT}/query_dump_generated.h")
set(FLATBUF_PY_INIT1   "${FLATBUF_PY_OUT}/mm2/__init__.py")
set(FLATBUF_PY_INIT2   "${FLATBUF_PY_OUT}/mm2/dump/__init__.py")

file(MAKE_DIRECTORY ${FLATBUF_CPP_OUT})
file(MAKE_DIRECTORY ${FLATBUF_PY_OUT})

if(FLATC_TARGET)
    # FetchContent: generate at build time (flatc is a build target)
    add_custom_command(
        OUTPUT  ${FLATBUF_CPP_HEADER}
        COMMAND flatc --cpp -o ${FLATBUF_CPP_OUT} ${FLATBUF_SCHEMA}
        DEPENDS ${FLATBUF_SCHEMA} flatc
        COMMENT "Generating FlatBuffers C++ header (v${FLATC_VERSION})"
    )
    add_custom_command(
        OUTPUT  ${FLATBUF_PY_INIT2}
        COMMAND flatc --python -o ${FLATBUF_PY_OUT} ${FLATBUF_SCHEMA}
        COMMAND ${CMAKE_COMMAND} -E touch ${FLATBUF_PY_INIT1}
        COMMAND ${CMAKE_COMMAND} -E touch ${FLATBUF_PY_INIT2}
        DEPENDS ${FLATBUF_SCHEMA} flatc
        COMMENT "Generating FlatBuffers Python bindings (v${FLATC_VERSION})"
    )
else()
    # System flatc: run at configure time
    message(STATUS "Generating FlatBuffers with system flatc v${FLATC_VERSION}")
    execute_process(
        COMMAND ${FLATC_EXECUTABLE} --cpp -o ${FLATBUF_CPP_OUT} ${FLATBUF_SCHEMA}
        RESULT_VARIABLE FLATC_CPP_RESULT
        ERROR_VARIABLE  FLATC_CPP_ERROR
    )
    if(NOT FLATC_CPP_RESULT EQUAL 0)
        message(FATAL_ERROR "flatc --cpp failed (v${FLATC_VERSION}): ${FLATC_CPP_ERROR}")
    endif()
    execute_process(
        COMMAND ${FLATC_EXECUTABLE} --python -o ${FLATBUF_PY_OUT} ${FLATBUF_SCHEMA}
        RESULT_VARIABLE FLATC_PY_RESULT
        ERROR_VARIABLE  FLATC_PY_ERROR
    )
    if(NOT FLATC_PY_RESULT EQUAL 0)
        message(FATAL_ERROR "flatc --python failed (v${FLATC_VERSION}): ${FLATC_PY_ERROR}")
    endif()
endif()

add_custom_target(flatbuf_generated
    DEPENDS ${FLATBUF_CPP_HEADER} ${FLATBUF_PY_INIT2}
)

message(STATUS "FlatBuffers: C++ header -> ${FLATBUF_CPP_HEADER}")
message(STATUS "FlatBuffers: Python -> ${FLATBUF_PY_OUT}/mm2/dump/")
message(STATUS "FlatBuffers: Version ${FLATC_VERSION}")

# ============================================================================
# Component Libraries (Static Libraries)
# ============================================================================
# Each component is built as a separate static library in its own subdirectory.
# Dependency chain: core -> seed -> chain -> align -> libminimap2

# Common internal include paths for CLI tools, tests, and executables
# that need access to private headers
set(MM2_INTERNAL_INCLUDES
    ${CMAKE_SOURCE_DIR}/minimap2/include
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/core/include
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/external/cJSON
)

# cJSON library (third-party dependency)
add_library(cjson STATIC external/cJSON/cJSON.c)
target_include_directories(cjson 
    PUBLIC 
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/external/cJSON>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/minimap2>
)
set_target_properties(cjson PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Add minimap2 library subdirectory (builds components and libminimap2)
add_subdirectory(minimap2)

# Install targets
include(GNUInstallDirs)

# Skip installing C/C++ artifacts if only building Python module
if(NOT BUILD_PYTHON_ONLY)
    # Documentation (man page) - gzip for Debian policy compliance
    add_custom_command(
        OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/minimap2.1.gz
        COMMAND gzip -9 -c ${CMAKE_CURRENT_SOURCE_DIR}/man/minimap2.1
                > ${CMAKE_CURRENT_BINARY_DIR}/minimap2.1.gz
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/man/minimap2.1
        COMMENT "Compressing man page"
    )
    add_custom_target(man_page ALL
        DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/minimap2.1.gz
    )
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/minimap2.1.gz
        DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
    )

    # Install documentation
    install(FILES USAGE.md LICENSE.txt NEWS.md
        DESTINATION ${CMAKE_INSTALL_DOCDIR}
        COMPONENT Documentation
    )

    # Install GPU configuration file (AMD GPU builds only)
    if(GPU STREQUAL "AMD")
        install(FILES configs/gpu_config.json
            DESTINATION ${CMAKE_INSTALL_DATADIR}/minimap2/configs
        )
    endif()

    # ============================================================================
    # CMake Package Configuration (for find_package support)
    # ============================================================================
    include(CMakePackageConfigHelpers)

    # Export targets - shared library
    install(TARGETS minimap2
        EXPORT minimap2Targets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/minimap2
    )

    # Export targets - main executable
    install(TARGETS minimap2_tool
        EXPORT minimap2Targets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    # Export targets - extra programs (if built)
    if(BUILD_EXTRA)
        install(TARGETS minimap2-lite sdust
            EXPORT minimap2Targets
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
    endif()

    # Generate and install package config files
    configure_package_config_file(
        "${CMAKE_SOURCE_DIR}/cmake/minimap2Config.cmake.in"
        "${CMAKE_BINARY_DIR}/minimap2Config.cmake"
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
    )

    write_basic_package_version_file(
        "${CMAKE_BINARY_DIR}/minimap2ConfigVersion.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )

    install(EXPORT minimap2Targets
        FILE minimap2Targets.cmake
        NAMESPACE minimap2::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
    )

    install(FILES
        "${CMAKE_BINARY_DIR}/minimap2Config.cmake"
        "${CMAKE_BINARY_DIR}/minimap2ConfigVersion.cmake"
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
    )
endif() # NOT BUILD_PYTHON_ONLY

# Print configuration summary
message(STATUS "=== minimap2 Build Configuration ===")
message(STATUS "GPU Backend: ${GPU}")
if(GPU STREQUAL "AMD" OR GPU STREQUAL "NVIDIA")
    message(STATUS "GPU Architecture: ${GPUARCH}")
endif()
message(STATUS "Debug Mode: ${DEBUG_MODE}")
message(STATUS "SSE2 Only: ${SSE2_ONLY}")
message(STATUS "AddressSanitizer: ${ENABLE_ASAN}")
message(STATUS "ThreadSanitizer: ${ENABLE_TSAN}")
message(STATUS "UndefinedBehaviorSanitizer: ${ENABLE_UBSAN}")
message(STATUS "Build Extra: ${BUILD_EXTRA}")
message(STATUS "Build Testing: ${BUILD_TESTING}")
message(STATUS "Build CLI Tools: ${BUILD_CLI_TOOLS}")
message(STATUS "Build Python: ${BUILD_PYTHON}")
if(BUILD_DEB_PACKAGE)
    message(STATUS "Package: DEB (minimap2 ${MM_DEB_VERSION})")
endif()
if(BUILD_RPM_PACKAGE)
    message(STATUS "Package: RPM (minimap2 ${MM_RPM_VERSION}-${MM_RPM_RELEASE})")
endif()
if(BUILD_SLES_RPM_PACKAGE)
    message(STATUS "Package: SLES RPM (minimap2 ${MM_RPM_VERSION}-${MM_RPM_RELEASE})")
endif()

# Testing support
if(BUILD_TESTING)
    enable_testing()
    
    # Use Google Test from submodule
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    add_subdirectory(external/googletest ${CMAKE_BINARY_DIR}/external/googletest)
    
    # Add test subdirectory
    add_subdirectory(tests)
endif()

# CLI tools for staged mapping (independent of testing)
if(BUILD_CLI_TOOLS)
    add_subdirectory(cli)
endif()

# GPU kernel benchmark tool
if(BUILD_GPU_BENCH)
    add_subdirectory(tools)
endif()

# Python bindings
if(BUILD_PYTHON)
    add_subdirectory(python)
endif()

# Now that every subdirectory/target exists, strip the inline analyzers from the
# vendored (external/ + FetchContent _deps) targets so they run on first-party
# code only (upstream-derived sources still included).
if(MM_ENABLE_CLANG_TIDY OR MM_ENABLE_CPPCHECK)
    mm_exclude_vendored_from_inline_analyzers("${CMAKE_SOURCE_DIR}")
endif()

# =============================================================================
# CPack — Package Generation (.deb / .rpm)
# =============================================================================
# Supported packaging targets:
#   BUILD_DEB_PACKAGE       — Debian/Ubuntu .deb
#   BUILD_RPM_PACKAGE       — RHEL/Fedora/Rocky .rpm
#   BUILD_SLES_RPM_PACKAGE  — SLES 15 / openSUSE .rpm
#
# Build with:
#   cmake --build <build-dir> --target package
# or:
#   cd <build-dir> && cpack -G DEB   (or RPM)
# =============================================================================
option(BUILD_DEB_PACKAGE      "Enable CPack DEB package generation"              OFF)
option(BUILD_RPM_PACKAGE      "Enable CPack RPM package generation"              OFF)
option(BUILD_SLES_RPM_PACKAGE "Enable CPack RPM package generation for SLES 15"  OFF)

# BUILD_RPM_PACKAGE and BUILD_SLES_RPM_PACKAGE both target the RPM generator
# with conflicting distro-specific settings, so they are mutually exclusive.
# BUILD_DEB_PACKAGE may be combined with either RPM option.
if(BUILD_RPM_PACKAGE AND BUILD_SLES_RPM_PACKAGE)
    message(FATAL_ERROR
        "BUILD_RPM_PACKAGE and BUILD_SLES_RPM_PACKAGE are mutually exclusive "
        "(both target the RPM generator with conflicting settings). "
        "Use separate build directories for RHEL and SLES packages.")
endif()

if(BUILD_DEB_PACKAGE OR BUILD_RPM_PACKAGE OR BUILD_SLES_RPM_PACKAGE)

    # ---- Common package metadata (shared across all generators) ----
    set(CPACK_PACKAGE_NAME "minimap2")
    set(CPACK_PACKAGE_VERSION_MAJOR ${MM_VERSION_MAJOR})
    set(CPACK_PACKAGE_VERSION_MINOR ${MM_VERSION_MINOR})
    set(CPACK_PACKAGE_VERSION_PATCH ${MM_VERSION_PATCH})
    set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
        "A versatile pairwise aligner for genomic and spliced nucleotide sequences")
    set(CPACK_PACKAGE_DESCRIPTION
        "minimap2 is a fast sequence mapping and alignment program that can find \
overlaps between long noisy reads, or map long reads or their assemblies to a \
reference genome optionally with GPU acceleration.")
    set(CPACK_PACKAGE_HOMEPAGE_URL "https://github.com/AMD-Ecosystem/minimap2")
    set(CPACK_PACKAGE_CONTACT "AMD Corporation")
    set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_SOURCE_DIR}/LICENSE.txt")
    set(CPACK_RESOURCE_FILE_README  "${CMAKE_SOURCE_DIR}/USAGE.md")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_PACKAGE_DIRECTORY "${CMAKE_BINARY_DIR}/packages")
    set(CPACK_STRIP_FILES TRUE)

    # Build CPACK_GENERATOR as a list so multiple formats can be produced
    # from a single build directory (e.g. DEB + RPM).
    set(CPACK_GENERATOR "")

    # ---- Debian (.deb) ----
    if(BUILD_DEB_PACKAGE)
        list(APPEND CPACK_GENERATOR "DEB")
        set(CPACK_DEBIAN_PACKAGE_VERSION "${MM_DEB_VERSION}")

        set(CPACK_DEBIAN_PACKAGE_MAINTAINER "AMD Corporation")
        set(CPACK_DEBIAN_PACKAGE_SECTION "science")
        set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")

        # Runtime dependencies – shlibdeps will auto-detect linked shared libs,
        # but we also declare the obvious ones explicitly as a safety net.
        # shlibdeps cannot resolve ROCm libs under /opt/rocm, so those must be
        # listed manually.
        set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
        set(CPACK_DEBIAN_PACKAGE_DEPENDS "zlib1g (>= 1:1.2.11)")

        if(GPU STREQUAL "AMD")
            string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", ${MM_ROCM_RUNTIME_PKG}")
            if(HAVE_ROCTX)
                string(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", ${MM_ROCM_PROFILER_PKG}")
            endif()
        endif()
    endif()

    # ---- RPM (.rpm) — Standard (RHEL/Fedora/Rocky) or SLES 15 (openSUSE) ----
    if(BUILD_RPM_PACKAGE OR BUILD_SLES_RPM_PACKAGE)

        list(APPEND CPACK_GENERATOR "RPM")
        set(CPACK_RPM_PACKAGE_VERSION "${MM_RPM_VERSION}")

        set(CPACK_RPM_PACKAGE_LICENSE "MIT")
        set(CPACK_RPM_PACKAGE_RELEASE "${MM_RPM_RELEASE}")
        set(CPACK_RPM_PACKAGE_URL "${CPACK_PACKAGE_HOMEPAGE_URL}")
        set(CPACK_RPM_PACKAGE_DESCRIPTION "${CPACK_PACKAGE_DESCRIPTION}")
        set(CPACK_RPM_PACKAGE_AUTOREQPROV ON)

        # RPM packaging workaround:
        # By default, CPack RPM generator may add parent directories (e.g., /usr, /usr/share/man,
        # /usr/lib64/cmake, /usr/lib64/pkgconfig) to the package file list. This causes conflicts
        # because these directories are owned by system packages like 'filesystem',
        # 'pkgconf-pkg-config', and 'cmake-filesystem'.
        #
        # Using CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION ensures:
        #   - These system directories are NOT owned by this package
        #   - Actual installed files are still included automatically
        #   - RPM installs succeed without file conflicts
        #
        # This is required for all RPM-based distros (RHEL, Rocky, SLES, openSUSE).
        set(CPACK_RPM_EXCLUDE_FROM_AUTO_FILELIST_ADDITION
            /usr
            /usr/bin
            /usr/share
            /usr/share/man
            /usr/share/man/man1
            /usr/lib
            /usr/lib64
            /usr/lib64/cmake
            /usr/lib64/pkgconfig
        )

        # Distro-specific: RPM group and zlib package name
        if(BUILD_SLES_RPM_PACKAGE)
            set(CPACK_RPM_PACKAGE_GROUP "Productivity/Scientific/Other")
            set(CPACK_RPM_PACKAGE_REQUIRES "libz1 >= 1.2.11")
        else()
            set(CPACK_RPM_PACKAGE_GROUP "Applications/Engineering")
            set(CPACK_RPM_PACKAGE_REQUIRES "zlib >= 1.2.11")
        endif()

        if(GPU STREQUAL "AMD")
            string(APPEND CPACK_RPM_PACKAGE_REQUIRES ", ${MM_ROCM_RUNTIME_PKG}")
            if(HAVE_ROCTX)
                string(APPEND CPACK_RPM_PACKAGE_REQUIRES ", ${MM_ROCM_PROFILER_PKG}")
            endif()
        endif()
    endif()

    include(CPack)
endif()
