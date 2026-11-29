#include <math.h>
#include <unity.h>

#include "logos/Identity.h"

using namespace logos;

void setUp() {}
void tearDown() {}

static void test_whoami_deterministic_and_nonzero() {
  const uint8_t uid[16] = {0xDE, 0xAD, 0xBE, 0xEF, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  const uint16_t a = whoamiFromUid(uid, sizeof(uid));
  TEST_ASSERT_EQUAL_UINT16(a, whoamiFromUid(uid, sizeof(uid)));
  TEST_ASSERT_NOT_EQUAL(0, a);

  uint8_t other[16];
  for (int i = 0; i < 16; ++i) other[i] = uid[i];
  other[15] ^= 1;
  TEST_ASSERT_NOT_EQUAL(a, whoamiFromUid(other, sizeof(other)));
}

static void test_default_base_range_is_centered() {
  Config cfg;  // 136.1 Hz, +-10 % spread, 1000 slots
  TEST_ASSERT_FLOAT_WITHIN(1e-6, 136.1, cfg.commonBaseHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-5, 27.22, cfg.spreadHz);
  double minHz = 1e9, maxHz = -1e9, sum = 0;
  for (uint32_t id = 1; id <= 0xFFFF; ++id) {
    const float b = baseHzForWhoami(cfg, static_cast<uint16_t>(id));
    if (b < minHz) minHz = b;
    if (b > maxHz) maxHz = b;
    sum += b;
  }
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 122.49, minHz);              // base - 10 %
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 149.71 - 0.02722, maxHz);    // base + 10 % - one step
  TEST_ASSERT_FLOAT_WITHIN(0.03, 136.1, sum / 0xFFFF);
}

static void test_every_slot_reachable() {
  Config cfg;
  static bool seen[1000];
  for (uint32_t id = 1; id <= 0xFFFF; ++id) {
    seen[slotForWhoami(cfg, static_cast<uint16_t>(id))] = true;
  }
  for (int s = 0; s < 1000; ++s) {
    TEST_ASSERT_TRUE(seen[s]);
  }
}

static void test_step_is_spread_over_slots() {
  Config cfg;
  cfg.commonBaseHz = 100.0f;
  cfg.spreadHz = 1.0f;
  cfg.slots = 10;
  // slot = id*10 >> 16; id 0x8000 -> slot 5 -> exactly the common base
  TEST_ASSERT_FLOAT_WITHIN(1e-5, 100.0, baseHzForWhoami(cfg, 0x8000));
  TEST_ASSERT_FLOAT_WITHIN(1e-5, 99.5, baseHzForWhoami(cfg, 1));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_whoami_deterministic_and_nonzero);
  RUN_TEST(test_default_base_range_is_centered);
  RUN_TEST(test_every_slot_reachable);
  RUN_TEST(test_step_is_spread_over_slots);
  return UNITY_END();
}
