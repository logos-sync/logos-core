#include <math.h>
#include <string.h>
#include <unity.h>

#include "logos/Wire.h"

using namespace logos;

static uint8_t kKey[16] = {0x10, 0x32, 0x54, 0x76, 0x98, 0xba, 0xdc, 0xfe, 1, 2, 3, 4, 5, 6, 7, 8};

void setUp() {}
void tearDown() {}

static Packet samplePacket() {
  Packet p;
  p.flags = kFlagJoining;
  p.whoami = 0xBEEF;
  p.seq = 123456789u;
  p.baseHz = 47.31f;
  p.targetHz = 50.02f;
  p.rateHz = 49.5f;
  p.rampRemainingMs = 640;
  p.phase = (static_cast<Phase>(4000000000u) << 32) | 0x12345678u;
  return p;
}

static void test_roundtrip() {
  uint8_t buf[64];
  const Packet in = samplePacket();
  TEST_ASSERT_EQUAL_UINT32(kPacketLen, encodePacket(in, 7, kKey, buf, sizeof(buf)));

  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kPacketLen, 7, kKey, out)));
  TEST_ASSERT_EQUAL_UINT8(in.flags, out.flags);
  TEST_ASSERT_EQUAL_UINT16(in.whoami, out.whoami);
  TEST_ASSERT_EQUAL_UINT32(in.seq, out.seq);
  TEST_ASSERT_EQUAL_FLOAT(in.baseHz, out.baseHz);
  TEST_ASSERT_EQUAL_FLOAT(in.targetHz, out.targetHz);
  TEST_ASSERT_EQUAL_FLOAT(in.rateHz, out.rateHz);
  TEST_ASSERT_EQUAL_UINT16(in.rampRemainingMs, out.rampRemainingMs);
  // Phase travels as Q32.16: whole cycles exact, fraction to 1/65536 cycle.
  TEST_ASSERT_EQUAL_UINT32(phaseWholeCycles(in.phase), phaseWholeCycles(out.phase));
  TEST_ASSERT_TRUE(fabs(phaseDiffCycles(in.phase, out.phase)) < 1.0 / 65536.0);
}

static void test_layout_is_little_endian() {
  uint8_t buf[64];
  Packet p = samplePacket();
  encodePacket(p, 7, kKey, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT8(kProtocolVersion, buf[0]);
  TEST_ASSERT_EQUAL_UINT8(7, buf[1]);
  TEST_ASSERT_EQUAL_UINT8(kFlagJoining, buf[2]);
  TEST_ASSERT_EQUAL_UINT8(0xEF, buf[3]);
  TEST_ASSERT_EQUAL_UINT8(0xBE, buf[4]);
}

static void test_any_bit_flip_is_rejected() {
  uint8_t buf[64];
  encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf));
  for (size_t byte = 0; byte < kPacketLen; ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t copy[64];
      memcpy(copy, buf, kPacketLen);
      copy[byte] ^= static_cast<uint8_t>(1 << bit);
      Packet out;
      TEST_ASSERT_TRUE(decodePacket(copy, kPacketLen, 7, kKey, out) != DecodeResult::Ok);
    }
  }
}

static void test_wrong_key_network_version_length() {
  uint8_t buf[64];
  encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf));
  Packet out;

  uint8_t otherKey[16];
  memcpy(otherKey, kKey, 16);
  otherKey[15] ^= 0x80;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadMac), static_cast<int>(decodePacket(buf, kPacketLen, 7, otherKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::WrongNetwork), static_cast<int>(decodePacket(buf, kPacketLen, 8, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, kPacketLen - 1, 7, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, 0, 7, kKey, out)));
  buf[0] = kProtocolVersion + 1;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadVersion), static_cast<int>(decodePacket(buf, kPacketLen, 7, kKey, out)));
}

static void test_non_finite_rate_rejected_even_if_signed() {
  uint8_t buf[64];
  Packet p = samplePacket();
  p.rateHz = NAN;
  encodePacket(p, 7, kKey, buf, sizeof(buf));
  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadValue), static_cast<int>(decodePacket(buf, kPacketLen, 7, kKey, out)));
}

static void test_small_buffer() {
  uint8_t buf[kPacketLen - 1];
  TEST_ASSERT_EQUAL_UINT32(0, encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf)));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_roundtrip);
  RUN_TEST(test_layout_is_little_endian);
  RUN_TEST(test_any_bit_flip_is_rejected);
  RUN_TEST(test_wrong_key_network_version_length);
  RUN_TEST(test_non_finite_rate_rejected_even_if_signed);
  RUN_TEST(test_small_buffer);
  return UNITY_END();
}
