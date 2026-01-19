# minimap2 Unit Tests

This directory contains unit tests for minimap2 using the Google Test (gtest) framework.

## Directory Structure

```
tests/
├── README.md          # This file
├── CMakeLists.txt     # Test configuration
├── core/              # Core functionality tests
│   ├── CMakeLists.txt
│   ├── test_kalloc.cpp              # Tests for memory pool allocator
│   ├── test_map_seed.cpp            # Tests for mm_map_seed (seeding)
│   ├── test_map_chain.cpp           # Tests for mm_map_chain (chaining)
│   ├── test_map_align.cpp           # Tests for mm_map_align (alignment)
│   ├── test_map_common.h            # Common test fixtures and helpers
│   ├── test_data.h                  # Test data aggregation
│   ├── test_data_types.h            # Test data type definitions
│   ├── test_data_loader.cpp         # JSON test data loader implementation
│   ├── test_data_loader.h           # JSON test data loader interface
│   ├── test_json_loader.cpp         # Loader/registry tests
│   └── test_data/                   # (legacy, not used)
└── gpu/               # GPU-specific tests

test_suite/
├── original/                        # All reference/query FASTA files
│   ├── MT-human.fa
│   ├── MT-orang.fa
│   └── expected/
│       └── mt_human_orang.json      # Test data config (points to FASTA files)
```

## Test Data Workflow

- All test data is now defined in JSON files under `test_suite/*/expected/`.
- Each JSON file describes a test case and references FASTA files in `test_suite/original/`.
- No C++ header editing is needed to add new test data.
- Parameterized tests automatically discover and run against all JSONs.

### Adding New Test Data

1. Add new reference/query FASTA files to `test_suite/original/`.
2. Add a new JSON file to `test_suite/original/expected/` describing the test case and pointing to the FASTA files.
3. No code changes are needed; tests will automatically discover and run against all JSONs.

### Custom Test Data Directory

To override the default test data location, set the `TEST_DATA_DIR` environment variable:

```bash
export TEST_DATA_DIR=/path/to/your/test_suite
```

## Building and Running Tests

### Prerequisites

- CMake 3.18 or higher
- C++11 compatible compiler
- Google Test (automatically fetched by CMake)

### Quick Start

```bash
# Build and run tests (CPU)
cmake --preset test-cpu
cmake --build --preset test-cpu -j$(nproc)
ctest --test-dir out/test-cpu/build --output-on-failure

# Alternative: Use coverage preset (with coverage instrumentation)
cmake --preset coverage
cmake --build --preset coverage -j$(nproc)
ctest --test-dir out/coverage/build --output-on-failure
```

### Running Specific Tests

```bash
# Run tests matching a pattern (using ctest)
ctest --test-dir out/coverage/build -R "Kalloc" --output-on-failure

# Run specific test directly with gtest filter
./out/coverage/build/tests/core/test_core --gtest_filter="KallocTest.*"

# Run a single test
./out/coverage/build/tests/core/test_core --gtest_filter="KallocTest.SimpleAllocation"

# Run parameterized tests for a specific test data
./out/coverage/build/tests/core/test_core --gtest_filter="*MT_human_vs_orang*"

# List all available tests
./out/coverage/build/tests/core/test_core --gtest_list_tests
```

### Available Test Presets

| Preset           | Description                                  | GPU Support |
|------------------|----------------------------------------------|-------------|
| `test-cpu`       | CPU build with tests                | Yes         |
| `coverage`       | GCC/gcov coverage with tests                 | Yes         |
| `coverage-clang` | Clang/llvm-cov coverage with tests           | Yes         |

## Code Coverage

### Generating Coverage Reports

Use the automated coverage script:

```bash
# GCC/gcov coverage (default)
./scripts/coverage.sh
./scripts/coverage.sh --clean              # Clean rebuild

# Clang/llvm-cov coverage
./scripts/coverage.sh --compiler clang
./scripts/coverage.sh --compiler clang --clean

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

| Module     | File          | Description                            | Status |
|------------|---------------|----------------------------------------|--------|
| kalloc     | core/src/kalloc.c | Memory pool allocator              | ✅     |
| mm_map_seed| seed/src/seed_map.c | Seeding (k-mer matching)         | ✅     |
| mm_map_chain| chain/src/chain_map.c | Chaining (anchor grouping)     | ✅     |
| mm_map_align| align/src/align.c | Alignment (DP scoring, CIGAR)    | ✅     |

### Test Architecture

All mapping pipeline tests use parameterized testing:
- **MapParamTestFixture**: Base fixture that runs tests against all JSON test data
- **MappingTestData**: Complete test data with input sequences and expected outputs
- Adding a new JSON test file automatically runs all tests against it

### Validation Constraints

The test suite validates the following constraints:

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

### Adding New Test Data (JSON)

1. Add reference/query FASTA files to `test_suite/original/`
2. Create a JSON file in `test_suite/<size>/expected/` with:
   - Reference to FASTA files
   - Expected anchors, chains, and alignments
3. Tests automatically discover and run against all JSON files

### Untested Modules (TODO)

The following modules need test coverage:

- [ ] **bseq** - Sequence I/O and parsing
- [ ] **sketch** - Minimizer sketching
- [ ] **index** - Index construction and loading
- [ ] **format** - Output formatting
- [ ] **hit** - Hit processing
- [ ] **options** - Command-line options
- [ ] **misc** - Utility functions
- [ ] **kthread** - Threading utilities
- [ ] **pe** - Paired-end mapping
- [ ] **esterr** - Error estimation
- [ ] **splitidx** - Index splitting
- [ ] **sdust** - Low-complexity filtering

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
