/**
 * @file
 *
 * The version the library reports.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <gtest/gtest.h>

#include <ghoti.io/bridge-tang-wasm/bridge-tang-wasm.h>

#include <string>

TEST(Version, LinkedLibraryMatchesTheHeaders) {
  EXPECT_STREQ(gbtw_version_string(), GBTW_VERSION_STRING);
  EXPECT_EQ(gbtw_version_number(), GBTW_VERSION_NUMBER);
}

TEST(Version, NumberPacksOneBytePerComponent) {
  EXPECT_EQ(GBTW_MAKE_VERSION(1, 2, 3), 0x010203u);
  EXPECT_EQ(gbtw_version_number(),
      GBTW_MAKE_VERSION(GBTW_VERSION_MAJOR, GBTW_VERSION_MINOR,
          GBTW_VERSION_PATCH));
}

TEST(Version, StringBeginsWithTheNumericComponents) {
  const std::string numbers = std::to_string(GBTW_VERSION_MAJOR) + "." +
      std::to_string(GBTW_VERSION_MINOR) + "." +
      std::to_string(GBTW_VERSION_PATCH);
  EXPECT_EQ(std::string(gbtw_version_string()).rfind(numbers, 0), 0u);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
