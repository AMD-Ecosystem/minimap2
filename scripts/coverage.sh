#!/bin/bash
# Script to generate code coverage reports for minimap2
#
# Usage: ./scripts/coverage.sh [OPTIONS]
#
# Options:
#   --clean       Remove previous build before generating coverage
#   --skip-build  Skip build and test, only regenerate reports
#   --format FMT  Output format: all, html, xml, markdown (default: all)
#   --verbose     Show verbose gcovr output
#   -h, --help    Show this help message

set -e

# Default options
CLEAN=false
SKIP_BUILD=false
FORMAT="all"
VERBOSE=false

# Parse arguments
while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            echo "Usage: $0 [OPTIONS]"
            echo ""
            echo "Generate code coverage reports for minimap2"
            echo ""
            echo "Options:"
            echo "  --clean       Remove previous build before generating coverage"
            echo "  --skip-build  Skip build and test, only regenerate reports"
            echo "  --format FMT  Output format: all, html, xml, json, markdown (default: all)"
            echo "  --verbose     Show verbose gcovr output"
            echo "  -h, --help    Show this help message"
            echo ""
            echo "Output (in out/coverage/build/coverage/):"
            echo "  html/index.html  - Interactive HTML report"
            echo "  coverage.xml     - Cobertura XML (for CI/CD)"
            echo "  coverage.json    - JSON detailed report"
            echo "  coverage.md      - Markdown summary"
            echo ""
            echo "Note: GPU code (.cu files) compiled with HIP/ROCm does not generate"
            echo "      gcov-compatible coverage data and is excluded from reports."
            echo ""
            echo "Examples:"
            echo "  $0                    # Full build + all reports"
            echo "  $0 --clean            # Clean build + all reports"
            echo "  $0 --skip-build       # Regenerate reports only"
            echo "  $0 --format html      # Only generate HTML report"
            exit 0
            ;;
        --clean)
            CLEAN=true
            shift
            ;;
        --skip-build)
            SKIP_BUILD=true
            shift
            ;;
        --format)
            FORMAT="$2"
            shift 2
            ;;
        --verbose)
            VERBOSE=true
            shift
            ;;
        *)
            echo "Unknown option: $1"
            echo "Use --help for usage information"
            exit 1
            ;;
    esac
done

# Validate format option
case "$FORMAT" in
    all|html|xml|json|markdown) ;;
    *)
        echo "ERROR: Invalid format '$FORMAT'. Must be: all, html, xml, json, or markdown"
        exit 1
        ;;
esac

# Get the script directory and project root
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_ROOT}"

PRESET="coverage"
BUILD_DIR="out/${PRESET}/build"

echo "================================================================================"
echo "                     minimap2 Code Coverage Report Generator"
echo "================================================================================"
echo ""

# Check prerequisites
check_command() {
    if ! command -v "$1" &> /dev/null; then
        echo "ERROR: $1 is not installed"
        echo "$2"
        exit 1
    fi
}

check_command cmake "Install with: sudo apt-get install cmake"
check_command ctest "Install with: sudo apt-get install cmake"

# Check if gcovr is installed - prefer pipx version (8.4+) for markdown support
if [[ -x "$HOME/.local/bin/gcovr" ]]; then
    GCOVR="$HOME/.local/bin/gcovr"
elif command -v gcovr &> /dev/null; then
    GCOVR="gcovr"
else
    echo "ERROR: gcovr is not installed"
    echo "Install with: pipx install gcovr (recommended) or sudo apt-get install gcovr"
    exit 1
fi

# Check gcovr version for markdown support
GCOVR_VERSION=$($GCOVR --version | head -1 | sed -n 's/.*gcovr \([0-9]*\.[0-9]*\).*/\1/p')
GCOVR_MAJOR=$(echo "$GCOVR_VERSION" | cut -d. -f1)
if [[ "$GCOVR_MAJOR" -lt 8 ]] && [[ "$FORMAT" == "all" || "$FORMAT" == "markdown" ]]; then
    echo "WARNING: gcovr $GCOVR_VERSION detected. Markdown output requires gcovr 8.0+"
    echo "         Install latest with: pipx install gcovr"
    if [[ "$FORMAT" == "markdown" ]]; then
        exit 1
    fi
    FORMAT="html"
    echo "         Falling back to HTML only"
    echo ""
fi

echo "Using: $($GCOVR --version | head -1)"
echo ""

# Clean previous build if requested
if [[ "$CLEAN" == "true" ]]; then
    echo "==> Cleaning previous build..."
    rm -rf "out/${PRESET}"
    echo ""
fi

