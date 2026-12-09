/**
 * @file
 *
 * The default allocator.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>

#include <ghoti.io/bridge-tang-wasm/bridge-tang-wasm.h>

#include <ghoti.io/cutil/allocator.h>

TEST(Allocator, DefaultIsCutilsDefault) {
  ASSERT_NE(gbtw_allocator_default(), nullptr);
  EXPECT_EQ(gbtw_allocator_default(), gcu_allocator_default());
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
