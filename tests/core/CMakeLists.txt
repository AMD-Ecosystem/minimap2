# Core minimap2 functionality tests

# Test for basic data structures and utilities
add_executable(test_core_basics
    test_mm128.cpp
    test_kalloc.cpp
    test_map_seed.cpp
    test_map_chain.cpp
    test_map_align.cpp
)

target_link_libraries(test_core_basics
    PRIVATE
    minimap2_lib
    GTest::gtest_main
)

target_include_directories(test_core_basics PRIVATE
    ${CMAKE_SOURCE_DIR}
    ${CMAKE_SOURCE_DIR}/cJSON
)

# Discover tests
include(GoogleTest)
gtest_discover_tests(test_core_basics)
