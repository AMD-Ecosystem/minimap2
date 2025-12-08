// Unit tests for mm128_t data structure
#include <gtest/gtest.h>

extern "C" {
#include "minimap.h"
}

// Test mm128_t basic structure
TEST(MM128Test, StructureSize) {
    // mm128_t should be 16 bytes (128 bits)
    EXPECT_EQ(sizeof(mm128_t), 16);
}

TEST(MM128Test, InitializeValues) {
    mm128_t val;
    val.x = 0x123456789ABCDEF0ULL;
    val.y = 0xFEDCBA9876543210ULL;
    
    EXPECT_EQ(val.x, 0x123456789ABCDEF0ULL);
    EXPECT_EQ(val.y, 0xFEDCBA9876543210ULL);
}

TEST(MM128Test, ArrayAllocation) {
    mm128_v vec;
    vec.n = 0;
    vec.m = 10;
    vec.a = (mm128_t*)malloc(vec.m * sizeof(mm128_t));
    
    ASSERT_NE(vec.a, nullptr);
    EXPECT_EQ(vec.n, 0);
    EXPECT_EQ(vec.m, 10);
    
    // Add some elements
    for (size_t i = 0; i < 5; ++i) {
        vec.a[vec.n].x = i;
        vec.a[vec.n].y = i * 2;
        vec.n++;
    }
    
    EXPECT_EQ(vec.n, 5);
    EXPECT_EQ(vec.a[0].x, 0);
    EXPECT_EQ(vec.a[0].y, 0);
    EXPECT_EQ(vec.a[4].x, 4);
    EXPECT_EQ(vec.a[4].y, 8);
    
    free(vec.a);
}

TEST(MM128Test, CompareValues) {
    mm128_t a, b;
    
    // Test equality
    a.x = 100;
    a.y = 200;
    b.x = 100;
    b.y = 200;
    
    EXPECT_EQ(a.x, b.x);
    EXPECT_EQ(a.y, b.y);
    
    // Test inequality
    b.y = 300;
    EXPECT_NE(a.y, b.y);
}

TEST(MM128Test, ZeroInitialization) {
    mm128_t val = {0, 0};
    
    EXPECT_EQ(val.x, 0);
    EXPECT_EQ(val.y, 0);
}
