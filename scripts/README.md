# Test Data Generation Scripts

## generate_all_test_data.sh

**Recommended**: High-level script that automatically builds minimap2 with debug flags and generates test data for all test suites.

### Usage

```bash
# Use default coverage preset
./scripts/generate_all_test_data.sh

# Use specific CMake preset
./scripts/generate_all_test_data.sh test-cpu

# Or via environment variable
CMAKE_PRESET=test-cpu ./scripts/generate_all_test_data.sh
```

### What It Does

1. **Builds minimap2** with debug flags enabled:
   - `-DMM_DEBUG_SEED_VERBOSE=ON`
   - `-DMM_DEBUG_CHAIN_VERBOSE=ON`
   - `-DMM_DEBUG_ALIGN_VERBOSE=ON`
   
2. **Auto-discovers test suites** in `test_suite/` directory:
   - Finds all subdirectories containing `.fa` files
   - Processes matching pairs (t0↔q0, t1↔q1, etc.)
   
3. **Generates JSON test data** for each pair using `generate_test_data.py`

### Options

- **Argument 1** or **CMAKE_PRESET env var**: CMake preset to use (default: `coverage`)
- **TEST_SUITE_BASE env var**: Base directory for test suites (default: `test_suite`)

### Examples

```bash
# Default - uses coverage preset, test_suite directory
./scripts/generate_all_test_data.sh

# Use test-cpu preset for faster non-coverage build
./scripts/generate_all_test_data.sh test-cpu

# Custom test suite location
TEST_SUITE_BASE=/path/to/tests ./scripts/generate_all_test_data.sh

# Combine both
CMAKE_PRESET=debug TEST_SUITE_BASE=/custom/tests ./scripts/generate_all_test_data.sh
```

### Output

Generated files are placed in `{suite}/expected/{ref}_{query}.json`:
```
test_suite/
  medium/
    t0.fa, q0.fa, ...
    expected/
      t0_q0.json
      t1_q1.json
      ...
  small/
    ...
```

---

## generate_test_data.py

Low-level utility to generate a single JSON test data file from minimap2 debug output.

**Note**: Most users should use `generate_all_test_data.sh` instead.

### Prerequisites

1. **minimap2 must be compiled with debug flags** (automatically handled by `generate_all_test_data.sh`):
   ```bash
   cmake --preset coverage \
       -DMM_DEBUG_SEED_VERBOSE=ON \
       -DMM_DEBUG_CHAIN_VERBOSE=ON \
       -DMM_DEBUG_ALIGN_VERBOSE=ON
   cmake --build out/coverage/build --target minimap2
   ```

2. Python 3.6 or later

### Usage

```bash
./scripts/generate_test_data.py \
    --ref <reference.fa> \
    --query <query.fa> \
    --output <output.json> \
    [--minimap2 <path/to/minimap2>] \
    [--name <test_name>] \
    [--description <test_description>] \
    [--dry-run]
```

### Arguments

- `--ref`: Path to reference FASTA file (required)
- `--query`: Path to query FASTA file (required)
- `--output`: Path to output JSON file (required)
- `--minimap2`: Path to minimap2 binary (optional, auto-detected if not provided)
- `--name`: Test name (optional, auto-generated from file names if not provided)
- `--description`: Test description (optional)
- `--dry-run`: Parse debug output but don't write JSON file

### Examples

#### Generate test data for medium dataset
```bash
./scripts/generate_test_data.py \
    --ref test_suite/medium/t0.fa \
    --query test_suite/medium/q0.fa \
    --output test_suite/medium/expected/t0_q0.json \
    --minimap2 ./out/coverage/build/minimap2 \
    --name "medium_t0_q0" \
    --description "Medium test case: t0 vs q0"
```

#### Auto-detect minimap2 binary
```bash
./scripts/generate_test_data.py \
    --ref test_suite/original/MT-human.fa \
    --query test_suite/original/MT-orang.fa \
    --output test_suite/original/expected/mt_human_orang.json
```

#### Dry run to verify parsing
```bash
./scripts/generate_test_data.py \
    --ref test.fa \
    --query query.fa \
    --output /tmp/test.json \
    --dry-run
```

### How It Works

1. **Run minimap2**: Executes minimap2 with `-c` flag (to generate CIGAR) on the provided reference and query files
2. **Parse debug output**: Extracts structured data from the debug output:
   - **Anchors** from `mm_map_seed` output (format: `a[N]: x=X, y=Y`)
   - **Chains** from `mm_map_chain` output (score, length, first/last anchor positions)
   - **Alignments** from `mm_map_align` output (score, dp_score, coordinates, CIGAR info)
3. **Generate JSON**: Creates a JSON file in the format expected by the unit test framework

### Output Format

The generated JSON file contains:

```json
{
  "name": "test_name",
  "description": "Test description",
  "reference": {
    "name": "ref_sequence_name",
    "file": "relative/path/to/reference.fa"
  },
  "query": {
    "name": "query_sequence_name",
    "file": "relative/path/to/query.fa"
  },
  "index_params": {
    "k": 15,
    "w": 10
  },
  "expected_anchors": [
    {"x": 40, "y": 16065},
    ...
  ],
  "expected_chains": [
    {
      "score": 3187,
      "length": 342,
      "first_qpos": 75,
      "first_tpos": 651,
      "last_qpos": 16017,
      "last_tpos": 16561
    },
    ...
  ],
  "expected_alignments": [
    {
      "score": 3187,
      "dp_score": 18198,
      "qs": 0,
      "qe": 16025,
      "rs": 576,
      "re": 16569,
      "mapq": 60,
      "rev": 0,
      "min_cigar_ops": 203
    },
    ...
  ]
}
```

