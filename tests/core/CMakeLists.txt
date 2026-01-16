# Core minimap2 functionality tests

# Test for basic data structures and utilities
# Test data is loaded from JSON and FASTA files in test_suite/*/expected/ and test_suite/original/
add_executable(test_core
    test_kalloc.cpp
    test_map_seed.cpp
    test_map_chain.cpp
    test_map_align.cpp
    test_map.cpp
    test_data_loader.cpp
    test_json_loader.cpp
)

target_link_libraries(test_core
    PRIVATE
    minimap2
    GTest::gtest_main
)

target_include_directories(test_core PRIVATE
    ${CMAKE_SOURCE_DIR}/minimap2/include/minimap2
    ${CMAKE_SOURCE_DIR}/minimap2/src
    ${CMAKE_SOURCE_DIR}/minimap2/seed/include
    ${CMAKE_SOURCE_DIR}/minimap2/chain/include
    ${CMAKE_SOURCE_DIR}/minimap2/align/include
    ${CMAKE_SOURCE_DIR}/cJSON
)

# Set directories for tests - test data is now in test_suite/*/expected/
target_compile_definitions(test_core PRIVATE
    TEST_SUITE_DIR="${CMAKE_SOURCE_DIR}/test_suite"
)

# Discover tests
include(GoogleTest)
gtest_discover_tests(test_core
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    DISCOVERY_TIMEOUT 60
    NO_PRETTY_VALUES
)
