#pragma once

#include <stddef.h>
#include <stdint.h>

#include "logos/Config.h"
#include "logos/Phase.h"

namespace logos {

// Packet flags (sender state).
enum : uint8_t {
  kFlagJoining = 0x01,  // sender is listening before locking its phase
  kFlagAlone   = 0x02,  // sender currently hears no peer
  kFlagLeaving = 0x04,  // sender is going offline on purpose (isolation)
};

// One gossip broadcast, decoded.
struct Packet {
  uint8_t  flags = 0;
  uint16_t whoami = 0;
  uint32_t seq = 0;
  float    baseHz = 0;            // sender's base abstract rate
  float    targetHz = 0;          // sender's current consensus target
  float    rateHz = 0;            // sender's current output rate (ramp + phase correction)
  uint16_t rampRemainingMs = 0;   // time left in the sender's ramp toward targetHz
  Phase    phase = 0;             // sender's phase at its reference instant (see README)
};

// Wire layout, little-endian, fixed length (37 bytes):
//
//   off len field
//    0   1  protocol version (kProtocolVersion)
//    1   1  netId
//    2   1  flags
//    3   2  whoami
//    5   4  seq
//    9   4  baseHz            (IEEE-754 float)
//   13   4  targetHz          (IEEE-754 float)
//   17   4  rateHz            (IEEE-754 float)
//   21   2  rampRemainingMs
//   23   6  phase             (Q32.16: 32-bit whole cycles + 16-bit fraction)
//   29   8  MAC = SipHash-2-4(key, bytes 0..28)
constexpr size_t kPacketLen = 37;
constexpr size_t kPacketMacOffset = 29;

// Writes the packet to `out`. Returns kPacketLen, or 0 if `cap` is too small.
size_t encodePacket(const Packet &pkt, uint8_t netId, const uint8_t key[kKeyLen], uint8_t *out, size_t cap);

enum class DecodeResult : uint8_t {
  Ok,
  BadLength,     // not a LOGOS packet of this version's size
  BadVersion,    // other protocol version
  WrongNetwork,  // other netId
  BadMac,        // corrupted or not signed with our key
  BadValue,      // authentic but carries a non-finite / out-of-range rate
};

DecodeResult decodePacket(const uint8_t *in, size_t len, uint8_t netId, const uint8_t key[kKeyLen], Packet &out);

}  // namespace logos