### Troubleshooting

#### No anchors/chains/alignments found
- **Using generate_all_test_data.sh**: This should not happen as debug flags are automatically enabled
- **Using generate_test_data.py manually**: Make sure minimap2 was compiled with all three debug flags enabled
- Minimum sequence length: ~500 bp for reliable anchor generation; start with reference test suite examples (MT-human: 16.5k bp)
- Verify sequences have meaningful similarity (random sequences won't produce matches)
- Try with known working sequences first (e.g., MT-human vs MT-orang from `test_suite/original/`)

#### Binary auto-detection fails (generate_test_data.py)
- Use `generate_all_test_data.sh` which handles building automatically
- Or explicitly specify the minimap2 path with `--minimap2`
- Make sure the binary has execution permissions

#### CMake preset not found (generate_all_test_data.sh)
- Check available presets: `cmake --list-presets`
- Use a valid preset like `coverage`, `test-cpu`, `test-gpu`, etc.
- Ensure CMakePresets.json exists in the workspace root

#### Test suite not discovered (generate_all_test_data.sh)
- Ensure test suite directory contains `.fa` files
- Check TEST_SUITE_BASE points to correct directory
- Verify directory structure matches expected format

#### Relative paths look wrong
- Paths are computed relative to the output JSON file location

### Integration with Unit Tests

The generated JSON files are automatically discovered and loaded by the unit test framework:

1. **Auto-discovery**: Test framework scans `test_suite/*/expected/*.json` files (configurable via `TEST_SUITE_DIR_ENV` environment variable)
2. **Parameterized tests**: Each JSON file becomes a test parameter
3. **Validation**: Tests verify actual output matches expected values from JSON

The TestDataRegistry pattern loads all test data at runtime:

```cpp
// Tests automatically use all discovered JSON files
INSTANTIATE_TEST_SUITE_P(
    AllTestData,
    MapTest,
    ::testing::ValuesIn(getAllTestData()),  // Loads all JSON files
    testDataNameGenerator
);
```

Each test receives a `MappingTestData` structure containing:
- Reference and query file paths
- Expected anchors, chains, and alignments
- Index parameters (k-mer size, window size)

Tests validate that minimap2 produces results matching the expected values within acceptable tolerances.

**Note**: To use a custom test suite directory for both generation and testing:
```bash
# Generate with custom path
TEST_SUITE_BASE=/custom/path ./scripts/generate_all_test_data.sh

# Run tests with custom path
TEST_SUITE_DIR_ENV=/custom/path ./out/test-cpu/build/tests/core/test_core
```

---

## test_output_formats.py

Validates minimap2 SAM and PAF output across CPU and GPU modes using `samtools` and `paftools.js`.

### What It Tests

- **4 modes**: cpu-only, gpu-chain, gpu-align, gpu-chain+align
- **3 formats**: SAM (`-a`), PAF (`-c`), PAF+cs (`-c --cs`)
- **2 methods**: file output (`-o`) and stdout piping
- **Total**: up to 24 test combinations

### Validation

| Format | Checks |
|--------|--------|
| SAM | `samtools quickcheck` + `samtools flagstat` + SAM→BAM→SAM round-trip |
| PAF | 12-column format check + `k8 paftools.js stat` |
| PAF+cs | Same as PAF, with `--cs` tag for richer `paftools.js` statistics |

### Prerequisites

- `samtools` on PATH
- `k8` on PATH (JavaScript runtime for paftools.js)
- Both are included in the devcontainer

### Usage

```bash
# With defaults (amd-default build, test/MT-human.fa, test/MT-orang.fa)
python3 scripts/test_output_formats.py

# With custom paths
python3 scripts/test_output_formats.py <minimap2_path> <reference.fa> <query.fa>

# CPU-only mode (skip GPU tests)
python3 scripts/test_output_formats.py --cpu-only

# CPU-only with custom binary and data
python3 scripts/test_output_formats.py --cpu-only /path/to/minimap2 ref.fa query.fa
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `minimap2` | `out/amd-default/build/bin/minimap2` | Path to minimap2 binary |
| `reference` | `test/MT-human.fa` | Reference FASTA file |
| `query` | `test/MT-orang.fa` | Query FASTA file |
| `--cpu-only` | off | Skip all GPU modes |

### GPU Auto-Detection

When `--cpu-only` is not specified, the script checks `minimap2 -h` output for `--gpu-chain` and `--gpu-align` flags. If the binary lacks GPU support (e.g., built with `cpu-only` preset), GPU modes are automatically skipped.

### Example Output

```
Active modes: cpu-only, gpu-chain, gpu-align, gpu-chain+align

Running tests...

  cpu-only             SAM    file   ... PASS (4.8s)
  cpu-only             SAM    stdout ... PASS (4.6s)
  cpu-only             PAF    file   ... PASS (4.6s)
  ...

Total: 24  Passed: 24  Failed: 0  Time: 414.4s
```
