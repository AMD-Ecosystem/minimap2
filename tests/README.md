# minimap2 Unit Tests

Unit tests for minimap2 using Google Test (gtest). Covers the CPU mapping pipeline (seed, chain, align) and GPU chaining/alignment.

## Directory Structure

```
tests/
├── README.md                        # This file
├── CMakeLists.txt                   # Top-level test config (includes core/, cli/ and gpu/)
├── core/                            # CPU tests (test_core binary)
│   ├── CMakeLists.txt
│   ├── test_kalloc.cpp              # Memory pool allocator tests
│   ├── test_map.cpp                 # Full pipeline (mm_map) tests
│   ├── test_map_seed.cpp            # Seeding (mm_map_seed) tests
│   ├── test_map_chain.cpp           # Chaining (mm_map_chain) tests
│   ├── test_map_align.cpp           # Alignment (mm_map_align) tests
│   ├── test_core_units.cpp          # Function-level tests (options, index, hits, sdust, read input, dumps)
│   ├── test_aln_invariants.cpp/.h   # Alignments rechecked from query, reference and CIGAR
│   ├── test_ksw_reference.cpp/.h    # SSE KSW2 kernels vs a textbook DP
│   ├── test_chain_reference.cpp/.h  # mg_lchain_dp vs a brute-force chaining DP
│   ├── test_sketch_reference.cpp    # mm_sketch vs a brute-force minimizer definition
│   ├── test_sam_hdr.cpp             # SAM header and --sam-hit-only output
│   ├── test_sr_regression.cpp       # sr preset chaining regression
│   ├── test_fixtures.h              # Shared test fixtures (MapParamTestFixture, etc.)
│   ├── test_helpers.h               # Pipeline runner helpers (runSeedPipeline, etc.)
│   ├── test_map_common.h            # Aggregation header (includes fixtures + helpers)
│   ├── test_data.h                  # Test data aggregation
│   ├── test_data_types.h            # MappingTestData type definitions
│   ├── test_data_loader.cpp/.h      # JSON test data loader
│   └── test_json_loader.cpp         # Loader/registry validation tests
├── cli/                             # End-to-end tests that run the minimap2 binary
│   ├── CMakeLists.txt               # Registers one CTest (cli.<case>) per case
│   ├── cli_cases.py                 # Case definitions and output checks
│   └── upstream/                    # Expected output of upstream minimap2 (manifest.json + *.out.gz)
└── gpu/                             # GPU tests (test_gpu binary, AMD/HIP only)
    ├── CMakeLists.txt
    ├── test_gpu_main.cpp            # Custom main() with GpuEnvironment registration
    ├── test_gpu_common.h            # GPU fixtures, helpers, GpuEnvironment
    ├── test_gpu_config.json         # GPU chaining config used by the tests
    ├── test_gpu_chain.cpp           # GPU chaining tests
    ├── test_gpu_align.cpp           # GPU alignment tests
    ├── test_gpu_combined.cpp        # --gpu-chain and --gpu-align together
    ├── test_gpu_chain_context.cpp   # mm_gpu_chain_ctx_t API
    ├── test_gpu_align_context.cpp   # mm_gpu_align_ctx_t pool queries
    ├── test_gpu_mapctx_concurrency.cpp # Mapping contexts created concurrently
    ├── test_gpu_ksw2_parity.cpp     # GPU KSW2 kernels vs the SSE kernels
    ├── test_gpu_aln_invariants.cpp  # Alignment invariants on GPU-aligned output
    └── test_gpu_chain_reference.cpp # GPU chaining vs the brute-force chaining DP

test_suite/                          # Test data (JSON + FASTA)
├── original/                        # MT-human vs MT-orang reference data
│   └── expected/*.json
├── small/                           # Small synthetic datasets
│   └── expected/*.json
├── medium/                          # Medium datasets
│   └── expected/*.json
└── skip-large/                      # Large datasets (skipped by default)
    └── expected/*.json
```

## Test Architecture

Tests follow a dual-pattern architecture:

| Pattern | Style | Scope | Purpose |
|---------|-------|-------|---------|
| **Parameterized** | `TEST_P` | All datasets | Exact-match verification against CPU baselines |
| **Behavioral** | `TEST_F` | Single representative dataset | Structure, determinism, and invariant checks |

### Core Tests (test_core)

