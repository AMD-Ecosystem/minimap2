# Test Data Generation Scripts

## generate_test_data.py

A utility to automatically generate JSON test data files from minimap2 debug output.

### Prerequisites

1. **minimap2 must be compiled with debug flags**:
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
- Make sure minimap2 was compiled with all three debug flags enabled
- Check that the sequences are long enough to produce matches
- Try with known working sequences first (e.g., MT-human vs MT-orang)

#### Binary auto-detection fails
- Explicitly specify the minimap2 path with `--minimap2`
- Make sure the binary has execution permissions

#### Relative paths look wrong
- Paths are computed relative to the output JSON file location
- Use absolute paths if cross-drive paths are needed (Windows)

### Integration with Unit Tests

The generated JSON files can be used directly with the unit test framework:

```cpp
// In tests/unit/map_tests.cc
INSTANTIATE_TEST_SUITE_P(
    MediumDataset,
    MapTest,
    Values(
        TestDataRegistry::getInstance().loadTestData(
            "test_suite/medium/expected/t0_q0.json"
        )
    ),
    [](const TestParamInfo<MapTest::ParamType>& info) {
        return info.param->name;
    }
);
```
