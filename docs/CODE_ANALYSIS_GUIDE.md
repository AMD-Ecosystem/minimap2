# Code Analysis Guide for minimap2

This guide is the single home for **code-analysis tooling** in minimap2 —
both **dynamic analyzers** (sanitizers that instrument the program and find bugs
at runtime) and **static analyzers** (tools that inspect the source without
running it). AddressSanitizer is the most fleshed-out today; the other tools are
documented here too and this guide will grow as they are enabled (tracked under
**AIOSS-5499**).

## Tooling status

| Category | Tool | Status | Entry point |
|----------|------|--------|-------------|
| Dynamic | **AddressSanitizer** (host + GPU device) | ✅ Enabled | `cmake --preset asan` / `asan-gpu` |
| Dynamic | **UndefinedBehaviorSanitizer** (host) | ✅ Enabled | `cmake --preset ubsan` |
| Dynamic | **ThreadSanitizer** (host + GPU-dispatch) | ✅ Enabled | `cmake --preset tsan` |
| Dynamic | **MemorySanitizer** | ⛔ Not viable | — |
| Dynamic | **LeakSanitizer** | ✅ via ASan | (bundled in `asan`) |
| Dynamic | GPU memory checking (rocprof / compute-sanitizer-equivalent) | 🟠 Planned | — |
| Static  | **clang-tidy** (C/C++/HIP) | ✅ Enabled | `-DMM_ENABLE_CLANG_TIDY=ON` |
| Static  | **Compiler warnings** (narrowing/overflow) | ✅ Enabled | `-DMM_ENABLE_WARNINGS=ON` |
| Static  | clang static analyzer (`scan-build`) | ✅ Enabled | `scripts/run_static_analysis.sh --tool scan-build` |
| Static  | **cppcheck** (host C/C++) | ✅ Enabled | `-DMM_ENABLE_CPPCHECK=ON` |
| Static  | **include-what-you-use** (host C/C++ + HIP) | ✅ Enabled | `scripts/run_static_analysis.sh --tool iwyu` |
| Hardening | **Runtime hardening** (host C/C++) | ✅ Enabled | `-DMM_ENABLE_HARDENING=ON` |
| Coverage | llvm-cov / gcov | ✅ Enabled | [`scripts/coverage.sh`](../scripts/coverage.sh) |

