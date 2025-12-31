#!/bin/bash
# Generate test data for all test/query combinations in multiple test suites

set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MINIMAP2="${1:-./out/coverage/build/minimap2}"

if [ ! -x "$MINIMAP2" ]; then
    echo "Error: minimap2 binary not found or not executable: $MINIMAP2"
    echo "Usage: $0 [path/to/minimap2]"
    exit 1
fi

echo "Using minimap2: $MINIMAP2"
echo ""

generate_suite() {
    local suite_dir="$1"
    local suite_name=$(basename "$suite_dir")
    
    echo "=== Processing $suite_name ==="
    
    # Create expected directory
    mkdir -p "$suite_dir/expected"
    
    # Get all t*.fa and q*.fa files
    local refs=($suite_dir/t*.fa)
    local queries=($suite_dir/q*.fa)
    
    if [ ${#refs[@]} -eq 0 ] || [ ${#queries[@]} -eq 0 ]; then
        echo "No test/query pairs found in $suite_dir"
        return
    fi
    
    local total_pairs=$((${#refs[@]} * ${#queries[@]}))
    local current=0
    
    # Generate only same-number pairs (t0 vs q0, t1 vs q1, etc.)
    for ref in "${refs[@]}"; do
        for query in "${queries[@]}"; do
            local ref_base=$(basename "$ref" .fa)
            local query_base=$(basename "$query" .fa)
            
            # Only process if ref and query have the same number (e.g., t0 vs q0)
            local ref_num="${ref_base#t}"
            local query_num="${query_base#q}"
            if [ "$ref_num" != "$query_num" ]; then
                continue
            fi
            
            current=$((current + 1))
            
            local output="$suite_dir/expected/${ref_base}_${query_base}.json"
            local test_name="${suite_name}_${ref_base}_${query_base}"
            
            echo "[$current/$total_pairs] Generating $test_name..."
            
            python3 "$SCRIPT_DIR/generate_test_data.py" \
                --ref "$ref" \
                --query "$query" \
                --output "$output" \
                --minimap2 "$MINIMAP2" \
                --name "$test_name" \
                --description "Test data for $suite_name: $ref_base vs $query_base" \
                2>&1 | grep -E "(Found|Generated|Error)" || true
        done
    done
    
    echo "Completed $suite_name: Generated $total_pairs test data files"
    echo ""
}

# Process each test suite
for suite in test_suite/small test_suite/medium test_suite/skip-large; do
    if [ -d "$suite" ]; then
        generate_suite "$suite"
    else
        echo "Warning: Directory not found: $suite"
    fi
done

echo "=== Summary ==="
echo "Generated files:"
find test_suite/*/expected -name "*.json" -type f | wc -l
echo ""
echo "Done!"
