#!/bin/bash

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

# Script to generate code coverage reports for minimap2
#
# Builds minimap2 with coverage instrumentation (GCC --coverage or Clang
# -fprofile-instr-generate), runs CTest, then produces coverage reports
# in HTML, XML (Cobertura), JSON, Markdown, and LCOV formats.
#
# Usage: ./scripts/coverage.sh [OPTIONS]
#
# Options:
#   --clean       Remove previous build before generating coverage
#   --skip-build  Skip build and test, only regenerate reports
#   --format FMT  Output format: all, html, xml, json, markdown (default: all)
#   --compiler CC Use gcc or clang for coverage (default: gcc)
#   --verbose     Show verbose output
#   -h, --help    Show this help message
#
# Prerequisites:
#   GCC toolchain:   gcc, gcov, gcovr >= 8.0 (pipx install gcovr)
#   Clang toolchain: clang, llvm-cov, llvm-profdata, lcov_cobertura
#
# Output directory: out/coverage[-clang]/build/coverage/
#   html/index.html  - Interactive HTML with annotated source
#   coverage.xml     - Cobertura XML (CI/CD integration)
#   coverage.json    - Structured JSON (gcovr or llvm-cov native)
#   coverage.md      - Markdown summary table
#   coverage.lcov    - LCOV tracefile (Clang only)
#
# Key behaviors:
#   - Selects CMake preset coverage-gcc or coverage-clang automatically
#   - Excludes GPU (.cu) files: HIP/ROCm lacks gcov/llvm-cov support
#   - Verifies minimum gcovr/llvm-cov version before proceeding
#   - Clang: merges .profraw files via llvm-profdata before reporting
#   - Falls back gracefully if optional report formats fail

set -e

# Default options
CLEAN=false
SKIP_BUILD=false
FORMAT="all"
COMPILER="gcc"
VERBOSE=false

# Parse arguments
while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            cat << 'EOF'
Usage: coverage.sh [OPTIONS]

Generate code coverage reports for minimap2

OPTIONS
  --clean         Remove previous build before generating coverage
  --skip-build    Skip build and test, only regenerate reports
  --format FMT    Output format: all, html, xml, json, markdown (default: all)
  --compiler CC   Compiler toolchain: gcc or clang (default: gcc)
  --verbose       Show verbose output
  -h, --help      Show this help message

COMPILER TOOLCHAINS
  gcc    gcov/gcovr toolchain (default)
  clang  llvm-cov/llvm-profdata toolchain

OUTPUT FILES (in out/coverage[-clang]/build/coverage/)
  html/index.html   Interactive HTML report with source annotations
  coverage.xml      Cobertura XML for CI/CD (Jenkins, GitLab, GitHub Actions)
  coverage.json     JSON data (gcovr format for GCC, llvm-cov native for Clang)
  coverage.md       Markdown summary table
  coverage.lcov     LCOV tracefile (Clang only, intermediate for XML)

REQUIREMENTS
  GCC:   gcc, gcov, gcovr >= 8.0 (pipx install gcovr)
  Clang: clang, llvm-cov, llvm-profdata, lcov_cobertura (pipx install lcov_cobertura)

EXAMPLES
  coverage.sh                              # GCC: full build + all reports
  coverage.sh --compiler clang             # Clang: full build + all reports
  coverage.sh --clean                      # Clean rebuild + reports
  coverage.sh --skip-build                 # Regenerate reports only
  coverage.sh --format html                # HTML report only
  coverage.sh --format xml --compiler clang  # Cobertura XML with Clang

NOTE: GPU code (.cu files) is excluded - HIP/ROCm doesn't support gcov/llvm-cov.
EOF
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
        --compiler)
            COMPILER="$2"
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

# Validate compiler option
case "$COMPILER" in
    gcc|clang) ;;
    *)
        echo "ERROR: Invalid compiler '$COMPILER'. Must be: gcc or clang"
        exit 1
        ;;
esac

# Get the script directory and project root
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"
cd "${PROJECT_ROOT}"

# Set preset based on compiler
if [[ "$COMPILER" == "clang" ]]; then
    PRESET="coverage-clang"
else
    PRESET="coverage"
fi
BUILD_DIR="out/${PRESET}/build"

echo "================================================================================"
echo "                     minimap2 Code Coverage Report Generator"
echo "================================================================================"
echo ""
echo "Compiler: ${COMPILER^^}"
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

# Check Clang-specific tools
if [[ "$COMPILER" == "clang" ]]; then
    check_command clang "Install with: sudo apt-get install clang"
    check_command llvm-profdata "Install with: sudo apt-get install llvm"
    check_command llvm-cov "Install with: sudo apt-get install llvm"
    
    # Check for lcov_cobertura (for XML output)
    if [[ -x "$HOME/.local/bin/lcov_cobertura" ]]; then
        LCOV_COBERTURA="$HOME/.local/bin/lcov_cobertura"
    elif command -v lcov_cobertura &> /dev/null; then
        LCOV_COBERTURA="lcov_cobertura"
    else
        LCOV_COBERTURA=""
        if [[ "$FORMAT" == "xml" ]]; then
            echo "ERROR: lcov_cobertura is not installed (required for XML output with Clang)"
            echo "Install with: pipx install lcov_cobertura"
            exit 1
        fi
    fi
