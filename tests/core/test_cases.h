/**
 * Test case aggregation for mapping pipeline tests.
 * 
 * This file includes all individual test cases and aggregates them into
 * the ALL_TEST_CASES array for parameterized testing.
 * 
 * To add a new test case:
 *   1. Create a new test_case_*.h file with sequences and expected values
 *   2. Include it below
 *   3. Add the test case pointer to ALL_TEST_CASES array
 */
#ifndef TEST_CASES_H
#define TEST_CASES_H

#include "test_case_types.h"

// ============================================================================
// Include all test case definitions
// ============================================================================

#include "mt_human_orang/test_case.h"
// Add more test case includes here:
// #include "another_case/test_case.h"

// ============================================================================
// Array of all test cases (for parameterized testing)
// ============================================================================

static const MappingTestCase* ALL_TEST_CASES[] = {
    &MT_HUMAN_VS_ORANG,
    // Add more test cases here:
    // &ANOTHER_TEST_CASE,
};

static const size_t NUM_TEST_CASES = sizeof(ALL_TEST_CASES) / sizeof(ALL_TEST_CASES[0]);

#endif // TEST_CASES_H
