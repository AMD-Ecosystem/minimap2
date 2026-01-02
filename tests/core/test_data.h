/**
 * Test data aggregation for mapping pipeline tests.
 *
 * Test data is loaded from JSON files in test_suite/<category>/expected/ referencing FASTA files in test_suite/original/.
 * No C++ header editing is needed to add new test data.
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