General rule: **build sanitizers at `-O0`** (the presets do). Optimization can
move/merge accesses and, on the AMDGPU backend, synthesize wild addresses that
produce false reports — see [Why `-O0` matters](#why--o0-matters).

---

# Dynamic analysis

## AddressSanitizer (ASan)

[AddressSanitizer](https://clang.llvm.org/docs/AddressSanitizer.html) detects
memory errors: heap/stack/global **buffer overflows**, **use-after-free** and
use-after-return, and some misuse of `memcpy`/`strlen`/etc. It instruments every
memory access and keeps a "shadow memory" map of which bytes are addressable.
minimap2 supports two flavours:

| Flavour | What is instrumented | Where it runs | Requirements |
|---------|----------------------|---------------|--------------|
| **Host ASan** | CPU pipeline + the host side of GPU orchestration code | CPU | Any OS / compiler |
| **Device ASan** | The above **plus** the GPU (amdgcn) kernels | CPU **and** GPU | The ROCm ASan runtime (ROCm 10: `amdrocm-runtime-asan<X.Y>`; ROCm 7: `rocm-asan`, Ubuntu 22.04 only), the ROCm Clang toolchain, an XNACK‑capable GPU (gfx942/gfx950) |

Host ASan already has high ROI: it found a real `heap-buffer-overflow` in
`plmem_parse_gpu_config` (cJSON parsing an unterminated buffer) and a latent
out-of-bounds read in `ksw2_extd2_gpu_multialign.cpp`.

### Quick start

Host-only (works everywhere):

```bash
cmake --preset asan
cmake --build out/asan/build -j"$(nproc)"
./out/asan/build/tests/core/test_core
```

Device (GPU) ASan (ROCm ASan runtime installed, see below):

```bash
cmake --preset asan-gpu
cmake --build out/asan-gpu/build -j"$(nproc)"

# Run with the helper, which sets all the required env and captures the full log:
scripts/run_gpu_asan.sh out/asan-gpu/build/tests/gpu/test_gpu --gtest_filter='GpuAlign*.*'
```

### How it is wired into CMake

The sanitizer logic lives in the `if(ENABLE_ASAN)` block of the top-level
[`CMakeLists.txt`](../CMakeLists.txt) and is driven by one cache variable:

```
GPU_ASAN = AUTO | ON | OFF      (default AUTO)
```

When `ENABLE_ASAN=ON` on a GPU build, CMake **auto-detects** whether device ASan
can be supported:

- **Supported** (host compiler is Clang *and* the Clang ASan device runtime is
  present): instruments both the host and device passes of HIP TUs
  (`-fsanitize=address -shared-libsan`), forces `xnack+` onto `gfx942`/`gfx950`,
  adds the ASan runtime to the link rpath, and prints the exact run command.
- **Unsupported** (e.g. a GCC host toolchain): falls back to **host-only** ASan
  with a clear message pointing at the `asan-gpu` preset.

`GPU_ASAN=ON` forces device ASan (warns + falls back if unsupported);
`GPU_ASAN=OFF` keeps it host-only even on a GPU build. CMake also warns if the
instrumented ROCm runtime is missing (ROCm 10: `/opt/rocm/core-asan-<X.Y>`, or
`$ROCM_ASAN_PATH` for a tarball install; ROCm 7: `/opt/rocm/lib/asan`).

### Why device ASan needs a specific environment

1. **The ROCm Clang toolchain** (`amdclang`/`amdclang++`). Mixing GCC's
   `libasan` with Clang's device ASan runtime aborts at startup with
   *"Shadow memory range interleaves with an existing memory mapping"*.
2. **The instrumented ROCm runtime.** Without it the device-side report cannot be
   delivered (*"Hostcall: no handler found for service ID 4"*).
   - **ROCm 10+**: `amdrocm-runtime-asan<X.Y>` from the separate
     `https://stable.repo.amd.com/rocm/core/packages-asan/<distro>/` repository
     (Ubuntu 22.04/24.04, Debian, RHEL 8–10, SLES; gfx942/gfx950 only). It
     installs to `/opt/rocm/core-asan-<X.Y>`, alongside the regular
     `/opt/rocm/core-<X.Y>`, and is large (~5 GB download, ~31 GB installed).
     An ASan tarball (`rocm/core/tarball-asan/`) also works: point
     `ROCM_ASAN_PATH` at its extracted tree.
   - **ROCm 7**: `rocm-asan` → `/opt/rocm/lib/asan/*`, published for Ubuntu
     22.04 only.
3. **XNACK**: build for `gfx942:xnack+` and run with `HSA_XNACK=1`.

ROCm 10 install (Ubuntu shown; see AMD's "Install AMD ROCm with ASAN" guide for
RHEL/SLES repo files):

```bash
. /etc/os-release
sudo tee /etc/apt/sources.list.d/amdrocm-stable-asan.sources << EOF
Types: deb
URIs: https://stable.repo.amd.com/rocm/core/packages-asan/${ID}${VERSION_ID//./}/
Suites: stable
Components: main
Architectures: amd64
Signed-By: /etc/apt/keyrings/amdrocm.gpg
EOF
sudo apt update && sudo apt install amdrocm-runtime-asan10.0
```

(the `amdrocm.gpg` key is the one registered for the regular ROCm repository).
On ROCm 7 / Ubuntu 22.04 use `sudo apt-get install rocm-asan`. The devcontainer
can install the matching runtime at build time:

```bash
--build-arg INSTALL_ROCM_ASAN=true
```

On a ROCm 7 base other than Ubuntu 22.04 the flag is a safe no-op (logs that
device ASan is unavailable and continues host-only).

### Running and reading reports

Use the helper so the environment is always correct and the **full log is always
saved**:

```bash
scripts/run_gpu_asan.sh <binary> [args...]
# -> [run_gpu_asan] logging full output to: /tmp/mm_asan_<ts>_<pid>.log
```

It sets `HSA_XNACK=1`, `LD_LIBRARY_PATH` (instrumented runtime + Clang ASan rtl),
`ASAN_SYMBOLIZER_PATH` (so frames resolve to `file:line:col` rather than
`??:0:0`), and a rich `ASAN_OPTIONS`; the complete report is teed to a log file
whose path is printed.

| Variable | Effect |
|----------|--------|
| `MM_ASAN_LOG=path` | Write the full log to a fixed path |
| `MM_ASAN_KEEP_GOING=1` | Continue past the first error (needs `-fsanitize-recover=address`) |
| `MM_ASAN_SLOW_UNWIND=1` | Use the accurate (slow) malloc unwinder |

A GPU report starts with `on amdgpu device <id>` and lists the offending
wavefront lanes:

```
==1234==ERROR: AddressSanitizer: heap-buffer-overflow on amdgpu device 0 at pc 0x...
WRITE of size 4 in workgroup id (0,0,0)
  #0 0x... in oob(int*, int) at /path/to/file.cpp:3:56
Thread ids and accessed addresses:
00 : 0x...  01 : 0x...  ...
0x... is located 0 bytes after 16-byte region [0x...,0x...)
allocated by thread T0 here:
    #0 ... hsa_amd_memory_pool_allocate ...
```

### Why `-O0` matters

The `asan`/`asan-gpu` presets build at `-O0` (`CMAKE_BUILD_TYPE=Debug`) **on
purpose**. At `-O3`, the AMDGPU optimizer's register reuse can synthesize wild
intermediate addresses whose shadow lookup lands outside any mapped region,
producing **non-deterministic false-positive** device reports with garbage
(billion-scale) workgroup ids. At `-O0` these disappear (a chain DP test that
reported ~1/8 runs at `-O3` is clean 8/8 at `-O0`).

**Rule of thumb:** if a device report has an implausible workgroup id, fires only
intermittently, or moves around between runs, treat it as an optimizer artifact —
reproduce it at `-O0` before believing it.

### Known limitations on AMD GPUs

- **Device ASan needs ROCm 10+ (any supported distro) or ROCm 7 on Ubuntu 22.04**,
  and gfx942/gfx950. Elsewhere use host-only ASan.
- **The heavy 1024-thread chain DP kernels cannot be cleanly instrumented.**
  Fully instrumented, `score_generation_long_map`/`_long_push` fail HSA
  `INVALID_ISA` (ASan inflates VGPR usage past what a 1024-thread block allows).
  They are excluded from device instrumentation via `no_sanitize` (gated on
  `__SANITIZE_ADDRESS__`, zero effect on normal builds) so the suite can load.
- **The full concurrent GPU suite can still fault intermittently** on the chain
  path under device ASan even at `-O0`. Device ASan is reliable for the align
  kernels, lighter kernels, and isolated runs.
- Device ASan does not instrument GPU **private/stack** address spaces, and
  **LDS** accesses are modeled as global memory.

## UndefinedBehaviorSanitizer (UBSan)

UBSan catches undefined behaviour — signed integer overflow, invalid shifts,
misaligned/null pointer use, etc. It is wired **host-only** (the amdgcn device
pass has no UBSan runtime — `-fsanitize=undefined` is silently ignored for
`amdgcn-amd-amdhsa` — so the HIP device pass is excluded via `-Xarch_host`).

```bash
cmake --preset ubsan
cmake --build out/ubsan/build -j"$(nproc)"
```

Useful at runtime: `UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1`. Build at
`-O0` for accurate locations.

> **vptr/function caveat.** This is a mixed-toolchain build (GCC host TUs +
> Clang HIP host pass), and the RTTI-dependent `vptr`/`function` sub-checks emit
> compiler-specific runtime symbols (e.g. `__ubsan_vptr_type_cache`) that the
> *other* linker can't resolve. They are therefore disabled (`-fno-sanitize=vptr`
> on both passes, plus the Clang-only `function` on the HIP pass). All the
> high-value checks — integer overflow, bounds, shift, alignment, null — stay on.

## ThreadSanitizer (TSan)

TSan detects data races and threading bugs in the worker-thread pipeline
(`kt_pipeline` / `kt_for`, the `worker_pipeline` stages, and the GPU-dispatch
accumulator/batch code). The `tsan` preset uses an **all-Clang** (`amdclang`)
toolchain so host and HIP-host objects share one `libtsan` runtime; this lifts
the cpu-only restriction and lets `GPU=AMD` builds instrument the GPU-dispatch
host threading too. The amdgcn device pass has no TSan support and is excluded.

```bash
sudo sysctl -w vm.mmap_rnd_bits=28          # see ASLR note below
cmake --preset tsan
cmake --build out/tsan/build -j"$(nproc)"
TSAN_OPTIONS=suppressions=$PWD/tsan.supp ./out/tsan/build/bin/minimap2 ...
```

> TSan and ASan are mutually exclusive — use separate build directories.

**ASLR.** TSan's fixed shadow layout aborts with `unexpected memory mapping`
when the container's `vm.mmap_rnd_bits` is too high (ASan tolerates it, TSan does
not). Lower it with `sudo sysctl -w vm.mmap_rnd_bits=28`, or run any instrumented
binary under `setarch -R` to disable ASLR per-process.