fi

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
    
    # For Clang, set LLVM_PROFILE_FILE to collect profile data
    if [[ "$COMPILER" == "clang" ]]; then
        mkdir -p "${BUILD_DIR}/coverage"
        # Run ctest with LLVM_PROFILE_FILE set - the %p gets replaced with the process ID
        LLVM_PROFILE_FILE="${PROJECT_ROOT}/${BUILD_DIR}/coverage/default_%p.profraw" \
            ctest --test-dir ${BUILD_DIR} --output-on-failure
    else
        ctest --test-dir ${BUILD_DIR} --output-on-failure
    fi
    
    TEST_TIME=$(($(date +%s) - START_TIME))
    echo "    Tests completed in ${TEST_TIME}s"
    
    # For Clang, merge profile data
    if [[ "$COMPILER" == "clang" ]]; then
        echo ""
        echo "==> Merging profile data..."
        PROFRAW_FILES=$(find "${BUILD_DIR}/coverage" -name "*.profraw" 2>/dev/null)
        if [[ -z "$PROFRAW_FILES" ]]; then
            echo "ERROR: No .profraw files found. Coverage instrumentation may not be working."
            echo "       Check that the build used Clang with coverage flags."
            exit 1
        fi
        echo "    Found profile files: $(echo "$PROFRAW_FILES" | wc -l) files"
        llvm-profdata merge -sparse ${BUILD_DIR}/coverage/*.profraw -o ${BUILD_DIR}/coverage/coverage.profdata
    fi
else
    echo "==> Skipping build and tests (--skip-build)"
    if [[ ! -d "${BUILD_DIR}" ]]; then
        echo "ERROR: Build directory does not exist. Run without --skip-build first."
        exit 1
    fi
    if [[ "$COMPILER" == "clang" && ! -f "${BUILD_DIR}/coverage/coverage.profdata" ]]; then
        echo "ERROR: Profile data not found. Run without --skip-build first."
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

if [[ "$COMPILER" == "clang" ]]; then
    # =========================================================================
    # LLVM/Clang coverage using llvm-cov (native LLVM instrumentation)
    # =========================================================================
    
    PROFDATA="${COVERAGE_DIR}/coverage.profdata"
    TEST_BINARY="tests/core/test_core"
    
    # Find all instrumented binaries
    BINARIES=(-object "${TEST_BINARY}")
    if [[ -f "minimap2" ]]; then
        BINARIES+=(-object "minimap2")
    fi
    
    # Helper function to generate Markdown from llvm-cov report
    generate_markdown_from_llvm_cov() {
        local report_file="$1"
        local output_file="$2"
        
        # Get totals line
        local totals=$(tail -1 "$report_file")
        local regions=$(echo "$totals" | awk '{print $2}')
        local missed_regions=$(echo "$totals" | awk '{print $3}')
        local region_pct=$(echo "$totals" | awk '{print $4}')
        local functions=$(echo "$totals" | awk '{print $5}')
        local missed_funcs=$(echo "$totals" | awk '{print $6}')
        local func_pct=$(echo "$totals" | awk '{print $7}')
        local lines=$(echo "$totals" | awk '{print $8}')
        local missed_lines=$(echo "$totals" | awk '{print $9}')
        local line_pct=$(echo "$totals" | awk '{print $10}')
        local branches=$(echo "$totals" | awk '{print $11}')
        local missed_branches=$(echo "$totals" | awk '{print $12}')
        local branch_pct=$(echo "$totals" | awk '{print $13}')
        
        cat > "$output_file" << EOF
# minimap2 Code Coverage

Generated with Clang/LLVM coverage (llvm-cov)

## 📂 Overall Coverage

| Metric        | Covered/Total | Coverage |
|---------------|---------------|----------|
| **Lines**     | $((lines - missed_lines))/$lines | $line_pct |
| **Functions** | $((functions - missed_funcs))/$functions | $func_pct |
| **Branches**  | $((branches - missed_branches))/$branches | $branch_pct |
| **Regions**   | $((regions - missed_regions))/$regions | $region_pct |

## 📁 File Coverage

| File | Line Coverage | Function Coverage | Branch Coverage |
|------|---------------|-------------------|-----------------|
EOF
        # Add per-file data (skip header, separator lines, and totals)
        # Filter out lines starting with dash, blank lines, and non-file lines
        tail -n +3 "$report_file" | head -n -1 | while IFS= read -r line; do
            # Skip separator lines and special lines
            [[ "$line" =~ ^[[:space:]]*[-]+ ]] && continue
            [[ "$line" =~ ^[[:space:]]*$ ]] && continue
            [[ "$line" =~ ^Files ]] && continue
            [[ "$line" =~ ^TOTAL ]] && continue
            
            local filepath=$(echo "$line" | awk '{print $1}')
            # Skip if not a valid file path
            [[ -z "$filepath" ]] && continue
            [[ "$filepath" =~ ^[[:space:]]*$ ]] && continue
            
            local file=$(basename "$filepath" 2>/dev/null || echo "$filepath")
            local file_line_pct=$(echo "$line" | awk '{print $10}')
            local file_func_pct=$(echo "$line" | awk '{print $7}')
            local file_branch_pct=$(echo "$line" | awk '{print $13}')
            
            # Only add row if we have valid data
            if [[ -n "$file" && -n "$file_line_pct" ]]; then
                echo "| $file | $file_line_pct | $file_func_pct | $file_branch_pct |" >> "$output_file"
            fi
        done
        
        cat >> "$output_file" << EOF

---
*Coverage data generated by llvm-cov. GPU code (.cu files) is not included.*
EOF
    }
    
    # Generate reports based on format selection
    case "$FORMAT" in
        all)
            echo "    Generating HTML, XML, JSON, and Markdown reports..."
            
            # HTML via llvm-cov
            llvm-cov show "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -format=html -output-dir="${COVERAGE_DIR}/html" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                ${VERBOSE:+--show-line-counts-or-regions}
            
            # JSON via llvm-cov (native llvm-cov format)
            llvm-cov export "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                > "${COVERAGE_DIR}/coverage.json"
            
            # XML (Cobertura) via llvm-cov lcov export + lcov_cobertura
            if [[ -n "$LCOV_COBERTURA" ]]; then
                llvm-cov export "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                    -format=lcov \
                    -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                    > "${COVERAGE_DIR}/coverage.lcov"
                $LCOV_COBERTURA "${COVERAGE_DIR}/coverage.lcov" -o "${COVERAGE_DIR}/coverage.xml"
            fi
            
            # Generate text report for parsing
            llvm-cov report "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                > "${COVERAGE_DIR}/coverage_report.txt"
            
            # Generate Markdown from llvm-cov report
            generate_markdown_from_llvm_cov "${COVERAGE_DIR}/coverage_report.txt" "${COVERAGE_DIR}/coverage.md"
            
            # Print summary
            echo ""
            cat "${COVERAGE_DIR}/coverage_report.txt"
            ;;
        html)
            echo "    Generating HTML report..."
            llvm-cov show "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -format=html -output-dir="${COVERAGE_DIR}/html" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps'
            llvm-cov report "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps'
            ;;
        xml)
            echo "    Generating XML (Cobertura) report..."
            llvm-cov export "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -format=lcov \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                > "${COVERAGE_DIR}/coverage.lcov"
            $LCOV_COBERTURA "${COVERAGE_DIR}/coverage.lcov" -o "${COVERAGE_DIR}/coverage.xml"
            llvm-cov report "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps'
            ;;
        json)
            echo "    Generating JSON report (llvm-cov format)..."
            llvm-cov export "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                > "${COVERAGE_DIR}/coverage.json"
            llvm-cov report "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps'
            ;;
        markdown)
            echo "    Generating Markdown report..."
            llvm-cov report "${BINARIES[@]}" -instr-profile="${PROFDATA}" \
                -ignore-filename-regex='tests/|cJSON/|googletest|_deps' \
                > "${COVERAGE_DIR}/coverage_report.txt"
            generate_markdown_from_llvm_cov "${COVERAGE_DIR}/coverage_report.txt" "${COVERAGE_DIR}/coverage.md"
            cat "${COVERAGE_DIR}/coverage_report.txt"
            ;;
    esac
else
    # =========================================================================
    # GCC coverage using gcovr
    # =========================================================================
    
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
        --gcov-ignore-parse-errors=negative_hits.warn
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
            echo "    Generating JSON report (gcovr format)..."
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
fi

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
    if [[ "$COMPILER" == "clang" && -z "$LCOV_COBERTURA" ]]; then
        echo "XML report:      (not available - install lcov_cobertura: pipx install lcov_cobertura)"
    else
        echo "XML report:      ${COVERAGE_PATH}/coverage.xml"
    fi
fi
if [[ "$FORMAT" == "all" || "$FORMAT" == "json" ]]; then
    if [[ "$COMPILER" == "clang" ]]; then
        echo "JSON report:     ${COVERAGE_PATH}/coverage.json (llvm-cov format)"
    else
        echo "JSON report:     ${COVERAGE_PATH}/coverage.json (gcovr format)"
    fi
fi
if [[ "$FORMAT" == "all" || "$FORMAT" == "markdown" ]]; then
    echo "Markdown report: ${COVERAGE_PATH}/coverage.md"
fi

echo ""
echo "Note: GPU code (.cu files) is excluded - HIP/ROCm does not support gcov/llvm-cov."
echo ""
echo "To view HTML report:"
echo "  • Open in browser: file://$(realpath ${COVERAGE_PATH}/html/index.html 2>/dev/null || echo "${COVERAGE_PATH}/html/index.html")"
echo "  • Or run: xdg-open ${COVERAGE_PATH}/html/index.html"
echo ""
echo "================================================================================"
