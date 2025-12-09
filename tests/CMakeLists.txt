# Unit tests for minimap2

# Core functionality tests
add_subdirectory(core)

# GPU tests (only if GPU support is enabled)
if(GPU STREQUAL "AMD")
    add_subdirectory(gpu)
endif()