**Suppressions.** [`tsan.supp`](../tsan.supp) (repo root) suppresses two classes:

- `race:steal_work` — the intentional lock-free work-stealing read in upstream
  klib (`core/src/kthread.c`); the victim-selection read is unsynchronized by
  design, the actual claim is an atomic `__sync_fetch_and_add`. Benign.
- `called_from_lib:libamdhip64.so` / `libhsa-runtime64.so` / `libamd_comgr.so` —
  the ROCm runtime is **not** TSan-instrumented, so TSan cannot see its internal
  mutex/condvar/stream synchronization and reports false races on memory the
  runtime manages on its own threads.

> **GPU TSan caveat.** On a GPU run, a raw (un-suppressed) TSan invocation
> produces a few hundred reports that *list* first-party frames — but those
> frames are only the **allocation** stack of heap blocks the HIP runtime later
> frees/destroys; the *racing instruction* is inside the uninstrumented runtime
> (verified: 0 of the reports attribute the racing access to `libminimap2.so`).
> Because the runtime is opaque to TSan, a GPU TSan build is **blind to any real
> race that flows through HIP data structures** — the trustworthy first-party
> coverage is the CPU portion. For pure first-party race hunting with zero ROCm
> noise, override `GPU=NONE`.

## MemorySanitizer (MSan) — not viable