# Build and test unless skipped
if [[ "$SKIP_BUILD" == "false" ]]; then
    echo "==> Building minimap2 with coverage instrumentation..."
    START_TIME=$(date +%s)
    cmake --preset ${PRESET}
    cmake --build --preset ${PRESET} -j$(nproc)
    BUILD_TIME=$(($(date +%s) - START_TIME))
    echo "    Build completed in ${BUILD_TIME}s"

    echo ""
    echo "==> Running tests..."
    START_TIME=$(date +%s)
    ctest --test-dir ${BUILD_DIR} --output-on-failure
    TEST_TIME=$(($(date +%s) - START_TIME))
    echo "    Tests completed in ${TEST_TIME}s"
else
    echo "==> Skipping build and tests (--skip-build)"
    if [[ ! -d "${BUILD_DIR}" ]]; then
        echo "ERROR: Build directory does not exist. Run without --skip-build first."
        exit 1
    fi
fi

echo ""
echo "==> Generating coverage reports..."
START_TIME=$(date +%s)
cd ${BUILD_DIR}

# Coverage output directory
COVERAGE_DIR="coverage"
mkdir -p "${COVERAGE_DIR}/html"

# Common gcovr options for filtering
# Note: GPU .cu files compiled with HIP/ROCm don't generate gcov data
GCOVR_OPTS=(
    --root "${PROJECT_ROOT}"
    --filter "${PROJECT_ROOT}/.*\\.[ch]$"
    --filter "${PROJECT_ROOT}/gpu/.*\\.h$"
    --exclude "${PROJECT_ROOT}/tests/.*"
    --exclude "${PROJECT_ROOT}/cJSON/.*"
    --exclude ".*/googletest.*"
    --exclude ".*/googlemock.*"
    --exclude ".*/_deps/.*"
    --merge-mode-functions=merge-use-line-0
)

# Add verbose flag if requested
if [[ "$VERBOSE" == "true" ]]; then
    GCOVR_OPTS+=(--verbose)
fi

# Generate reports based on format selection
# Note: gcovr can generate multiple outputs in a single run for efficiency
case "$FORMAT" in
    all)
        echo "    Generating HTML, XML, JSON, and Markdown reports..."
        $GCOVR "${GCOVR_OPTS[@]}" \
            --html-details ${COVERAGE_DIR}/html/index.html \
            --html-title "minimap2 Code Coverage" \
            --cobertura-pretty --output ${COVERAGE_DIR}/coverage.xml \
            --json-pretty --json ${COVERAGE_DIR}/coverage.json \
            --markdown ${COVERAGE_DIR}/coverage.md \
            --markdown-title "minimap2 Code Coverage" \
            --print-summary
        ;;
    html)
        echo "    Generating HTML report..."
        $GCOVR "${GCOVR_OPTS[@]}" \
            --html-details ${COVERAGE_DIR}/html/index.html \
            --html-title "minimap2 Code Coverage" \
            --print-summary
        ;;
    xml)
        echo "    Generating XML (Cobertura) report..."
        $GCOVR "${GCOVR_OPTS[@]}" \
            --cobertura-pretty --output ${COVERAGE_DIR}/coverage.xml \
            --print-summary
        ;;
    json)
        echo "    Generating JSON report..."
        $GCOVR "${GCOVR_OPTS[@]}" \
            --json-pretty --json ${COVERAGE_DIR}/coverage.json \
            --print-summary
        ;;
    markdown)
        echo "    Generating Markdown report..."
        $GCOVR "${GCOVR_OPTS[@]}" \
            --markdown ${COVERAGE_DIR}/coverage.md \
            --markdown-title "minimap2 Code Coverage" \
            --print-summary
        ;;
esac

REPORT_TIME=$(($(date +%s) - START_TIME))
echo "    Reports generated in ${REPORT_TIME}s"

cd "${PROJECT_ROOT}"

echo ""
echo "================================================================================"
echo "                        Coverage Report Generated"
echo "================================================================================"
echo ""

# Show generated reports
COVERAGE_PATH="${BUILD_DIR}/coverage"
if [[ "$FORMAT" == "all" || "$FORMAT" == "html" ]]; then
    echo "HTML report:     ${COVERAGE_PATH}/html/index.html"
fi
if [[ "$FORMAT" == "all" || "$FORMAT" == "xml" ]]; then
    echo "XML report:      ${COVERAGE_PATH}/coverage.xml"
fi
if [[ "$FORMAT" == "all" || "$FORMAT" == "json" ]]; then
    echo "JSON report:     ${COVERAGE_PATH}/coverage.json"
fi
if [[ "$FORMAT" == "all" || "$FORMAT" == "markdown" ]]; then
    echo "Markdown report: ${COVERAGE_PATH}/coverage.md"
fi

echo ""
echo "Note: GPU code (.cu files) is excluded - HIP/ROCm does not support gcov."
echo ""
echo "To view HTML report:"
echo "  • Open in browser: file://$(realpath ${COVERAGE_PATH}/html/index.html 2>/dev/null || echo "${COVERAGE_PATH}/html/index.html")"
echo "  • Or run: xdg-open ${COVERAGE_PATH}/html/index.html"
echo ""
echo "================================================================================"