| Test File | Parameterized Tests | Behavioral Tests |
|-----------|-------------------|------------------|
| `test_kalloc.cpp` | — | Memory pool init, alloc, realloc, calloc |
| `test_map_seed.cpp` | `LoadTestData`, `MapRealSequence` | Determinism, edge cases, flag effects, occupancy |
| `test_map_chain.cpp` | `ChainPropertiesAndValidation` | Determinism, mode variants, constraints |
| `test_map_align.cpp` | `VerifyCpuOutput` | Determinism, quality metrics, flag variants |
| `test_map.cpp` | `VerifyCpuOutput` | Mode tests, secondary alignments, MAPQ |

### GPU Tests (test_gpu)

| Test File | Parameterized Tests | Behavioral Tests |
|-----------|-------------------|------------------|
| `test_gpu_chain.cpp` | `GpuChainFromConstantAnchors`, `VerifyAllChainsVsCpuBaseline` | Determinism, structure/ordering |
| `test_gpu_align.cpp` | `VerifyAllAlignmentsVsCpuBaseline`, `VerifyGpuChainCpuAlignVsBaseline`, `VerifyFullGpuPipelineVsCpuBaseline` | Determinism, quality metrics, flag variants |

### Pipeline Combinations Tested

| Test | Seed | Chain | Align |
|------|------|-------|-------|
| Core `VerifyCpuOutput` | CPU | CPU | CPU |
| `VerifyAllChainsVsCpuBaseline` | CPU | **GPU** | — |
| `VerifyAllAlignmentsVsCpuBaseline` | CPU | CPU | **GPU** |
| `VerifyGpuChainCpuAlignVsBaseline` | CPU | **GPU** | CPU |
| `VerifyFullGpuPipelineVsCpuBaseline` | CPU | **GPU** | **GPU** |

### Reference and Invariant Tests

These tests do not use baselines generated by this repository, so they also catch errors that such baselines would have absorbed.

| Test File | Checked against |
|-----------|-----------------|
| `test_aln_invariants.cpp`, `test_gpu_aln_invariants.cpp` | Each alignment's coordinates, CIGAR and scores recomputed from the query and reference sequences |
| `test_ksw_reference.cpp`, `test_gpu_ksw2_parity.cpp` | A textbook dual-affine DP (SSE kernels); the SSE kernels field by field (GPU kernels) |
| `test_chain_reference.cpp`, `test_gpu_chain_reference.cpp` | A brute-force chaining DP without minimap2's search heuristics |
| `test_sketch_reference.cpp` | A brute-force (w,k)-minimizer definition |
| `test_core_units.cpp` | Direct calls to library entry points: option validation, index annotations and dump/load, hit splitting, sdust, read input, intermediate dumps |

### CLI Tests (cli.*)

`tests/cli/cli_cases.py` runs the built `minimap2` binary with one option set per case (presets, SAM/PAF tags, paired-end, splice/junction files, index dump/reload, multi-part and `--split-prefix` indexes, intermediate dumps, error paths, GPU modes) and checks output structure and behavior. Inputs are the files in `test/` plus reads simulated deterministically from `test/MT-human.fa`. `gpu_*` cases exit 77 (skipped) on builds without GPU support or without `/dev/kfd`.

```bash
ctest --test-dir out/amd-default/build -L cli --output-on-failure
python3 tests/cli/cli_cases.py --list
python3 tests/cli/cli_cases.py --mm2 out/amd-default/build/bin/minimap2 --src . --workdir /tmp/cli --case sam_all_tags --gpu
```

Two cases, `upstream_cpu_output_identical` and `gpu_exact_output_matches_upstream`, require output byte-for-byte identical to upstream minimap2 for every command in `tests/cli/upstream/manifest.json`. Regenerate the expected files with `scripts/generate_upstream_expected.py`.

The CLI tests need Python 3.7 or newer. CMake records the interpreter it finds at configure time, so on SLES 15 (system `python3` is 3.6) install `python311` before configuring.

## Test Data

All test data is defined in JSON files under `test_suite/*/expected/`. Each JSON file references FASTA files and contains expected seeds, chains, and alignments generated by the CPU pipeline.

### Adding New Test Data

1. Place reference/query FASTA files in the appropriate `test_suite/` subdirectory.
2. Run `scripts/generate_test_data.py` to produce a JSON file with expected outputs.
3. No C++ changes needed — parameterized tests auto-discover all JSON files.