MSan (uninitialized-read detection) is **not usable** here: GCC has no MSan, and
while Clang does, MSan requires **every** linked TU to be instrumented —
including libc++ and the HIP/ROCm runtime, none of which are. Linking any
uninstrumented library produces a false-positive storm, so MSan is impossible on
a HIP-linked binary without an instrumented libc++/runtime stack.

## LeakSanitizer (LSan) — via ASan

LSan is already bundled into AddressSanitizer. The CPU `asan` preset performs
leak detection; GPU ASan runs disable it (`ASAN_OPTIONS=detect_leaks=0`) only
because the ROCm runtime leaks on shutdown. No separate preset is needed.

## GPU memory checking (planned)

Beyond device ASan, AMD's `rocprofv3` and roc-gdb provide additional device
memory-fault diagnosis. A standard recipe will be added here under AIOSS-5499.

---

# Static analysis

## clang-tidy

clang-tidy runs the Clang static-analysis checks over first-party C/C++ and HIP
translation units. It must match the ROCm AMD clang to parse the HIP device
kernels (the stock clang-tidy v14 cannot even find `hip/hip_runtime.h`):

- **ROCm 10.0** (AMD clang 23): use the bundled `clang-tidy`/`run-clang-tidy` in
  `/opt/rocm/core-<X.Y>/lib/llvm/bin` (`/opt/rocm/llvm/bin` in the ROCm images).
- **ROCm 7.2** (AMD clang 22): use **clang-tidy-22** from the apt.llvm.org
  `llvm-22` repo (installed in the devcontainer).

The commands below use the `-22` names; substitute the ROCm 10 tools there.

