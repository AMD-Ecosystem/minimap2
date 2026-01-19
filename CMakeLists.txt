cmake_minimum_required(VERSION 3.18)
project(minimap2 VERSION 2.0 LANGUAGES C CXX)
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

# Options
option(BUILD_EXTRA "Build extra programs (sdust, minimap2-lite)" OFF)
option(BUILD_TESTING "Build unit tests" OFF)
option(BUILD_CLI_TOOLS "Build CLI tools for staged mapping (mm2_seed, mm2_chain, mm2_align)" ON)
option(ENABLE_COVERAGE "Enable code coverage" OFF)
option(ENABLE_ASAN "Enable AddressSanitizer" OFF)
option(ENABLE_TSAN "Enable ThreadSanitizer" OFF)
option(MM_DEBUG_SEED_VERBOSE "Enable verbose debug output for mm_map_seed" OFF)
option(MM_DEBUG_CHAIN_VERBOSE "Enable verbose debug output for mm_map_chain" OFF)
option(MM_DEBUG_ALIGN_VERBOSE "Enable verbose debug output for mm_map_align" OFF)
set(GPU "AMD" CACHE STRING "GPU backend: AMD or NONE for CPU-only")
set(GPUARCH "" CACHE STRING "GPU architecture (e.g., gfx942, gfx90a)")
set(MAX_MICRO_BATCH "" CACHE STRING "Maximum micro batch size")
set(DEBUG_MODE "NONE" CACHE STRING "Debug mode: NONE, info, analyze, verbose")
set(SUFFIX "" CACHE STRING "Suffix for executable name")

# Architecture options
option(SSE2_ONLY "Build for SSE2 only (no SSE4.1)" OFF)

# Set C standard
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Compiler flags
set(CFLAGS_NDEBUG "-DNDEBUG -O3")
set(CDEBUG_FLAGS "-g -O2")

# Base definitions
add_compile_definitions(HAVE_KALLOC)

# Debug verbose flags for split kernel functions
if(MM_DEBUG_SEED_VERBOSE)
    add_compile_definitions(MM_DEBUG_SEED_VERBOSE)
    message(STATUS "MM_DEBUG_SEED_VERBOSE enabled")
endif()
if(MM_DEBUG_CHAIN_VERBOSE)
    add_compile_definitions(MM_DEBUG_CHAIN_VERBOSE)
    message(STATUS "MM_DEBUG_CHAIN_VERBOSE enabled")
endif()
if(MM_DEBUG_ALIGN_VERBOSE)
    add_compile_definitions(MM_DEBUG_ALIGN_VERBOSE)
    message(STATUS "MM_DEBUG_ALIGN_VERBOSE enabled")
endif()

# MAX_MICRO_BATCH definition
if(MAX_MICRO_BATCH)
    add_compile_definitions(MAX_MICRO_BATCH=${MAX_MICRO_BATCH})
    set(CONFIG_DEFS "-DMICRO_BATCH=${MAX_MICRO_BATCH}")
endif()

# Debug mode configuration
if(DEBUG_MODE STREQUAL "info")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${CFLAGS_NDEBUG} -DDEBUG_PRINT")
elseif(DEBUG_MODE STREQUAL "analyze")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${CFLAGS_NDEBUG} -DDEBUG_CHECK -DDEBUG_PRINT")
elseif(DEBUG_MODE STREQUAL "verbose")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${CDEBUG_FLAGS} -DDEBUG_CHECK -DDEBUG_PRINT -DDEBUG_VERBOSE")
else()
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} ${CFLAGS_NDEBUG}")
endif()

