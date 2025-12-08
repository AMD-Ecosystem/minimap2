# Building minimap2 with CMake

This document describes how to build minimap2 using CMake as an alternative to the traditional Makefile.

## Prerequisites

- CMake 3.18 or higher
- For AMD GPU: ROCm with `hipcc`
- Standard build tools (gcc/clang, make)
- zlib development libraries

## Quick Start

### Using CMake Presets (Recommended)

CMake Presets provide convenient pre-configured build options:

```bash
# List available presets
cmake --list-presets

# Configure with a preset (e.g., gfx942 for MI300X/MI300A)
cmake --preset gfx942

# Build
cmake --build --preset gfx942
```

### Manual Configuration

#### Basic build (AMD GPU, auto-detect architecture):
```bash
mkdir build && cd build
cmake ..
cmake --build .
```

#### CPU-only build:
```bash
mkdir build && cd build
cmake -DGPU=NONE ..
cmake --build .
```

## Build Options

### GPU Configuration

| Option | Values | Default | Description |
|--------|--------|---------|-------------|
| `GPU` | AMD, NONE | AMD | GPU backend (AMD for GPU, NONE for CPU-only) |
| `GPUARCH` | gfx942, gfx90a, etc. | auto-detected | GPU architecture (AMD only) |

Example:
```bash
cmake -DGPU=AMD -DGPUARCH=gfx942 ..
```

### Debug Options

| Option | Values | Default | Description |
|--------|--------|---------|-------------|
| `DEBUG_MODE` | NONE, info, analyze, verbose | NONE | Debug level |
| `ENABLE_ASAN` | ON/OFF | OFF | Enable AddressSanitizer |
| `ENABLE_TSAN` | ON/OFF | OFF | Enable ThreadSanitizer |

Example:
```bash
cmake -DDEBUG_MODE=verbose -DENABLE_ASAN=ON ..
```

### Other Options

| Option | Values | Default | Description |
|--------|--------|---------|-------------|
| `BUILD_EXTRA` | ON/OFF | OFF | Build sdust and minimap2-lite |
| `MAX_MICRO_BATCH` | integer | (empty) | Maximum micro batch size |
| `SUFFIX` | string | (empty) | Suffix for executable name |

## CMake Presets

CMakePresets.json provides pre-configured build configurations for common scenarios.

### Available Configure Presets

**Build Presets:**
- `cpu-only` - CPU-only build without GPU support
- `amd-default` - AMD GPU with auto-detected architecture
- `gfx942` - **gfx942 architecture** (MI300X, MI300A)

**Debug Presets:**
- `debug-info` - Build with debug print statements
- `debug-analyze` - Build with debug checks and kernel analysis
- `debug-verbose` - Build with full debug info and verbose output

**Sanitizer Presets:**
- `asan` - Build with AddressSanitizer
- `tsan` - Build with ThreadSanitizer

**Architecture Presets:**
- `sse2-only` - x86 with SSE2 only (no SSE4.1)

**Other Presets:**
- `with-extras` - Build with sdust and minimap2-lite
- `release` - Optimized release build (AMD auto-detect)
- `release-gfx942` - Optimized release build for gfx942

### Using Presets

```bash
# List all available presets
cmake --list-presets

# Configure with a preset
cmake --preset gfx942

# Build with a preset
cmake --build --preset gfx942

# One-liner: configure and build
cmake --preset gfx942 && cmake --build --preset gfx942
```

## Common Build Scenarios

### Using Presets (Recommended):

```bash
# CPU-only build (no GPU)
cmake --preset cpu-only
cmake --build --preset cpu-only

# AMD GPU with auto-detection
cmake --preset amd-default
cmake --build --preset default

# gfx942 architecture (MI300X, MI300A)
cmake --preset gfx942
cmake --build --preset gfx942

# Debug with analysis
cmake --preset debug-analyze
cmake --build --preset debug-analyze

# Release build
cmake --preset release
cmake --build --preset release
```

### Manual Configuration:

```bash
# Development build with debug symbols
cmake -DDEBUG_MODE=verbose ..
cmake --build .

# Release build with all extras
cmake -DCMAKE_BUILD_TYPE=Release -DBUILD_EXTRA=ON ..
cmake --build .

# gfx942 architecture (MI300X, MI300A)
cmake -DGPU=AMD -DGPUARCH=gfx942 ..
cmake --build .

# CPU-only build
cmake -DGPU=NONE ..
cmake --build .

# x86 build with SSE2 only
cmake -DSSE2_ONLY=ON ..
cmake --build .

# Profile/analyze build
cmake -DDEBUG_MODE=analyze ..
cmake --build .
```

## Installing

### Using Presets (Recommended)

When using presets, build and install directories are preset-specific:

```bash
# Build and install with preset
cmake --preset gfx942
cmake --build --preset gfx942
cmake --install out/gfx942/build

# Installation will be in: out/gfx942/install/
```

### Manual Build

```bash
cmake --build . --target install
```

Or with custom prefix:
```bash
cmake -DCMAKE_INSTALL_PREFIX=/usr/local ..
cmake --build .
cmake --install .
```

### Install Structure

```
out/${presetName}/install/
├── bin/                    # Executables
│   ├── minimap2
│   ├── minimap2-lite      # (if BUILD_EXTRA=ON)
│   └── sdust              # (if BUILD_EXTRA=ON)
├── lib/
│   └── libminimap2.a      # Static library
├── include/
│   └── minimap.h          # Public header
└── share/
    ├── doc/minimap2/      # Documentation
    └── man/man1/          # Man pages
```

## Out-of-Source Builds (Recommended)

CMake supports out-of-source builds, keeping your source tree clean:

```bash
# Create multiple build configurations
mkdir build-debug && cd build-debug
cmake -DDEBUG_MODE=verbose ..
cmake --build .

cd ..
mkdir build-release && cd build-release
cmake -DCMAKE_BUILD_TYPE=Release ..
cmake --build .
```

## Parallel Builds

Speed up compilation with parallel builds:
```bash
cmake --build . -j $(nproc)
```

## Cleaning

```bash
# Clean build artifacts
cmake --build . --target clean

# Or simply delete the build directory
cd .. && rm -rf build
```

## Comparing with Makefile

| Makefile Command | CMake Preset | CMake Manual |
|------------------|--------------|--------------|
| `make` | `cmake --preset amd-default && cmake --build --preset amd-default` | `cmake .. && cmake --build .` |
| `make DEBUG=info` | `cmake --preset debug-info && cmake --build --preset debug-info` | `cmake -DDEBUG_MODE=info ..` |
| `make DEBUG=analyze` | `cmake --preset debug-analyze && cmake --build --preset debug-analyze` | `cmake -DDEBUG_MODE=analyze ..` |
| `make DEBUG=verbose` | `cmake --preset debug-verbose && cmake --build --preset debug-verbose` | `cmake -DDEBUG_MODE=verbose ..` |
| `make sse2only=1` | `cmake --preset sse2-only && cmake --build --preset sse2-only` | `cmake -DSSE2_ONLY=ON ..` |
| `make asan=1` | `cmake --preset asan && cmake --build --preset asan` | `cmake -DENABLE_ASAN=ON ..` |
| `make tsan=1` | `cmake --preset tsan && cmake --build --preset tsan` | `cmake -DENABLE_TSAN=ON ..` |
| `make extra` | `cmake --preset with-extras && cmake --build --preset with-extras` | `cmake -DBUILD_EXTRA=ON ..` |
| `make clean` | `rm -rf out/${presetName}` | `cmake --build . --target clean` |

## Troubleshooting

### GPU compiler not found
If CMake can't find `hipcc`, ensure it's in your PATH:
```bash
export PATH=/opt/rocm/bin:$PATH
cmake ..
```

### Architecture detection fails
Manually specify the architecture:
```bash
cmake -DGPUARCH=gfx942 ..  # for MI300X/MI300A
```

### ROCm libraries not found
Set ROCM_PATH:
```bash
export ROCM_PATH=/opt/rocm
cmake ..
```

## Notes

- The traditional Makefile is still maintained and fully supported
- CMake provides better cross-platform support and IDE integration
- Both build systems should produce identical binaries
- For CI/CD, CMake offers better integration with modern tools