### Generating Test Data

```bash
# Generate test data for a single pair
python3 scripts/generate_test_data.py \
    --ref test_suite/original/MT-human.fa \
    --query test_suite/original/MT-orang.fa \
    --output test_suite/original/expected/MT_human_vs_orang.json

# Generate all test data using presets
./scripts/generate_all_test_data.sh
```

## Building and Running Tests

### Prerequisites

- CMake 3.18+
- C++17 compiler. The tests must also build with GCC 7 (SLES 15), which has no `<filesystem>`
- Python 3.7+ for the CLI tests
- Google Test (the `external/googletest` submodule)
- GPU tests additionally require: AMD GPU with ROCm/HIP

### Quick Start

```bash
# CPU-only build
cmake --preset test-cpu
cmake --build --preset test-cpu -j$(nproc)
ctest --test-dir out/test-cpu/build --output-on-failure

# GPU build (AMD)
cmake --preset amd-default
cmake --build --preset amd-default -j$(nproc)
ctest --test-dir out/amd-default/build -j$(nproc) --output-on-failure
```

### Running Tests in Parallel

Core tests run in parallel via `ctest -j`. GPU tests are registered as a single CTest entry (to avoid repeating the expensive ~9.5s GPU initialization per test) with a `RESOURCE_LOCK` to prevent concurrent GPU access.

```bash
# Run all tests: core in parallel, GPU serialized automatically
ctest --test-dir out/amd-default/build -j$(nproc) --output-on-failure

# Output results to a log file
ctest --test-dir out/amd-default/build -j$(nproc) --output-on-failure \
    --output-log ctest_output.txt
```

### Running Specific Tests

```bash
# Run tests matching a pattern (ctest)
ctest --test-dir out/amd-default/build -R "Kalloc" --output-on-failure

# Run specific test directly with gtest filter
./out/amd-default/build/tests/core/test_core --gtest_filter="KallocTest.*"

# Run parameterized tests for a specific dataset
./out/amd-default/build/tests/core/test_core --gtest_filter="*MT_human_vs_orang*"

# Run GPU tests directly
./out/amd-default/build/tests/gpu/test_gpu --gtest_filter="*GpuChain*"

# List all available tests
./out/amd-default/build/tests/core/test_core --gtest_list_tests
./out/amd-default/build/tests/gpu/test_gpu --gtest_list_tests
```

### Available Test Presets

| Preset           | Description                        | GPU Support |
|------------------|------------------------------------|-------------|
| `test-cpu`       | CPU build with tests               | No          |
| `amd-default`    | AMD GPU build with tests           | Yes         |
| `coverage`       | GCC/gcov coverage with tests       | Yes         |
| `coverage-clang` | Clang/llvm-cov coverage with tests | Yes         |

## Code Coverage

### Generating Coverage Reports

Use the automated coverage script:

```bash
# Clang/llvm-cov coverage (default, includes host-side GPU code)
./scripts/coverage.sh
./scripts/coverage.sh --clean              # Clean rebuild

# GCC/gcov coverage (CPU-only)
./scripts/coverage.sh --compiler gcc
./scripts/coverage.sh --compiler gcc --clean

# Generate specific format only
./scripts/coverage.sh --format html
./scripts/coverage.sh --format xml --compiler clang

# View help
./scripts/coverage.sh --help
```

The script will:
1. Build minimap2 with coverage instrumentation (GCC or Clang)
2. Run all unit tests
3. Capture coverage data
4. Generate reports: HTML, XML (Cobertura), JSON, Markdown

Generated code (`*/generated/*`) and the vendored klib headers (`khash.h`, `kdq.h`, `krmq.h`, `kseq.h`, `ksort.h`, `kvec.h`, `ketopt.h`) are excluded from the totals, along with `external/` and the tests themselves.

### Coverage Output

**GCC/gcov** (in `out/coverage/build/coverage/`):
- `html/index.html` - Interactive HTML report
- `coverage.xml` - Cobertura XML for CI/CD
- `coverage.json` - gcovr JSON format
- `coverage.md` - Markdown summary

