# Minimap2 Scripts

Utility scripts for profiling, testing, validating, and generating test data
for the minimap2 aligner.

## Script Index

| Script | Purpose |
|--------|---------|
| [analyze_stages.py](#analyze_stagespy) | Profile the minimap2 pipeline across 6 stages using VTune, rocprofv3, and trace logs |
| [compare_json_intermediates.py](#compare_json_intermediatespy) | Compare per-query JSON intermediate files (seeds, chains, alignments) between two runs |
| [compare_cpu_gpu.py](#compare_cpu_gpupy) | Compare CPU-only vs GPU profiling results side-by-side |
| [compare_with_official.py](#compare_with_officialpy) | Compare modified minimap2 output against official v2.24 release |
| [coverage.sh](#coveragesh) | Generate code coverage reports (HTML, XML, JSON, Markdown) |
| [generate_all_test_data.sh](#generate_all_test_datash) | Batch-build minimap2 and generate JSON test data for all test suites |
| [generate_test_data.py](#generate_test_datapy) | Generate a single JSON test data file from minimap2 `--json-dump-dir` output |
| [test_output_formats.py](#test_output_formatspy) | Validate SAM/PAF output across CPU and GPU modes using samtools and paftools.js |

### Shared Modules

| Module | Purpose | Used by |
|--------|---------|---------|
| [json_dump_utils.py](#json_dump_utilspy) | Shared utilities for parsing `--json-dump-dir` output | generate_test_data.py, compare_json_intermediates.py |
| [stage_defs.py](#stage_defspy) | Pipeline stage constants and helpers | analyze_stages.py, compare_cpu_gpu.py |

---

## analyze_stages.py

Profile the minimap2 pipeline by classifying CPU and GPU functions into
6 stages (seeding, chaining, alignment, I/O, gpu_other, other) using up to
3 profiling backends.

### Prerequisites

- Intel VTune (`vtune`) on PATH — skipped gracefully if absent
- `rocprofv3` on PATH — skipped gracefully if absent
- minimap2 built with profile preset for trace logs
- `ptrace` capability required in containers (for VTune/rocprof)

### Usage

```bash
python scripts/analyze_stages.py [OPTIONS] -- <minimap2 args>
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `-m, --minimap2` | auto-detect | Path to minimap2 binary |
| `-o, --output` | — | Output directory for results |
| `-f, --format` | `text` | Output format: `text` or `json` |
| `--no-vtune` | off | Skip VTune profiling |
| `--no-rocprof` | off | Skip rocprofv3 GPU profiling |
| `--no-trace` | off | Skip trace log timing |
| `--reuse-data` | off | Reuse existing profiles from output dir (no re-run) |
| `--min-duration` | `0` | Filter functions below this duration in microseconds |
| `mm_args` | — | Minimap2 arguments (placed after `--` separator) |

### Output

| File | Description |
|------|-------------|
| `{output}/analysis.json` | Structured analysis (always saved) |
| `{output}/vtune_*/` | VTune raw data directory |
| `{output}/rocprof_*/` | rocprofv3 raw data directory |
| `{output}/trace.log` | Trace timing log |

### Examples

```bash
# CPU-only analysis
python analyze_stages.py -- -ax map-ont ref.fa reads.fa

# With GPU chaining
python analyze_stages.py -- -ax map-ont --gpu-chain \
    --gpu-cfg gpu/gpu_config.json --gpu-align ref.fa reads.fa

# Skip VTune (rocprof + trace only)
python analyze_stages.py --no-vtune -- -ax map-ont --gpu-chain \
    --gpu-cfg gpu/gpu_config.json --gpu-align ref.fa reads.fa

# Reuse saved profiles, just regenerate analysis
python analyze_stages.py --reuse-data -o /tmp/mm2_analysis
```

---

## compare_json_intermediates.py

Compare per-query JSON intermediate files (seeds, chains, alignments) between
two minimap2 runs to identify mismatches between CPU and GPU modes or different
configurations.

### Prerequisites

- Two directories of JSON intermediates produced by `minimap2 --json-dump-dir`

### Usage

```bash
python scripts/compare_json_intermediates.py <dir1> <dir2> [OPTIONS]
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `dir1` | — | First directory with JSON intermediates |
| `dir2` | — | Second directory with JSON intermediates |
| `-s, --stage` | all | Stage(s) to compare: `seeds`, `chains`, `alignments` (repeatable) |
| `-r, --read` | — | Filter to reads whose filename contains this substring |
| `-v, --verbose` | off | Show all comparisons including matches |
| `-o, --output` | — | Export mismatches to JSON file |
| `--summary-only` | off | Only show summary, skip per-file output |

### Expected Directory Layout

```
dir1/
  seeds/         query1.json, query2.json, ...
  chains/        query1.json, query2.json, ...
  alignments/    query1.json, query2.json, ...
```

### Comparison Details

| Stage | Fields Compared |
|-------|----------------|
| Seeds | `(x, y)` coordinate pairs, count, query name |
| Chains | score, length, first/last qpos/tpos, strand, rid |
| Alignments | score, dp_score, qs, qe, rs, re, mapq, rev, rname, cigar |

### Examples

```bash
# Compare two full intermediate directories
python scripts/compare_json_intermediates.py /path/to/cpu_run /path/to/gpu_run

# Compare only chains with verbose output
python scripts/compare_json_intermediates.py dir1 dir2 --stage chains -v

# Compare specific read
python scripts/compare_json_intermediates.py dir1 dir2 --read "m64136_200706_123635/1008/ccs"

# Export mismatches for further analysis
python scripts/compare_json_intermediates.py dir1 dir2 -o mismatches.json

# Summary only
python scripts/compare_json_intermediates.py dir1 dir2 --summary-only
```

---

## compare_cpu_gpu.py

Compare CPU-only vs GPU profiling results from `analyze_stages.py`. Reads two
`analysis.json` files and prints a 6-section comparison report.

### Prerequisites

- Two `analysis.json` files generated by `analyze_stages.py`

### Usage

```bash
python3 scripts/compare_cpu_gpu.py <cpu_analysis.json> <gpu_analysis.json>
```

### Arguments

| Argument | Description |
|----------|-------------|
| `cpu_analysis` | Path to CPU-only `analysis.json` |
| `gpu_analysis` | Path to GPU `analysis.json` |

### Report Sections

1. **Overall Summary** — Total trace time, GPU kernel time, speedup
2. **Per-Stage Breakdown** — Timing per stage (seeding, chaining, alignment, I/O, gpu_other, other)
3. **CPU Functions** — Top 15 CPU functions by duration in each mode
4. **GPU Kernels** — All GPU kernels with shortened names
5. **Replaced Functions** — CPU functions offloaded to GPU
6. **Detailed Speedup** — Per-stage speedup / slowdown factors

### Example

```bash
python3 scripts/compare_cpu_gpu.py \
    /tmp/mm2_cpu/analysis.json \
    /tmp/mm2_gpu/analysis.json
```

---

## compare_with_official.py

Download the official minimap2 v2.24 release and compare SAM output
record-by-record against the modified build across 5 execution modes.

### Prerequisites

- Internet access (for initial download of official v2.24 tarball, cached after first run)
- Modified minimap2 binary built and accessible

### Usage

```bash
python scripts/compare_with_official.py [OPTIONS]
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `--ref` | `test_suite/original/MT-human.fa` | Reference genome |
| `--reads` | `test_suite/original/MT-orang.fa` | Query reads |
| `--modified` | `out/test-debug/bin/minimap2` | Modified minimap2 binary |
| `--gpu-cfg` | `configs/gpu_config.json` | GPU config file |
| `--output` | `test_suite/original/comparison_results` | Results directory |
| `--skip-download` | off | Use cached official binary |
| `--skip-gpu` | off | Skip all GPU mode tests |
| `--timeout` | none | Per-run timeout in seconds |
| `--base-flags` | `-c -ax asm5` | Base minimap2 flags |
| `--verbose` | off | Show commands and detailed output |
| `--show-diff` | off | Print sample SAM differences on mismatch |
| `--no-color` | off | Disable ANSI colored output |
| `--export-json` | off | Save results to `comparison_results.json` |
| `--export-csv` | off | Save results to `comparison_results.csv` |

### Modes Tested

1. CPU Multi-threaded (`-t3`)
2. CPU Single-threaded (`-t1`)
3. GPU Chain Only
4. GPU Align Only
5. GPU Chain + Align

### Examples

```bash
# Default comparison (downloads official v2.24 if needed)
python scripts/compare_with_official.py

# Skip GPU modes, export JSON
python scripts/compare_with_official.py --skip-gpu --export-json

# Custom binary and data
python scripts/compare_with_official.py \
    --modified out/deb-package-amd/build/bin/minimap2 \
    --ref /data/ref.fa --reads /data/query.fa \
    --verbose --show-diff
```

---

## coverage.sh

Build minimap2 with coverage instrumentation (GCC or Clang) and generate
code coverage reports in multiple formats.

### Prerequisites

| Toolchain | Requirements |
|-----------|-------------|
| GCC (default) | `gcc`, `gcov`, `gcovr` >= 8.0 |
| Clang | `clang`, `llvm-cov`, `llvm-profdata`, `lcov_cobertura` |

### Usage

```bash
./scripts/coverage.sh [OPTIONS]
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `--clean` | off | Remove previous build before generating coverage |
| `--skip-build` | off | Skip build and test, only regenerate reports |
| `--format` | `all` | Output format: `all`, `html`, `xml`, `json`, `markdown` |
| `--compiler` | `gcc` | Compiler toolchain: `gcc` or `clang` |
| `--verbose` | off | Show verbose output |

### Output

Reports are written to `out/coverage[-clang]/build/coverage/`:

| File | Description |
|------|-------------|
| `html/index.html` | Interactive HTML report with source annotations |
| `coverage.xml` | Cobertura XML for CI/CD (Jenkins, GitLab, GitHub Actions) |
| `coverage.json` | JSON data (gcovr format for GCC, llvm-cov native for Clang) |
| `coverage.md` | Markdown summary table |
| `coverage.lcov` | LCOV tracefile (Clang only) |

### Examples

```bash
# GCC: full build + all reports
./scripts/coverage.sh

# Clang toolchain
./scripts/coverage.sh --compiler clang

# Clean rebuild + reports
./scripts/coverage.sh --clean

# Regenerate reports only (skip build)
./scripts/coverage.sh --skip-build

# HTML report only with Clang
./scripts/coverage.sh --format html --compiler clang
```

> **Note:** GPU code (`.cu` files) is excluded — HIP/ROCm does not support gcov/llvm-cov.

---

## generate_all_test_data.sh

Batch-build minimap2 and generate JSON test data for all test suites.
Discovers test suites automatically and pairs matching reference/query files.

### Prerequisites

- CMake (for `cmake --preset` / `--build`)
- Python 3 (runs `generate_test_data.py` per pair)
- Test suites under `test_suite/` with `t*.fa` and `q*.fa` files

### Usage

```bash
./scripts/generate_all_test_data.sh [CMAKE_PRESET]
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `CMAKE_PRESET` (arg or env) | `coverage` | CMake preset to build with |
| `TEST_SUITE_BASE` (env) | `test_suite` | Base directory for test suites |

### Output

```
test_suite/{suite}/expected/{ref}_{query}.json
```

For example:
```
test_suite/
  medium/
    t0.fa, q0.fa
    expected/
      t0_q0.json
  small/
    t0.fa, q0.fa
    expected/
      t0_q0.json
```

### Examples

```bash
# Default (coverage preset)
./scripts/generate_all_test_data.sh

# Specific preset
./scripts/generate_all_test_data.sh test-cpu

# Via environment variable
CMAKE_PRESET=debug ./scripts/generate_all_test_data.sh

# Custom test suite location
TEST_SUITE_BASE=/custom/path ./scripts/generate_all_test_data.sh
```

### Integration with Unit Tests

Generated JSON files are auto-discovered by the test framework via
`test_suite/*/expected/*.json`. Each file becomes a parameterized test case:

```cpp
INSTANTIATE_TEST_SUITE_P(
    AllTestData, MapTest,
    ::testing::ValuesIn(getAllTestData()),
    testDataNameGenerator
);
```

To use a custom path for both generation and testing:

```bash
TEST_SUITE_BASE=/custom/path ./scripts/generate_all_test_data.sh
TEST_SUITE_DIR_ENV=/custom/path ./out/test-cpu/build/tests/core/test_core
```

---

## generate_test_data.py

Generate a single JSON test data file by running minimap2 with `--json-dump-dir`
and combining per-query JSON output. Most users should prefer
`generate_all_test_data.sh` for batch generation.

### Prerequisites

- minimap2 binary (auto-detected from build tree, or pass `--minimap2`)
- Python 3.6+

### Usage

```bash
python scripts/generate_test_data.py \
    --ref <reference.fa> --query <query.fa> --output <output.json> \
    [--minimap2 PATH] [-x PRESET] [--name NAME] [--description DESC] [--dry-run]
```

### Arguments

| Argument | Required | Description |
|----------|----------|-------------|
| `--ref` | yes | Reference FASTA file |
| `--query` | yes | Query FASTA file |
| `--output` | yes | Output JSON file path |
| `--minimap2` | no | Path to minimap2 binary (auto-detected if omitted) |
| `-x, --preset` | no | minimap2 preset (e.g. `map-ont`, `map-pb`, `map-hifi`, `sr`) |
| `--name` | no | Test name (auto-generated from file names if omitted) |
| `--description` | no | Human-readable test description |
| `--dry-run` | no | Print combined JSON to stdout without writing file |

### Output JSON Schema

```json
{
  "name": "medium_t0_q0",
  "description": "...",
  "reference": "ref.fa",
  "query": "query.fa",
  "preset": "map-ont",
  "queries": [
    {
      "query_name": "read1",
      "seeds": [ ... ],
      "chains": [ ... ],
      "alignments": [
        {
          "query_name": "...", "query_start": 0, "query_end": 16025,
          "target_name": "...", "target_start": 576, "target_end": 16569,
          "strand": "+", "mapq": 60, "cigar": "...", "score": 3187,
          "y_position": 16065, "NM": 42, "blen": 16200
        }
      ]
    }
  ]
}
```

### Examples

```bash
# Generate test data for medium dataset
python scripts/generate_test_data.py \
    --ref test_suite/medium/t0.fa \
    --query test_suite/medium/q0.fa \
    --output test_suite/medium/expected/t0_q0.json \
    --minimap2 ./out/coverage/build/minimap2 \
    --name "medium_t0_q0"

# Auto-detect minimap2 binary
python scripts/generate_test_data.py \
    --ref test_suite/original/MT-human.fa \
    --query test_suite/original/MT-orang.fa \
    --output test_suite/original/expected/mt_human_orang.json

# Dry run to verify output
python scripts/generate_test_data.py \
    --ref test.fa --query query.fa --output /tmp/test.json --dry-run
```

---

## test_output_formats.py

Validate minimap2 SAM and PAF output across CPU and GPU modes using
`samtools` and `paftools.js`. Runs a matrix of (mode × format × capture)
combinations as independent test cases.

### Prerequisites

- `samtools` on PATH
- `k8` on PATH (JavaScript runtime for paftools.js)
- `misc/paftools.js` in the repo tree
- Both `samtools` and `k8` are included in the devcontainer

### Usage

```bash
python3 scripts/test_output_formats.py [minimap2] [reference.fa] [query.fa] [OPTIONS]
```

### Arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `minimap2` | `out/amd-default/build/bin/minimap2` | Path to minimap2 binary |
| `reference` | `test/MT-human.fa` | Reference FASTA file |
| `query` | `test/MT-orang.fa` | Query FASTA file |
| `--cpu-only` | off | Skip all GPU modes |
| `--json [FILE]` | off | Write JSON report (to FILE, or stdout if no path given) |

### Test Matrix

| Dimension | Values |
|-----------|--------|
| **Modes** | cpu-only, gpu-chain, gpu-align, gpu-chain+align |
| **Formats** | SAM (`-a`), PAF (`-c`), PAF+cs (`-c --cs`) |
| **Capture** | file output (`-o`), stdout pipe |
| **Total** | up to 24 test combinations |

### Validation Checks

| Format | Checks |
|--------|--------|
| SAM | `samtools quickcheck` + `samtools flagstat` + SAM→BAM→SAM round-trip |
| PAF | 12-column format check + `k8 paftools.js stat` |
| PAF+cs | Same as PAF, with `--cs` tag for richer statistics |

### Examples

```bash
# Defaults (amd-default build, test/MT-human.fa, test/MT-orang.fa)
python3 scripts/test_output_formats.py

# CPU-only mode
python3 scripts/test_output_formats.py --cpu-only

# Custom binary and data
python3 scripts/test_output_formats.py /path/to/minimap2 ref.fa query.fa

# JSON report to file
python3 scripts/test_output_formats.py --json results.json

# JSON report to stdout
python3 scripts/test_output_formats.py --json
```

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

---

## Shared Modules

### json_dump_utils.py

Shared utilities for parsing minimap2 `--json-dump-dir` output. Provides:

- `load_json(path)` — Load a JSON file, returning `None` on error
- `discover_query_names(dump_dir)` — Discover all query names across stage subdirectories
- `load_stage_json(dump_dir, stage, query_name)` — Load a per-query JSON file for a stage
- `STAGE_DIRS` — Tuple of stage subdirectory names: `("seeds", "chains", "alignments")`
- `SEED_FIELDS`, `CHAIN_FIELDS`, `ALIGNMENT_FIELDS` — Field name tuples for each stage

Used by `generate_test_data.py` and `compare_json_intermediates.py` to avoid
duplicating JSON parsing logic and field name definitions.

### stage_defs.py

Shared pipeline stage constants and helpers for profiling scripts. Provides:

- `PIPELINE_STAGES` — Canonical stage list: `["seeding", "io", "chaining", "alignment", "gpu_other", "other"]`
- `PROFILE_MACRO_TO_STAGE` — Maps C macros (`MM_PROFILE_SEED`, etc.) to stage names
- `reclassify_gpu_chain(name, stage)` — Reclassify `gpu_chain_*` functions from `gpu_other` to `chaining`
- `shorten_kernel_name(name)` — Remove template parameters from GPU kernel names

Used by `analyze_stages.py` and `compare_cpu_gpu.py` to ensure consistent
stage definitions and classification logic.
