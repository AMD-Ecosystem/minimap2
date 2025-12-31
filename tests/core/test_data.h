/**
 * Test data aggregation for mapping pipeline tests.
 * 
 * This file provides access to test data loaded from JSON files at runtime.
 * Test data is stored in the test_data/ directory as JSON files.
 * 
 * To add a new test data:
 *   1. Create a new JSON file in test_data/ directory following the schema
 *   2. The test data will be automatically loaded at runtime
 */
#ifndef TEST_DATA_H
#define TEST_DATA_H

#include "test_data_types.h"
#include "test_data_loader.h"
#include <vector>

// ============================================================================
// Runtime test data access
// ============================================================================

/**
 * Get all test data loaded from JSON files.
 * Returns pointers to MappingTestData structures.
 */
inline std::vector<const MappingTestData*> getAllTestData() {
    TestDataRegistry& registry = TestDataRegistry::getInstance();
    registry.loadAll();
    return registry.getMappingTestDataPointers();
}

#endif // TEST_DATA_H
