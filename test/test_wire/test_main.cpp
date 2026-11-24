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
  p.relayCount = 2;
  p.relays[0].whoami = 0x1234;
  p.relays[0].ageUnits = 17;
  p.relays[0].info = 2 | kRelayPhase;
  p.relays[0].phaseOffset = -4096;
  p.relays[0].rateDiff = 321;
  p.relays[1].whoami = 0xA5A5;
  p.relays[1].ageUnits = 254;
  p.relays[1].info = kRelayLeft;
  p.relays[1].phaseOffset = 32767;
  p.relays[1].rateDiff = -32767;
  return p;
}

static const size_t kSampleLen = 38 + 2 * 8;

static void test_roundtrip() {
  uint8_t buf[kMaxPacketLen];
  const Packet in = samplePacket();
  TEST_ASSERT_EQUAL_UINT32(kSampleLen, packetLen(2));
  TEST_ASSERT_EQUAL_UINT32(kSampleLen, encodePacket(in, 7, kKey, buf, sizeof(buf)));

  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kSampleLen, 7, kKey, out)));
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

  TEST_ASSERT_EQUAL_UINT8(2, out.relayCount);
  for (int k = 0; k < 2; ++k) {
    TEST_ASSERT_EQUAL_UINT16(in.relays[k].whoami, out.relays[k].whoami);
    TEST_ASSERT_EQUAL_UINT8(in.relays[k].ageUnits, out.relays[k].ageUnits);
    TEST_ASSERT_EQUAL_UINT8(in.relays[k].info, out.relays[k].info);
    TEST_ASSERT_EQUAL_INT16(in.relays[k].phaseOffset, out.relays[k].phaseOffset);
    TEST_ASSERT_EQUAL_INT16(in.relays[k].rateDiff, out.relays[k].rateDiff);
  }
}

static void test_no_relays_is_minimum_length() {
  uint8_t buf[kMaxPacketLen];
  Packet in = samplePacket();
  in.relayCount = 0;
  TEST_ASSERT_EQUAL_UINT32(kMinPacketLen, encodePacket(in, 7, kKey, buf, sizeof(buf)));
  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kMinPacketLen, 7, kKey, out)));
  TEST_ASSERT_EQUAL_UINT8(0, out.relayCount);
}

static void test_too_many_relays_rejected_by_encoder() {
  uint8_t buf[kMaxPacketLen + 16];
  Packet in = samplePacket();
  in.relayCount = static_cast<uint8_t>(kMaxRelayEntries + 1);
  TEST_ASSERT_EQUAL_UINT32(0, encodePacket(in, 7, kKey, buf, sizeof(buf)));
}

static void test_relay_with_zero_whoami_dropped() {
  uint8_t buf[kMaxPacketLen];
  Packet in = samplePacket();
  in.relays[0].whoami = 0;
  encodePacket(in, 7, kKey, buf, sizeof(buf));
  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kSampleLen, 7, kKey, out)));
  TEST_ASSERT_EQUAL_UINT8(1, out.relayCount);
  TEST_ASSERT_EQUAL_UINT16(0xA5A5, out.relays[0].whoami);
}

static void test_layout_is_little_endian() {
  uint8_t buf[kMaxPacketLen];
  Packet p = samplePacket();
  encodePacket(p, 7, kKey, buf, sizeof(buf));
  TEST_ASSERT_EQUAL_UINT8(kProtocolVersion, buf[0]);
  TEST_ASSERT_EQUAL_UINT8(7, buf[1]);
  TEST_ASSERT_EQUAL_UINT8(kFlagJoining, buf[2]);
  TEST_ASSERT_EQUAL_UINT8(0xEF, buf[3]);
  TEST_ASSERT_EQUAL_UINT8(0xBE, buf[4]);
  // relay list: count, then 8-byte entries
  TEST_ASSERT_EQUAL_UINT8(2, buf[29]);
  TEST_ASSERT_EQUAL_UINT8(0x34, buf[30]);
  TEST_ASSERT_EQUAL_UINT8(0x12, buf[31]);
  TEST_ASSERT_EQUAL_UINT8(17, buf[32]);
  TEST_ASSERT_EQUAL_UINT8(2 | kRelayPhase, buf[33]);
  TEST_ASSERT_EQUAL_UINT8(0x00, buf[34]);  // -4096 = 0xF000
  TEST_ASSERT_EQUAL_UINT8(0xF0, buf[35]);
  TEST_ASSERT_EQUAL_UINT8(0x41, buf[36]);  // 321 = 0x0141
  TEST_ASSERT_EQUAL_UINT8(0x01, buf[37]);
}

static void test_any_bit_flip_is_rejected() {
  uint8_t buf[kMaxPacketLen];
  encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf));
  for (size_t byte = 0; byte < kSampleLen; ++byte) {
    for (int bit = 0; bit < 8; ++bit) {
      uint8_t copy[kMaxPacketLen];
      memcpy(copy, buf, kSampleLen);
      copy[byte] ^= static_cast<uint8_t>(1 << bit);
      Packet out;
      TEST_ASSERT_TRUE(decodePacket(copy, kSampleLen, 7, kKey, out) != DecodeResult::Ok);
    }
  }
}

static void test_wrong_key_network_version_length() {
  uint8_t buf[kMaxPacketLen];
  encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf));
  Packet out;

  uint8_t otherKey[16];
  memcpy(otherKey, kKey, 16);
  otherKey[15] ^= 0x80;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadMac), static_cast<int>(decodePacket(buf, kSampleLen, 7, otherKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::WrongNetwork), static_cast<int>(decodePacket(buf, kSampleLen, 8, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, kSampleLen - 1, 7, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, kSampleLen + 8, 7, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, kMinPacketLen - 1, 7, kKey, out)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadLength), static_cast<int>(decodePacket(buf, 0, 7, kKey, out)));
  buf[0] = kProtocolVersion + 1;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadVersion), static_cast<int>(decodePacket(buf, kSampleLen, 7, kKey, out)));
}

static void test_non_finite_rate_rejected_even_if_signed() {
  uint8_t buf[kMaxPacketLen];
  Packet p = samplePacket();
  p.rateHz = NAN;
  encodePacket(p, 7, kKey, buf, sizeof(buf));
  Packet out;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::BadValue), static_cast<int>(decodePacket(buf, kSampleLen, 7, kKey, out)));
}

static void test_small_buffer() {
  uint8_t buf[kSampleLen - 1];
  TEST_ASSERT_EQUAL_UINT32(0, encodePacket(samplePacket(), 7, kKey, buf, sizeof(buf)));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_roundtrip);
  RUN_TEST(test_no_relays_is_minimum_length);
  RUN_TEST(test_too_many_relays_rejected_by_encoder);
  RUN_TEST(test_relay_with_zero_whoami_dropped);
  RUN_TEST(test_layout_is_little_endian);
  RUN_TEST(test_any_bit_flip_is_rejected);
  RUN_TEST(test_wrong_key_network_version_length);
  RUN_TEST(test_non_finite_rate_rejected_even_if_signed);
  RUN_TEST(test_small_buffer);
  return UNITY_END();
}
