#include <unity.h>

#include "logos/SipHash.h"

using namespace logos;

static const uint8_t kKey[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

void setUp() {}
void tearDown() {}

// Reference vectors from the SipHash paper / reference implementation
// (key = 00..0f, message = 00 01 02 .. len-1).
static void test_empty_message() {
  TEST_ASSERT_TRUE(siphash24(kKey, nullptr, 0) == 0x726fdb47dd0e0e31ULL);
}

static void test_paper_example_15_bytes() {
  uint8_t msg[15];
  for (int i = 0; i < 15; ++i) msg[i] = static_cast<uint8_t>(i);
  TEST_ASSERT_TRUE(siphash24(kKey, msg, sizeof(msg)) == 0xa129ca6149be45e5ULL);
}

static void test_key_changes_output() {
  uint8_t key2[16];
  for (int i = 0; i < 16; ++i) key2[i] = kKey[i];
  key2[0] ^= 1;
  uint8_t msg[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  TEST_ASSERT_FALSE(siphash24(kKey, msg, 8) == siphash24(key2, msg, 8));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_empty_message);
  RUN_TEST(test_paper_example_15_bytes);
  RUN_TEST(test_key_changes_output);
  return UNITY_END();
}
