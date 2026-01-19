cmake_minimum_required(VERSION 3.16)

# Set ROCm path - can be overridden via -DROCM_PATH=...
if(NOT DEFINED ROCM_PATH)
    if(DEFINED ENV{ROCM_PATH})
        set(ROCM_PATH $ENV{ROCM_PATH})
    elseif(EXISTS "/opt/rocm")
        set(ROCM_PATH "/opt/rocm")
    else()
        message(FATAL_ERROR "ROCM_PATH not found. Please set ROCM_PATH or install ROCm.")
    endif()
endif()

message(STATUS "Using ROCm from: ${ROCM_PATH}")

# Set hipcc as the compiler before project()
set(CMAKE_CXX_COMPILER "${ROCM_PATH}/bin/hipcc")
set(CMAKE_C_COMPILER "${ROCM_PATH}/bin/hipcc")

project(ksw2_gpu LANGUAGES CXX C)

find_package(ZLIB REQUIRED)

# Set default build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Options for conditional compilation
option(KSW2_OLD "Enable OLD flag" OFF)
option(KSW2_EXTZ2_PRESET "Enable EXTZ2_PRESET flag" OFF)
option(KSW2_EXTD2_PRESET "Enable EXTD2_PRESET flag" OFF)
option(KSW2_SPLICE_PRESET "Enable SPLICE_PRESET flag" OFF)
option(KSW2_SSE2_ONLY "Use SSE2 only (no -march=native)" OFF)
option(KSW2_AVX2 "Enable AVX2 support" OFF)

# Optional library paths
set(GABA_DIR "" CACHE PATH "Path to gaba source directory")
set(PARASAIL_DIR "" CACHE PATH "Path to parasail install prefix")

# GPU Architecture (can be overridden)
set(GPU_ARCH "gfx942" CACHE STRING "GPU architecture target")

# Common compile definitions
set(COMMON_DEFINITIONS
    __HIP_PLATFORM_AMD__
    HAVE_KALLOC
)

# Add conditional definitions
if(KSW2_OLD)
    list(APPEND COMMON_DEFINITIONS OLD)
endif()

if(KSW2_EXTZ2_PRESET)
    list(APPEND COMMON_DEFINITIONS EXTZ2_PRESET)
endif()

if(KSW2_EXTD2_PRESET)
    list(APPEND COMMON_DEFINITIONS EXTD2_PRESET)
endif()

if(KSW2_SPLICE_PRESET)
    list(APPEND COMMON_DEFINITIONS SPLICE_PRESET)
endif()

# Source files - C sources
set(C_SOURCES
    src/kalloc.c
    src/ksw2_gg.c
    src/ksw2_gg2.c
    src/ksw2_gg2_sse.c
    src/ksw2_extz.c
    src/ksw2_extz2_sse.c
    src/ksw2_extd.c
    src/ksw2_extd2_sse.c
    src/ksw2_extf2_sse.c
    src/ksw2_exts2_sse.c
)

# Source files - C++ / HIP sources
set(CPP_SOURCES
    src/cli.cpp
    src/ksw2_extz2_gpu_multialign.cpp
    src/ksw2_extd2_gpu_multialign.cpp
    src/ksw2_exts2_gpu_multialign.cpp
    src/ksw2_extz2_gpu.cpp
    src/ksw2_extd2_gpu.cpp
    src/ksw2_exts2_gpu.cpp
    src/ksw2_extd2_gpu_single.cpp
    src/ksw2_extd2_gpu_packed.cpp
    src/ksw2_extz2_gpu_single.cpp
    src/ksw2_exts2_gpu_single.cpp
)

# Create the executable
add_executable(ksw2-test ${C_SOURCES} ${CPP_SOURCES})

# Include directories
target_include_directories(ksw2-test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${ROCM_PATH}/include
)

# Compile definitions
target_compile_definitions(ksw2-test PRIVATE ${COMMON_DEFINITIONS})

# Base compile options
target_compile_options(ksw2-test PRIVATE
    -Wall
    -Wextra
    -g
    --offload-arch=${GPU_ARCH}
)

# Architecture flags
if(NOT KSW2_SSE2_ONLY)
    target_compile_options(ksw2-test PRIVATE -march=native)
endif()

if(KSW2_AVX2)
    target_compile_options(ksw2-test PRIVATE -mavx2)
endif()

# Set optimization level per source file type
set_source_files_properties(${C_SOURCES} PROPERTIES COMPILE_FLAGS "-O2 -x hip")
set_source_files_properties(${CPP_SOURCES} PROPERTIES COMPILE_FLAGS "-O3")

# Link libraries
target_link_libraries(ksw2-test PRIVATE
    ZLIB::ZLIB
)

# Link against AMD ROCm libraries
target_link_directories(ksw2-test PRIVATE ${ROCM_PATH}/lib)
target_link_libraries(ksw2-test PRIVATE amdhip64)

# Handle gaba library
if(GABA_DIR)
    target_compile_definitions(ksw2-test PRIVATE HAVE_GABA)
    target_include_directories(ksw2-test PRIVATE ${GABA_DIR})
    target_link_directories(ksw2-test PRIVATE ${GABA_DIR}/build)
    target_link_libraries(ksw2-test PRIVATE gaba)
    target_compile_options(ksw2-test PRIVATE -msse4)
endif()

# Handle parasail library
if(PARASAIL_DIR)
    target_compile_definitions(ksw2-test PRIVATE HAVE_PARASAIL)
    target_include_directories(ksw2-test PRIVATE ${PARASAIL_DIR}/include)
    target_link_libraries(ksw2-test PRIVATE ${PARASAIL_DIR}/lib/libparasail.a)
endif()

# Installation
install(TARGETS ksw2-test
    RUNTIME DESTINATION bin
)

# Print configuration summary
message(STATUS "")
message(STATUS "ksw2_gpu Configuration Summary:")
message(STATUS "  Build type: ${CMAKE_BUILD_TYPE}")
message(STATUS "  GPU Architecture: ${GPU_ARCH}")
message(STATUS "  OLD flag: ${KSW2_OLD}")
message(STATUS "  EXTZ2_PRESET: ${KSW2_EXTZ2_PRESET}")
message(STATUS "  EXTD2_PRESET: ${KSW2_EXTD2_PRESET}")
message(STATUS "  SPLICE_PRESET: ${KSW2_SPLICE_PRESET}")
message(STATUS "  SSE2 only: ${KSW2_SSE2_ONLY}")
message(STATUS "  AVX2: ${KSW2_AVX2}")
if(GABA_DIR)
    message(STATUS "  GABA: ${GABA_DIR}")
endif()
if(PARASAIL_DIR)
    message(STATUS "  PARASAIL: ${PARASAIL_DIR}")
endif()
message(STATUS "")
