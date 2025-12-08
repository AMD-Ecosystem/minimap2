#!/bin/bash
# Script to generate code coverage reports for minimap2
#
# Usage: ./scripts/coverage.sh [--clean]
#   --clean    Remove previous build before generating coverage

set -e

# Show help if requested
if [[ "$1" == "-h" ]] || [[ "$1" == "--help" ]]; then
    echo "Usage: $0 [--clean]"
    echo ""
    echo "Generate code coverage report for minimap2"
    echo ""
    echo "Options:"
    echo "  --clean    Remove previous build before generating coverage"
    echo "  -h, --help Show this help message"
    echo ""
    echo "Output:"
    echo "  HTML report: out/coverage/build/coverage_html/index.html"
    exit 0
fi

# Get the script directory and project root
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_ROOT}"

PRESET="coverage"
BUILD_DIR="out/${PRESET}/build"
REPORT_DIR="${BUILD_DIR}/coverage_html"

echo "================================================================================"
echo "                     minimap2 Code Coverage Report Generator"
echo "================================================================================"
echo ""

# Clean previous build if requested
if [[ "$1" == "--clean" ]]; then
    echo "==> Cleaning previous build..."
    rm -rf "out/${PRESET}"
    echo ""
fi

# Check if lcov is installed
if ! command -v lcov &> /dev/null; then
    echo "ERROR: lcov is not installed"
    echo "Install with: sudo apt-get install lcov"
    exit 1
fi

echo "==> Building minimap2 with coverage instrumentation..."
cmake --preset ${PRESET}
cmake --build --preset ${PRESET} -j$(nproc)

echo ""
echo "==> Running tests..."
ctest --test-dir ${BUILD_DIR} --output-on-failure

echo ""
echo "==> Generating coverage data..."
cd ${BUILD_DIR}

# Initialize coverage baseline (captures all instrumented files)
lcov --capture --initial \
     --directory . \
     --output-file coverage_base.info \
     --rc branch_coverage=1 \
     --ignore-errors mismatch,source 2>&1 | grep -E "(Processing|Writing)" || true

# Capture coverage data from test execution
lcov --capture \
     --directory . \
     --output-file coverage_test.info \
     --rc branch_coverage=1 \
     --ignore-errors mismatch,source 2>&1 | grep -E "(Processing|Writing)" || true

# Combine baseline and test coverage
lcov -a coverage_base.info \
     -a coverage_test.info \
     -o coverage.info \
     --rc branch_coverage=1 \
     --ignore-errors mismatch 2>&1 | tail -5

# Filter out system headers, test code, and external dependencies
lcov --remove coverage.info \
     '/usr/*' \
     '*/tests/*' \
     '*/cJSON/*' \
     '*/_deps/*' \
     '*/googletest/*' \
     --output-file coverage_filtered.info \
     --rc branch_coverage=1 2>&1 | grep -E "(Deleted|Writing)" || true

# Generate HTML report
genhtml coverage_filtered.info \
        --output-directory coverage_html \
        --rc branch_coverage=1 \
        --title "minimap2 Code Coverage" \
        --legend \
        --demangle-cpp 2>&1 | tail -5

cd "${PROJECT_ROOT}"

echo ""
echo "================================================================================"
echo "                        Coverage Report Generated"
echo "================================================================================"
echo ""
echo "Summary:"
lcov --summary ${BUILD_DIR}/coverage_filtered.info --rc branch_coverage=1 2>/dev/null | grep -E "(lines|functions|branches)"
echo ""
echo "Report location: ${BUILD_DIR}/coverage_html/index.html"
echo "Absolute path:   $(realpath ${BUILD_DIR}/coverage_html/index.html)"
echo ""
echo "To view report:"
echo "  • Open in browser: file://$(realpath ${BUILD_DIR}/coverage_html/index.html)"
echo "  • Or run: xdg-open ${BUILD_DIR}/coverage_html/index.html"
echo ""
echo "================================================================================"