The build always exports `compile_commands.json` (`CMAKE_EXPORT_COMPILE_COMMANDS`
is forced ON), and that database includes **every** first-party TU — the `.cu`
device kernels and the `-x hip` host `.cpp` included. So the standard
`run-clang-tidy` covers the whole codebase, GPU code and all, using the repo-root
`.clang-tidy` config by default:

```bash
cmake --preset amd-default                      # generates out/amd-default/build/compile_commands.json
# Whole first-party tree, default .clang-tidy checks:
run-clang-tidy-22 -p out/amd-default/build minimap2/
# Just the GPU sources, one focused check:
run-clang-tidy-22 -p out/amd-default/build -checks='-*,bugprone-implicit-widening-of-multiplication-result' /gpu/
# A single file:
clang-tidy-22 -p out/amd-default/build minimap2/chain/src/gpu/plscore.cu
```

Optionally, `-DMM_ENABLE_CLANG_TIDY=ON` runs clang-tidy **inline during the
build**, but only for host-C++ targets (CMake has no `CMAKE_HIP_CLANG_TIDY`, so
the GPU/HIP TUs are not reached that way — use `run-clang-tidy -p` above for those).
`MM_CLANG_TIDY_CHECKS` overrides the check set for that inline path.

### What `.clang-tidy` enables

The repo-root `.clang-tidy` is a **high-signal bug-finding** allow-list:
`bugprone-*`, `clang-analyzer-*`, `cert-*`, `concurrency-*`, `misc-*`,
`performance-*`, `portability-*` — minus a few individually-noisy checks. The
opinionated style families (`readability-*`, `cppcoreguidelines-*`, `hicpp-*`,
`modernize-*`) are intentionally **off**: they encode C++ idioms that are pure
noise on this mostly-C / HIP codebase. `HeaderFilterRegex` restricts header
diagnostics to **first-party** headers (system/vendored headers stay silent). By
default it does **not** exclude upstream-derived sources or headers — a plain
`run-clang-tidy -p` / inline build analyzes the whole first-party tree, upstream
included. The fork-only exclusion lives in the script below.

### Fork-only runs — `scripts/run_static_analysis.sh`

To analyze **fork code only**, use the script — it applies the upstream exclusion
at the runner (a negative-lookahead file regex for upstream `.c` sources plus
`-exclude-header-filter` for upstream headers) and always excludes
`external/`+`_deps/`. The heavily-rewritten upstream files (`map.c` ~33 %,
`main.c` ~42 %, `ksw2_dispatch.c` ~55 % of upstream lines retained) are
intentionally **kept in** so their fork code is analyzed.

```bash
./scripts/run_static_analysis.sh                       # clang-tidy + cppcheck, fork-only
./scripts/run_static_analysis.sh --tool clang-tidy     # just clang-tidy
./scripts/run_static_analysis.sh --include-upstream    # full first-party tree
```

The clang-tidy portion is equivalent to:

```bash
UP='align|bseq|esterr|example|format|hit|index|kalloc|ksw2_extd2_sse|ksw2_exts2_sse|ksw2_extz2_sse|ksw2_ll_sse|kthread|lchain|misc|options|pe|sdust|seed|sketch|splitidx'
run-clang-tidy-22 -p out/amd-default/build \
    -exclude-header-filter '/(bseq|cmappy|emmintrin|kalloc|kdq|ketopt|khash|krmq|kseq|ksort|ksw2|kthread|kvec|minimap|mmpriv|sdust)\.h$' \
    "^(?!.*/(external|_deps)/)(?!.*/($UP)\.(c|cc|cpp)\$).*\.(c|cc|cpp|cu)\$"
```

(Run `set +H` first if your shell does history expansion on the `!`.)

## Compiler warnings

`-DMM_ENABLE_WARNINGS=ON` turns on `-Wall -Wextra` plus, on an all-Clang
toolchain, the narrowing/overflow set (`-Wshorten-64-to-32`,
`-Wimplicit-int-conversion`, `-Wfloat-conversion`) — the class of bug behind the
GA-4 32-bit index overflow into a >2 GB device buffer. Warnings only, never
errors.

## cppcheck