# Code Coverage
if(ENABLE_COVERAGE)
    # Check if using LLVM/Clang coverage or GCC coverage
    if(COVERAGE_TYPE STREQUAL "LLVM" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
        # Clang/LLVM coverage flags
        add_compile_options(-g -O0 -fprofile-instr-generate -fcoverage-mapping)
        add_link_options(-fprofile-instr-generate)
        message(STATUS "Code coverage enabled (LLVM/Clang)")
    else()
        # GCC coverage flags
        add_compile_options(-g -O0 --coverage -fprofile-arcs -ftest-coverage)
        add_link_options(--coverage)
        message(STATUS "Code coverage enabled (GCC/gcov)")
    endif()
endif()

# Sanitizers
if(ENABLE_ASAN)
    add_compile_options(-fsanitize=address)
    add_link_options(-fsanitize=address)
endif()

if(ENABLE_TSAN)
    add_compile_options(-fsanitize=thread)
    add_link_options(-fsanitize=thread)
endif()

# Find required packages
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

# GPU compiler setup
if(GPU STREQUAL "AMD")
    # Detect GPU architecture if not specified
    if(NOT GPUARCH)
        execute_process(
            COMMAND bash -c "rocminfo | grep -m 1 -E 'gfx[^0]{1}' | sed -e 's/ *Name: *//'"
            OUTPUT_VARIABLE GPUARCH
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
        )
        if(NOT GPUARCH)
            set(GPUARCH "gfx942")
            message(WARNING "Could not detect GPU architecture, defaulting to ${GPUARCH}")
        endif()
        # Cache the detected architecture
        set(GPUARCH "${GPUARCH}" CACHE STRING "GPU architecture" FORCE)
    endif()
    message(STATUS "GPU Architecture: ${GPUARCH}")
    
    find_program(HIPCC hipcc REQUIRED)
    set(GPU_COMPILER ${HIPCC})
    set(GPU_FLAGS "-DUSEHIP --offload-arch=${GPUARCH}")
    set(GPU_ANALYZE_FLAGS "-Rpass-analysis=kernel-resource-usage")
    set(GPU_TEST_FLAGS "-G -ggdb")
    
    # Note: MM_ENABLE_HIP is passed only to GPU sources and files that need it,
    # not globally, to avoid SSE files trying to include hip_runtime.h
    
    # Find HIP runtime library (required)
    find_library(HIP_RT_LIB amdhip64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib REQUIRED)
    set(GPU_LIBS ${HIP_RT_LIB})
    
    # Find ROCm profiling libraries (optional)
    find_library(ROCTX_LIB roctx64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib)
    find_library(ROCTRACER_LIB roctracer64 HINTS ${ROCM_PATH}/lib /opt/rocm/lib)
    if(ROCTX_LIB AND ROCTRACER_LIB)
        list(APPEND GPU_LIBS ${ROCTX_LIB} ${ROCTRACER_LIB})
        message(STATUS "Found ROCm profiling libraries")
    else()
        message(STATUS "ROCm profiling libraries not found (optional)")
    endif()
elseif(GPU STREQUAL "NONE")
    message(STATUS "Building CPU-only version (no GPU support)")
    set(GPU_COMPILER ${CMAKE_C_COMPILER})
    set(GPU_FLAGS "")
    set(GPU_LIBS "")
else()
    message(FATAL_ERROR "Invalid GPU option: ${GPU}. Must be AMD or NONE")
endif()

# Add analyze/verbose flags if needed
if(DEBUG_MODE STREQUAL "analyze" OR DEBUG_MODE STREQUAL "verbose")
    set(GPU_FLAGS "${GPU_FLAGS} ${GPU_ANALYZE_FLAGS}")
endif()
if(DEBUG_MODE STREQUAL "verbose")
    set(GPU_FLAGS "${GPU_FLAGS} ${GPU_TEST_FLAGS}")
endif()

# Include directories (will be set per-target for better encapsulation)

# Core source files (common/shared sources)
set(CORE_SOURCES
    minimap2/src/kthread.c
    minimap2/src/kalloc.c
    minimap2/src/misc.c
    minimap2/src/bseq.c
    minimap2/src/options.c
    minimap2/src/index.c
    minimap2/src/map.c
    minimap2/src/format.c
    minimap2/src/pe.c
    minimap2/src/esterr.c
    minimap2/src/splitidx.c
)

# Seeding stage sources
set(SEED_SOURCES
    minimap2/seed/src/seed.c
    minimap2/seed/src/sketch.c
    minimap2/seed/src/sdust.c
)

# Chaining stage sources
set(CHAIN_SOURCES
    minimap2/chain/src/lchain.c
    minimap2/chain/src/hit.c
)

# Alignment stage sources
set(ALIGN_SOURCES
    minimap2/align/src/align.c
)

# GPU source files
set(GPU_OBJECTS "")

# Compile GPU sources (only if GPU support is enabled)
if(GPU STREQUAL "AMD")
    # Chain GPU sources (.cu files)
    file(GLOB GPU_SOURCES_CHAIN "minimap2/chain/src/gpu/*.cu")
    
    # Alignment GPU sources (.cpp files for HIP kernels)
    file(GLOB GPU_SOURCES_ALIGN "minimap2/align/src/gpu/*.cpp")
    
    # Combine all GPU sources
    set(GPU_SOURCES ${GPU_SOURCES_CHAIN} ${GPU_SOURCES_ALIGN})
    
    # Add debug.c if debug mode is analyze or verbose
    if(DEBUG_MODE STREQUAL "analyze" OR DEBUG_MODE STREQUAL "verbose")
        list(APPEND GPU_SOURCES "${CMAKE_SOURCE_DIR}/minimap2/chain/src/gpu/debug.c")
        message(STATUS "GPU debug support enabled (including debug.c)")
    endif()
    
    foreach(GPU_SRC ${GPU_SOURCES})
        get_filename_component(GPU_OBJ_NAME ${GPU_SRC} NAME_WE)
        set(GPU_OBJ ${CMAKE_CURRENT_BINARY_DIR}/${GPU_OBJ_NAME}.o)
        
        # Separate CMAKE_C_FLAGS into a list to avoid space issues
        separate_arguments(C_FLAGS_LIST UNIX_COMMAND "${CMAKE_C_FLAGS}")
        
        add_custom_command(
            OUTPUT ${GPU_OBJ}
            COMMAND ${GPU_COMPILER} -c ${GPU_FLAGS} ${C_FLAGS_LIST} -fPIC 
                    -DHAVE_KALLOC -DMM_ENABLE_HIP ${CONFIG_DEFS}
                    -I${CMAKE_SOURCE_DIR}/minimap2/include/ 
                    -I${CMAKE_SOURCE_DIR}/minimap2/src
                    -I${CMAKE_SOURCE_DIR}/minimap2/seed/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/chain/include
                    -I${CMAKE_SOURCE_DIR}/minimap2/chain/include/gpu
                    -I${CMAKE_SOURCE_DIR}/minimap2/align/include
                    -I${CMAKE_SOURCE_DIR}/cJSON
                    ${GPU_SRC} -o ${GPU_OBJ}
            DEPENDS ${GPU_SRC}
            COMMENT "Compiling GPU source ${GPU_SRC}"
            VERBATIM
        )
        list(APPEND GPU_OBJECTS ${GPU_OBJ})
    endforeach()
endif()

# cJSON library
add_library(cjson OBJECT cJSON/cJSON.c)
target_include_directories(cjson PRIVATE ${CMAKE_SOURCE_DIR})

# KSW2 SSE sources with architecture-specific flags
# Set common include directories for KSW2 sources
set(KSW2_INCLUDE_DIRS 
    ${CMAKE_SOURCE_DIR}/minimap2/include/
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
)

if(SSE2_ONLY)
        # SSE2 only versions
        add_library(ksw2_extz2_sse OBJECT minimap2/align/src/ksw2_extz2_sse.c)
        target_compile_options(ksw2_extz2_sse PRIVATE -msse2)
        target_include_directories(ksw2_extz2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_extd2_sse OBJECT minimap2/align/src/ksw2_extd2_sse.c)
        target_compile_options(ksw2_extd2_sse PRIVATE -msse2)
        target_include_directories(ksw2_extd2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_exts2_sse OBJECT minimap2/align/src/ksw2_exts2_sse.c)
        target_compile_options(ksw2_exts2_sse PRIVATE -msse2)
        target_include_directories(ksw2_exts2_sse PRIVATE ${KSW2_INCLUDE_DIRS})
        
        set(KSW2_OBJECTS 
            $<TARGET_OBJECTS:ksw2_extz2_sse>
            $<TARGET_OBJECTS:ksw2_extd2_sse>
            $<TARGET_OBJECTS:ksw2_exts2_sse>
        )
        
        # ksw2_ll_sse with SSE2
        add_library(ksw2_ll_sse OBJECT minimap2/align/src/ksw2_ll_sse.c)
        target_compile_options(ksw2_ll_sse PRIVATE -msse2)
        target_include_directories(ksw2_ll_sse PRIVATE ${KSW2_INCLUDE_DIRS})
        list(APPEND KSW2_OBJECTS $<TARGET_OBJECTS:ksw2_ll_sse>)
else()
    # CPU dispatch with SSE2 and SSE4.1 versions
        # SSE4.1 versions
        add_library(ksw2_extz2_sse41 OBJECT minimap2/align/src/ksw2_extz2_sse.c)
        target_compile_options(ksw2_extz2_sse41 PRIVATE -msse4.1)
        target_compile_definitions(ksw2_extz2_sse41 PRIVATE KSW_CPU_DISPATCH)
        target_include_directories(ksw2_extz2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_extd2_sse41 OBJECT minimap2/align/src/ksw2_extd2_sse.c)
        target_compile_options(ksw2_extd2_sse41 PRIVATE -msse4.1)
        target_compile_definitions(ksw2_extd2_sse41 PRIVATE KSW_CPU_DISPATCH)
        target_include_directories(ksw2_extd2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_exts2_sse41 OBJECT minimap2/align/src/ksw2_exts2_sse.c)
        target_compile_options(ksw2_exts2_sse41 PRIVATE -msse4.1)
        target_compile_definitions(ksw2_exts2_sse41 PRIVATE KSW_CPU_DISPATCH)
        target_include_directories(ksw2_exts2_sse41 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        # SSE2 versions
        add_library(ksw2_extz2_sse2 OBJECT minimap2/align/src/ksw2_extz2_sse.c)
        target_compile_options(ksw2_extz2_sse2 PRIVATE -msse2 -mno-sse4.1)
        target_compile_definitions(ksw2_extz2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
        target_include_directories(ksw2_extz2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_extd2_sse2 OBJECT minimap2/align/src/ksw2_extd2_sse.c)
        target_compile_options(ksw2_extd2_sse2 PRIVATE -msse2 -mno-sse4.1)
        target_compile_definitions(ksw2_extd2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
        target_include_directories(ksw2_extd2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        add_library(ksw2_exts2_sse2 OBJECT minimap2/align/src/ksw2_exts2_sse.c)
        target_compile_options(ksw2_exts2_sse2 PRIVATE -msse2 -mno-sse4.1)
        target_compile_definitions(ksw2_exts2_sse2 PRIVATE KSW_CPU_DISPATCH KSW_SSE2_ONLY)
        target_include_directories(ksw2_exts2_sse2 PRIVATE ${KSW2_INCLUDE_DIRS})
        
        # Dispatch object
        add_library(ksw2_dispatch OBJECT minimap2/align/src/ksw2_dispatch.c)
        target_compile_options(ksw2_dispatch PRIVATE -msse4.1)
        target_compile_definitions(ksw2_dispatch PRIVATE KSW_CPU_DISPATCH)
        target_include_directories(ksw2_dispatch PRIVATE ${KSW2_INCLUDE_DIRS})
        
        set(KSW2_OBJECTS 
            $<TARGET_OBJECTS:ksw2_extz2_sse41>
            $<TARGET_OBJECTS:ksw2_extd2_sse41>
            $<TARGET_OBJECTS:ksw2_exts2_sse41>
            $<TARGET_OBJECTS:ksw2_extz2_sse2>
            $<TARGET_OBJECTS:ksw2_extd2_sse2>
            $<TARGET_OBJECTS:ksw2_exts2_sse2>
            $<TARGET_OBJECTS:ksw2_dispatch>
        )
        
        # ksw2_ll_sse with SSE2
        add_library(ksw2_ll_sse OBJECT minimap2/align/src/ksw2_ll_sse.c)
        target_compile_options(ksw2_ll_sse PRIVATE -msse2)
        target_include_directories(ksw2_ll_sse PRIVATE ${KSW2_INCLUDE_DIRS})
        list(APPEND KSW2_OBJECTS $<TARGET_OBJECTS:ksw2_ll_sse>)
endif()
# Note: SSE2/SSE4.1 CPU dispatch is the default

# Build libminimap2.a
add_library(minimap2 STATIC 
    ${CORE_SOURCES}
    ${SEED_SOURCES}
    ${CHAIN_SOURCES}
    ${ALIGN_SOURCES}
    ${KSW2_OBJECTS}
    $<TARGET_OBJECTS:cjson>
    ${GPU_OBJECTS}
)

set_target_properties(minimap2 PROPERTIES 
    PUBLIC_HEADER minimap2/include/minimap2/minimap.h
)
target_include_directories(minimap2 
    PUBLIC 
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include/>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/minimap2>
    PRIVATE
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/seed/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/seed/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/chain/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/chain/include/gpu>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/chain/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/align/include>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/minimap2/align/src>
        $<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/cJSON>
        $<$<STREQUAL:${GPU},AMD>:${ROCM_PATH}/include>
)
target_link_libraries(minimap2 PUBLIC ZLIB::ZLIB Threads::Threads m ${GPU_LIBS})

# Add USE_GPU_ALIGNMENT for GPU builds - this doesn't require HIP headers
if(GPU STREQUAL "AMD")
    target_compile_definitions(minimap2 PRIVATE USE_GPU_ALIGNMENT)
endif()

# Main executable
add_executable(minimap2_tool minimap2/src/main.c)
if(SUFFIX)
    set_target_properties(minimap2_tool PROPERTIES OUTPUT_NAME minimap2${SUFFIX})
else()
    set_target_properties(minimap2_tool PROPERTIES OUTPUT_NAME minimap2)
endif()
target_include_directories(minimap2_tool PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include/
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
)
target_link_libraries(minimap2_tool PRIVATE minimap2)
if(GPU STREQUAL "AMD")
    target_link_libraries(minimap2_tool PRIVATE stdc++)
endif()

# Extra programs
if(BUILD_EXTRA)
    # minimap2-lite
    add_executable(minimap2-lite minimap2/src/example.c)
    target_link_libraries(minimap2-lite PRIVATE minimap2)
    if(GPU STREQUAL "AMD")
        target_link_libraries(minimap2-lite PRIVATE stdc++)
    endif()
    
    # sdust
    add_executable(sdust minimap2/seed/src/sdust.c)
    target_sources(sdust PRIVATE minimap2/src/kalloc.c)
    target_compile_definitions(sdust PRIVATE _SDUST_MAIN)
    target_include_directories(sdust PRIVATE 
        ${CMAKE_SOURCE_DIR}/minimap2/src
        ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    )
    target_link_libraries(sdust PRIVATE ZLIB::ZLIB)
endif()

# Install targets
include(GNUInstallDirs)

# Documentation (man page)
install(FILES minimap2.1
    DESTINATION ${CMAKE_INSTALL_MANDIR}/man1
)

# Install documentation
install(FILES README.md LICENSE.txt NEWS.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
    COMPONENT Documentation
)

# Install CMake build documentation
install(FILES CMAKE_BUILD.md
    DESTINATION ${CMAKE_INSTALL_DOCDIR}
    COMPONENT Documentation
)

# ============================================================================
# CMake Package Configuration (for find_package support)
# ============================================================================
include(CMakePackageConfigHelpers)

# Export targets - library
install(TARGETS minimap2
    EXPORT minimap2Targets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/minimap2
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/minimap2
)

# Export targets - main executable
install(TARGETS minimap2_tool
    EXPORT minimap2Targets
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# Export targets - extra programs (if built)
if(BUILD_EXTRA)
    install(TARGETS minimap2-lite sdust
        EXPORT minimap2Targets
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()

# Generate and install package config files
configure_package_config_file(
    "${CMAKE_SOURCE_DIR}/cmake/minimap2Config.cmake.in"
    "${CMAKE_BINARY_DIR}/minimap2Config.cmake"
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
)

write_basic_package_version_file(
    "${CMAKE_BINARY_DIR}/minimap2ConfigVersion.cmake"
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(EXPORT minimap2Targets
    FILE minimap2Targets.cmake
    NAMESPACE minimap2::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
)

install(FILES
    "${CMAKE_BINARY_DIR}/minimap2Config.cmake"
    "${CMAKE_BINARY_DIR}/minimap2ConfigVersion.cmake"
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/minimap2
)

# Print configuration summary
message(STATUS "=== minimap2 Build Configuration ===")
message(STATUS "GPU Backend: ${GPU}")
if(GPU STREQUAL "AMD")
    message(STATUS "GPU Architecture: ${GPUARCH}")
endif()
message(STATUS "Debug Mode: ${DEBUG_MODE}")
message(STATUS "SSE2 Only: ${SSE2_ONLY}")
message(STATUS "AddressSanitizer: ${ENABLE_ASAN}")
message(STATUS "ThreadSanitizer: ${ENABLE_TSAN}")
message(STATUS "Build Extra: ${BUILD_EXTRA}")
message(STATUS "Build Testing: ${BUILD_TESTING}")
message(STATUS "Build CLI Tools: ${BUILD_CLI_TOOLS}")

# Testing support
if(BUILD_TESTING)
    enable_testing()
    
    # Fetch Google Test
    include(FetchContent)
    FetchContent_Declare(
        googletest
        GIT_REPOSITORY https://github.com/google/googletest.git
        GIT_TAG v1.15.2
    )
    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    
    # Add test subdirectory
    add_subdirectory(tests)
endif()

# CLI tools for staged mapping (independent of testing)
if(BUILD_CLI_TOOLS)
    add_subdirectory(cli)
endif()
