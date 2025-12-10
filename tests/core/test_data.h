/**
 * Test data aggregation for mapping pipeline tests.
 * 
 * This file includes all individual test data and aggregates them into
 * the ALL_TEST_DATA array for parameterized testing.
 * 
 * To add a new test data:
 *   1. Create a new test_data_*.h file with sequences and expected values
 *   2. Include it below
 *   3. Add the test data pointer to ALL_TEST_DATA array
 */
#ifndef TEST_DATA_H
#define TEST_DATA_H

#include "test_data_types.h"

// ============================================================================
// Include all test data definitions
// ============================================================================

#include "mt_human_orang/test_data.h"
// Add more test data includes here:
// #include "another_case/test_data.h"

// ============================================================================
// Array of all test data (for parameterized testing)
// ============================================================================

static const MappingTestData* ALL_TEST_DATA[] = {
    &MT_HUMAN_VS_ORANG,
    // Add more test data here:
    // &ANOTHER_TEST_DATA,
};

static const size_t NUM_TEST_DATA = sizeof(ALL_TEST_DATA) / sizeof(ALL_TEST_DATA[0]);

#endif // TEST_DATA_H