[cppcheck](https://cppcheck.sourceforge.io/) is a pattern/data-flow analyzer
that **complements** clang-tidy — it has checks the Clang tooling lacks. It
found the upstream `incorrectCharBooleanError` in `mm_idx_spsc_read2`
(`*q == '+' ? 1 : '-' ? -1 : 0` — the bare `'-'` is a constant always-true
condition) that clang-tidy, `gcc -Wall -Wextra`, and `clang -Weverything` all
miss, plus a real fork bug (`map.c` uninitialized `kernel_batch.km`).

**Scope: host C/C++ only.** Driven by `--project`, cppcheck checks the `.c`/`.cpp`
TUs and skips the `.cu` files (it does not parse HIP). The GPU device kernels
stay covered by **clang-tidy-22** (above); the two tools together cover the whole
codebase.

cppcheck is installed in the devcontainer (`cppcheck`, apt). Point it at the same
`compile_commands.json` clang-tidy uses so it inherits the project include paths
and defines (without them it silently skips functions it cannot parse and misses
bugs):

```bash
cmake --preset amd-default                      # generates compile_commands.json
cppcheck --project=out/amd-default/build/compile_commands.json \
    --enable=warning,portability -j"$(nproc)" --quiet \
    --template='{file}:{line}: {severity}: {id}: {message}'
```

`--enable=warning,portability` is the high-signal, bug-finding set (the same
spirit as the `.clang-tidy` allow-list); `style`/`performance` are left off as
noise. Diagnostics that surface inside vendored headers (`external/`, the
`_deps/` FetchContent trees) are reported against those paths and filtered out
below.

### Build-integrated (`-DMM_ENABLE_CPPCHECK=ON`)

Like clang-tidy, cppcheck can run **inline during the build** — CMake invokes it
per TU with that TU's exact compile flags (via `CMAKE_C_CPPCHECK` /
`CMAKE_CXX_CPPCHECK`), so includes/defines are always correct. Both C and C++ are
wired (minimap2 is mostly C); the `.cu` HIP TUs are a different language and are
not reached (use clang-tidy for those). Default OFF so normal builds are
unaffected:

```bash
cmake --preset amd-default -DMM_ENABLE_CPPCHECK=ON
cmake --build out/amd-default/build -j"$(nproc)"   # cppcheck warnings print inline
```

The inline path checks the **whole first-party repo** — upstream-derived sources
**included** — and excludes only vendored code: a CMake post-pass
(`mm_exclude_vendored_from_inline_analyzers`) clears the analyzer properties on
every `external/` submodule and FetchContent `_deps/` target, so they are not
scanned at all (not merely suppressed). The same exclusion applies to the
view that also drops the upstream-derived `.c` sources, use
[`scripts/run_static_analysis.sh`](../scripts/run_static_analysis.sh) (see
clang-tidy § *Fork-only runs* above).

### Fork-only runs — `scripts/run_static_analysis.sh`

The same script runs cppcheck fork-only. cppcheck 2.7's `-i`/`--file-filter` are
**not honored reliably with `--project`**, so it restricts to fork code by
**post-filtering the output** (drop vendored + non-module lines, then the
upstream-derived basenames):

```bash
./scripts/run_static_analysis.sh --tool cppcheck
```

which is equivalent to:

```bash
UP='align|bseq|esterr|example|format|hit|index|kalloc|ksw2_extd2_sse|ksw2_exts2_sse|ksw2_extz2_sse|ksw2_ll_sse|kthread|lchain|misc|options|pe|sdust|seed|sketch|splitidx'
cppcheck --project=out/amd-default/build/compile_commands.json \
    --enable=warning,portability -j"$(nproc)" --quiet \
    --template='{file}:{line}: {severity}: {id}: {message}' 2>&1 \
  | grep -E '^(minimap2|cli|tests|tools)/' | grep -vE "/($UP)\.(c|cc|cpp):" | sort -u
```

The leading `grep -E '^(minimap2|cli|tests|tools)/'` keeps first-party
diagnostics (dropping the vendored `external/` + `_deps/` paths); the second
`grep` drops the original minimap2-derived `.c` sources. (Run `set +H` first if
your shell does history expansion on the `!`.)

## Runtime hardening (`-DMM_ENABLE_HARDENING=ON`)

