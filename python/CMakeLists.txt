# Python bindings for minimap2 (mappy module)
#
# Build with:
#   cmake -B build -DBUILD_PYTHON=ON
#   cmake --build build --target mappy
#
# Install with:
#   cmake --install build --component python
#
# Or use pip:
#   pip install .

cmake_minimum_required(VERSION 3.18)

# Find Python and required components
find_package(Python3 REQUIRED COMPONENTS Interpreter Development.Module)

# Find Cython
find_program(CYTHON_EXECUTABLE NAMES cython cython3 REQUIRED)
message(STATUS "Found Cython: ${CYTHON_EXECUTABLE}")

# Get Cython version
execute_process(
    COMMAND ${CYTHON_EXECUTABLE} --version
    OUTPUT_VARIABLE CYTHON_VERSION_OUTPUT
    ERROR_VARIABLE CYTHON_VERSION_OUTPUT
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
message(STATUS "Cython version: ${CYTHON_VERSION_OUTPUT}")

# Generate C source from Cython .pyx file
set(MAPPY_PYX "${CMAKE_CURRENT_SOURCE_DIR}/mappy.pyx")
set(MAPPY_C "${CMAKE_CURRENT_BINARY_DIR}/mappy.c")

add_custom_command(
    OUTPUT ${MAPPY_C}
    COMMAND ${CYTHON_EXECUTABLE} -3 -o ${MAPPY_C} ${MAPPY_PYX}
    DEPENDS 
        ${MAPPY_PYX}
        ${CMAKE_CURRENT_SOURCE_DIR}/cmappy.pxd
        ${CMAKE_CURRENT_SOURCE_DIR}/cmappy.h
    COMMENT "Generating mappy.c from mappy.pyx with Cython"
    VERBATIM
)

# Create Python extension module
Python3_add_library(mappy MODULE
    ${MAPPY_C}
    ${CMAKE_SOURCE_DIR}/minimap2/src/map.c
    ${CMAKE_SOURCE_DIR}/minimap2/src/format.c
    ${CMAKE_SOURCE_DIR}/minimap2/src/splitidx.c
)

# Include directories
target_include_directories(mappy PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include
    ${CMAKE_SOURCE_DIR}/minimap2/core/include
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/cJSON
    ${CMAKE_CURRENT_SOURCE_DIR}
)

# Compile definitions
target_compile_definitions(mappy PRIVATE HAVE_KALLOC)

# Link against component static libraries (order matters for static linking)
target_link_libraries(mappy PRIVATE
    mm2_align
    mm2_chain
    mm2_seed
    mm2_core
    cjson
    ZLIB::ZLIB
    Threads::Threads
    m
)

# GPU-specific linking
if(GPU STREQUAL "AMD")
    target_link_libraries(mappy PRIVATE ${GPU_LIBS})
    # Set rpath for HIP runtime
    set_target_properties(mappy PROPERTIES
        BUILD_RPATH "${ROCM_PATH}/lib"
        INSTALL_RPATH "${ROCM_PATH}/lib"
    )
elseif(GPU STREQUAL "NVIDIA")
    target_link_libraries(mappy PRIVATE ${GPU_LIBS})
    set_target_properties(mappy PROPERTIES
        BUILD_RPATH "${CUDA_PATH}/lib64"
        INSTALL_RPATH "${CUDA_PATH}/lib64"
    )
endif()

# C++ standard library (needed for GPU code)
if(NOT GPU STREQUAL "NONE")
    target_link_libraries(mappy PRIVATE stdc++)
endif()

# Set output name (without 'lib' prefix)
set_target_properties(mappy PROPERTIES
    PREFIX ""
    OUTPUT_NAME "mappy"
)

# Optimization flags
target_compile_options(mappy PRIVATE -O3)

# Get Python extension suffix for this platform
execute_process(
    COMMAND ${Python3_EXECUTABLE} -c "import sysconfig; print(sysconfig.get_config_var('EXT_SUFFIX'))"
    OUTPUT_VARIABLE PYTHON_EXT_SUFFIX
    OUTPUT_STRIP_TRAILING_WHITESPACE
)
set_target_properties(mappy PROPERTIES SUFFIX "${PYTHON_EXT_SUFFIX}")

message(STATUS "Python extension suffix: ${PYTHON_EXT_SUFFIX}")

# Install the Python module
# Use CMAKE_INSTALL_PREFIX for wheel building compatibility
install(TARGETS mappy
    LIBRARY DESTINATION .
    COMPONENT python
)

# Install the minimap2.py script
install(PROGRAMS ${CMAKE_CURRENT_SOURCE_DIR}/minimap2.py
    DESTINATION "${CMAKE_INSTALL_BINDIR}"
    COMPONENT python
    OPTIONAL
)

# Copy module to source directory for development (optional target)
add_custom_target(mappy_inplace
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mappy> ${CMAKE_SOURCE_DIR}/
    DEPENDS mappy
    COMMENT "Copying mappy module to source directory for development"
)