**Clang/llvm-cov** (in `out/coverage-clang/build/coverage/`):
- `html/index.html` - Interactive HTML report
- `coverage.xml` - Cobertura XML for CI/CD
- `coverage.json` - Native llvm-cov JSON format
- `coverage.md` - Markdown summary
- `coverage.lcov` - LCOV tracefile (intermediate)

### Manual Coverage Generation (GCC)

If you prefer manual steps with GCC/gcov:

```bash
# 1. Configure with coverage
cmake --preset coverage

# 2. Build with coverage flags
cmake --build --preset coverage -j$(nproc)

# 3. Run tests to generate .gcda files
ctest --test-dir out/coverage/build --output-on-failure

# 4. Capture baseline coverage (all instrumented files)
cd out/coverage/build
lcov --capture --initial --directory . --output-file coverage_base.info \
     --rc branch_coverage=1 --ignore-errors mismatch,source

# 5. Capture test execution coverage
lcov --capture --directory . --output-file coverage_test.info \
     --rc branch_coverage=1 --ignore-errors mismatch,source

# 6. Combine baseline and test coverage
lcov -a coverage_base.info -a coverage_test.info -o coverage.info \
     --rc branch_coverage=1 --ignore-errors mismatch

# 7. Filter out external dependencies
lcov --remove coverage.info '/usr/*' '*/tests/*' '*/cJSON/*' \
     '*/_deps/*' '*/googletest/*' \
     --output-file coverage_filtered.info --rc branch_coverage=1

# 8. Generate HTML report
genhtml coverage_filtered.info --output-directory coverage_html \
        --rc branch_coverage=1 --title "minimap2 Code Coverage" --legend
```

### Understanding Coverage Metrics

The coverage report provides three metrics:

- **Line Coverage**: Percentage of executable lines that were executed
- **Function Coverage**: Percentage of functions that were called
- **Branch Coverage**: Percentage of conditional branches that were taken

**Example Output:**
```
Summary:
  lines......: 1.3% (65 of 4932 lines)
  functions..: 2.6% (7 of 271 functions)
  branches...: 0.7% (32 of 4830 branches)
```

### Coverage Best Practices

1. **Filtered Results**: External dependencies (googletest, system headers, cJSON) are excluded
2. **Branch Coverage**: Enabled for both GCC and Clang to test conditional logic
3. **Incremental Builds**: Regenerate reports quickly with `--skip-build` flag
4. **CI Integration**: Use `--format xml` for Cobertura XML compatible with most CI systems
5. **Compiler Choice**: Clang/llvm-cov provides more detailed region coverage metrics

## Writing New Tests

### Test File Template

Create a new test file in `tests/core/`:

```cpp
#include <gtest/gtest.h>

extern "C" {
#include "minimap.h"
#include "your_module.h"
}

// Test fixture for your module
class YourModuleTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Setup code here
    }
    
    void TearDown() override {
        // Cleanup code here
    }
};

TEST_F(YourModuleTest, TestName) {
    // Your test code here
    EXPECT_EQ(expected, actual);
}
```

### Adding Tests to Build

1. Create your test file: `tests/core/test_yourmodule.cpp`
2. Add it to `tests/core/CMakeLists.txt`:

```cmake
add_executable(test_core
    test_kalloc.cpp
    test_map_seed.cpp
    test_map_chain.cpp
    test_map_align.cpp
    test_yourmodule.cpp  # Add your test here
)
```

3. Rebuild and run tests

### Test Naming Conventions

- **Test Files**: `test_<module>.cpp`
- **Test Fixtures**: `<Module>Test`
- **Test Cases**: Descriptive names using PascalCase (e.g., `SimpleAllocation`, `EdgeCaseHandling`)

### Common Test Assertions

```cpp
// Equality
EXPECT_EQ(expected, actual);    // Non-fatal
ASSERT_EQ(expected, actual);    // Fatal

// Boolean
EXPECT_TRUE(condition);
EXPECT_FALSE(condition);

// Null checks
EXPECT_NE(ptr, nullptr);
EXPECT_EQ(ptr, nullptr);

// Floating point comparison
EXPECT_DOUBLE_EQ(expected, actual);
EXPECT_NEAR(expected, actual, tolerance);

// String comparison
EXPECT_STREQ("expected", actual);
```

## Current Test Coverage

### Tested Modules