Hardening turns on the standard GCC/Clang exploit-mitigation set so that
out-of-bounds writes, stack smashes, and integer/buffer mistakes fault loudly
instead of corrupting memory silently. It is **on by default for the
`amd-default` preset** (the everyday dev/CI build) and **off for the release and
profiling presets**, where the small runtime cost is not wanted — they inherit
the `default` configure preset, which leaves the option `OFF`.

Flags applied (host C/C++ only):

| Flag | Protects against |
|------|------------------|
| `-fstack-protector-strong` | stack-buffer overflows (canary) |
| `-D_FORTIFY_SOURCE=3` | overflows in `mem*`/`str*`/`sprintf` (skipped in `Debug` — it needs optimization) |
| `-D_GLIBCXX_ASSERTIONS` | libstdc++ container/iterator precondition checks |
| `-fstack-clash-protection` | large-allocation stack/heap clash |
| `-fcf-protection` | ROP/JOP via forward/backward-edge CFI |

The last two are added only if `check_cxx_compiler_flag` confirms the toolchain
accepts them. `-fstack-protector-strong` is also passed to the linker.

**Host-only by design — the amdgcn device pass is excluded.** Every flag above is
a CPU/glibc/libstdc++ runtime mitigation with no GPU counterpart, and one of them
(`-fcf-protection`) is a hard error on the device target
(`option 'cf-protection=return' cannot be specified on this target`). Verified
against hipcc 7.2 / gfx942: the other four compile but are inert (e.g. no
`__stack_chk` guard is emitted into the device ISA). So, mirroring the UBSan
scoping, the build hands the flags to:

- **pure C/C++ TUs** directly — `$<$<NOT:$<COMPILE_LANGUAGE:HIP>>:flag>`;
- **HIP TUs** (incl. the GPU-host `.cpp`) only on their host sub-compilation —
  `-Xarch_host flag` — leaving the device pass untouched.

GPU **device**-code safety is covered separately by the device AddressSanitizer
(`asan-gpu` preset) and by clang-tidy on the `.cu` files.

```bash
cmake --preset amd-default                       # hardening ON (see "Hardening enabled" STATUS line)
cmake --preset release                           # hardening OFF
cmake --build out/amd-default/build -DMM_ENABLE_HARDENING=OFF   # opt out explicitly
```

## include-what-you-use (IWYU)

[include-what-you-use](https://include-what-you-use.org/) checks that every
translation unit `#include`s exactly the headers it uses (no more, no less) and
suggests forward declarations where a full definition is not needed. It is an
**include-hygiene advisor**, not a bug-finder, so it is opt-in rather than part
of the default `all` run.

**Version coupling.** IWYU links against a specific Clang/libclang and misparses
TUs compiled by a different Clang. The devcontainer therefore builds IWYU from
the upstream `clang_22` branch against the same llvm-22 used elsewhere (the
distro `iwyu` package is built against an older Clang and is *not* used). The
build keeps the runtime `libLLVM.so.22.1` / `libclang-cpp.so.22.1` and purges
the `-dev` packages afterwards (see [`.devcontainer/Dockerfile`](../.devcontainer/Dockerfile)).

**Opt-in image build.** Building IWYU from source pulls ~1 GB of llvm-22 `-dev`
packages and compiles the tool, so it is **off by default**. Enable it when
(re)building the devcontainer image:

```bash
docker build --build-arg INSTALL_IWYU=true -f .devcontainer/Dockerfile .
```

If IWYU is not installed, `run_static_analysis.sh --tool iwyu` exits with a clear
"not found on PATH" error.

**Scope: first-party host C/C++ *and* HIP.** Run it fork-only via the
static-analysis script:

```bash
./scripts/run_static_analysis.sh --tool iwyu                      # fork-only
./scripts/run_static_analysis.sh --tool iwyu --include-upstream   # whole first-party tree
```

The runner builds the file list from `compile_commands.json` (vendored
`external/`/`_deps/` excluded, and in fork-only mode the upstream-derived
basenames, the same way as cppcheck/clang-tidy) and passes a **HIP mapping
file**, [`scripts/iwyu/hip.imp`](../scripts/iwyu/hip.imp), via
`-Xiwyu --mapping_file=`. That mapping collapses the private clang/HIP impl
headers (`<__clang_hip_runtime_wrapper.h>`, `<hip/amd_detail/...>`,
`<hip/hip_runtime_api.h>`, …) onto the public `<hip/hip_runtime.h>` umbrella, so
the `.cu` and HIP-language `.cpp` TUs get advice that compiles (without it IWYU
tells the GPU files to include private headers — worse than no advice). It also
passes `-w` so the analysis build's narrowing warnings (`-Wshorten-64-to-32`, …)
do not leak into the IWYU output.

IWYU only **reports**; it does not edit files. The advice is a mix of genuine
dead includes (e.g. `plmem.cu` carrying unused `plrange.cuh`/`plscore.cuh`) and
*false positives* — notably "remove" suggestions for **macro-only** headers
(`map.c`'s `khash.h`/`kvec.h`, the GPU files' `<hip/hip_runtime.h>`) which IWYU
misjudges because it under-counts macro usage, and umbrella headers other TUs
depend on transitively (`core_ctx.h`'s `mm_log.h`). **Review every change** —
do not bulk-apply. To apply a vetted subset, feed the output through the bundled
`fix_includes.py`:

```bash
./scripts/run_static_analysis.sh --tool iwyu 2>&1 | fix_includes.py --nosafe_headers
```

## scan-build (Clang static analyzer)

The Clang static analyzer is a **path-sensitive** engine (it walks feasible
execution paths to find null derefs, leaks, use-after-free, uninitialised reads,
bad API use, …). Its checks are the `clang-analyzer-*` family, which **already
run inline** through the `.clang-tidy` allow-list — so the analyzer's findings
are covered by `--tool clang-tidy`. `scan-build` adds, on top of that, a browsable
**HTML report** and a few **opt-in alpha/security checkers** not enabled by
clang-tidy.

**Scope: host C/C++ only.** Run it fork-only via the static-analysis script:

```bash
./scripts/run_static_analysis.sh --tool scan-build                      # fork-only
./scripts/run_static_analysis.sh --tool scan-build --include-upstream   # whole tree
```

The runner builds a pure-host-C/C++ compile DB from `compile_commands.json` —
dropping vendored trees, the `.cu` files, and the **HIP-language `.cpp`** TUs
(the analyzer is host clang and cannot consume `hipcc`/`--offload-arch`
commands), plus the upstream-derived basenames in fork-only mode. It runs
`analyze-build` (the `compile_commands.json`-driven driver from
`clang-tools-22`, version-matched to clang-22) with the on-by-default checkers
plus a curated set (`optin.portability.UnixAPI`, `alpha.security.ArrayBoundV2`,
`alpha.unix.cstring.OutOfBounds`, `alpha.core.CastSize`). When there are
findings, an HTML report is written under `<build-dir>/scan-build-report/`
(browse with `scan-view <subdir>`); when there are none the empty report dir is
removed.

As of this writing the host C/C++ tree is **clean** under both the default and
the curated checker sets (a null-deref positive-control confirms the analyzer is
engaging). Cross-translation-unit (CTU) analysis and a tuned suppressions
workflow may be added later under AIOSS-5499.

---

# Code coverage

Coverage is adjacent to analysis and shares the `-O0` instrumented-build idea.
See [`scripts/coverage.sh`](../scripts/coverage.sh) (`--compiler clang` includes
GPU host-side code; `--compiler gcc` is CPU-only).

# See also

- [`scripts/run_gpu_asan.sh`](../scripts/run_gpu_asan.sh) — the device-ASan runner
- [`tsan.supp`](../tsan.supp) — ThreadSanitizer suppressions (benign klib race + uninstrumented ROCm runtime)
- [`CMakeLists.txt`](../CMakeLists.txt) — the `ENABLE_ASAN` / `GPU_ASAN` / `ENABLE_UBSAN` / `ENABLE_TSAN` / `MM_ENABLE_CLANG_TIDY` / `MM_ENABLE_HARDENING` logic
- ROCm [Using the AddressSanitizer on a GPU](https://rocm.docs.amd.com/projects/llvm-project/en/latest/conceptual/using-gpu-sanitizer.html)