| Module | Source | Tests | Status |
|--------|--------|-------|--------|
| kalloc | core/src/kalloc.c | Init, alloc, realloc, calloc, aligned | ✅ |
| mm_map_seed | seed/src/seed_map.c | Parameterized + behavioral | ✅ |
| mm_map_chain | chain/src/chain_map.c | Parameterized + behavioral | ✅ |
| mm_map_align | align/src/align.c | Parameterized + behavioral | ✅ |
| mm_map (full) | src/map.c | Parameterized + behavioral | ✅ |
| GPU chain | chain/src/gpu/plchain.cu | Parameterized + behavioral | ✅ |
| GPU align | align/src/gpu/* | Parameterized + behavioral | ✅ |
| KSW2 kernels | align/src/ksw2_*.c, align/src/gpu/* | Textbook DP reference, GPU vs SSE parity | ✅ |
| Chaining DP | chain/src/lchain.c, chain/src/gpu/* | Brute-force DP reference | ✅ |
| sketch | seed/src/sketch.c | Brute-force minimizer reference | ✅ |
| options, index, hit, sdust, bseq | core/src, align/src, seed/src | Function-level tests (`test_core_units.cpp`) | ✅ |
| format, pe, splitidx, main | src/, align/src/pe.c | CLI cases, upstream byte-identity | ✅ |

### Validation Constraints

| Stage | Validation | Description |
|-------|------------|-------------|
| Seed | Anchor bounds | q_pos < query_len, q_span > 0 |
| Seed | Value matching | x, y values match expected |
| Chain | Colinearity | Anchors sorted by query position within chains |
| Chain | Structure | Chain score and length extraction |
| Align | Coordinates | qs, qe, rs, re within valid bounds |
| Align | Reference bounds | rid < n_seq, re <= ref_len |
| Align | CIGAR validity | All operations valid, lengths > 0 |
| Align | Span ratio | Query/ref span within 10x |
| Map | Secondary alignments | Valid coordinates, scores, reference IDs |
| Map | MAPQ range | 0 <= mapq <= 60 |
| GPU Chain | Baseline match | GPU chain output matches CPU chain output |
| GPU Chain | Determinism | Repeated runs produce identical results |
| GPU Align | Baseline match | GPU align output matches CPU align output |
| GPU Align | Determinism | Repeated runs produce identical results |
| GPU Pipeline | Isolation | GPU chain + CPU align vs full GPU pipeline |

### Known Issues

Current GPU/CPU output differences and upstream quirks the tests work around are listed under Known Issues in [AGENTS.md](../AGENTS.md). The default `--gpu-chain` is not bit-exact with the CPU on a small fraction of reads; the CLI case `gpu_chain_push_divergence_is_bounded` bounds that difference.

### Per-Module Coverage

All first-party source files are reached by the tests above. Run `./scripts/coverage.sh` for current per-file numbers.

## Continuous Integration

Tests can be integrated into CI pipelines:

```bash
# Run tests and fail on any error
cmake --preset coverage
cmake --build --preset coverage -j$(nproc)
ctest --test-dir out/coverage/build --output-on-failure
if [ $? -ne 0 ]; then
    echo "Tests failed!"
    exit 1
fi
```

## Debugging Tests

### Run Specific Tests

```bash
# Run a specific test by name
ctest --test-dir out/coverage/build -R KallocTest.SimpleAllocation -V

# Run tests matching a pattern
ctest --test-dir out/coverage/build -R Kalloc -V
```

### Run with Valgrind

```bash
# Check for memory leaks
ctest --test-dir out/coverage/build -T memcheck
```

### Run with GDB

```bash
# Debug a failing test
gdb out/coverage/build/tests/core/test_core
(gdb) run --gtest_filter=KallocTest.SimpleAllocation
```

## Resources

- [Google Test Documentation](https://google.github.io/googletest/)
- [CMake CTest Documentation](https://cmake.org/cmake/help/latest/manual/ctest.1.html)
- [LCOV Documentation](http://ltp.sourceforge.net/coverage/lcov.php)
- [minimap2 Paper](https://doi.org/10.1093/bioinformatics/bty191)

## Contributing

When adding new features:

1. Write unit tests for new functionality
2. Ensure existing tests still pass
3. Run coverage report to verify test coverage
4. Update this README if adding new test modules

Target coverage goals:
- **Critical paths**: 90%+ coverage
- **Core functionality**: 80%+ coverage
- **Utility functions**: 70%+ coverage
