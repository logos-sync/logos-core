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

// Relay entry `info` byte.
enum : uint8_t {
  kRelayHopsMask = 0x0F,  // relays between the sender and this peer (0 = the sender hears it directly)
  kRelayLeft     = 0x10,  // the peer announced it is leaving (tombstone)
  kRelayPhase    = 0x20,  // phaseOffset / rateDiff are valid (peer synced, snapshot of the current round)
};

constexpr uint8_t  kMaxHops = 15;                      // hop counts saturate here; such entries are not relayed
constexpr uint32_t kRelayAgeUnitUs = 100000;           // age resolution: 0.1 s (max 25.5 s)
constexpr double   kRelayPhaseUnitCycles = 1.0 / 4096; // phaseOffset resolution (range +-8 cycles = +-59 ms at 136.1 Hz)
constexpr double   kRelayRateUnit = 1e-5;              // rateDiff resolution, fraction of Config::commonBaseHz

// What the sender knows about one other node of the network.
struct RelayEntry {
  uint16_t whoami = 0;
  uint8_t  ageUnits = 0;    // time since anyone last heard this peer directly (x kRelayAgeUnitUs)
  uint8_t  info = 0;        // hops | kRelayLeft | kRelayPhase
  int16_t  phaseOffset = 0; // peer phase - sender phase, at the sender's reference instant
  int16_t  rateDiff = 0;    // peer rate - sender rate, at the same instant
};

// Every node relays every peer it knows, so the list holds at most the peer table.
constexpr size_t kMaxRelayEntries = LOGOS_MAX_PEERS;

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
  uint8_t  relayCount = 0;
  RelayEntry relays[kMaxRelayEntries];
};

// Wire layout, little-endian, variable length (38 + 8 * n bytes):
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
//   29   1  n = number of relay entries
//   30  8n  relay entries:    whoami(2) ageUnits(1) info(1) phaseOffset(2, int16) rateDiff(2, int16)
//  30+8n 8  MAC = SipHash-2-4(key, all preceding bytes)
constexpr size_t kPacketHeaderLen = 30;
constexpr size_t kRelayEntryLen = 8;
constexpr size_t kPacketMacLen = 8;
constexpr size_t kMinPacketLen = kPacketHeaderLen + kPacketMacLen;  // no relay entries
constexpr size_t kMaxPacketLen = kMinPacketLen + kRelayEntryLen * kMaxRelayEntries;

static_assert(kMaxPacketLen <= 255, "LoRa payloads are at most 255 bytes: LOGOS_MAX_PEERS must be <= 27");

inline size_t packetLen(size_t relayCount) { return kMinPacketLen + kRelayEntryLen * relayCount; }

// Writes the packet to `out`. Returns its length, or 0 if `cap` is too small
// or relayCount exceeds kMaxRelayEntries.
size_t encodePacket(const Packet &pkt, uint8_t netId, const uint8_t key[kKeyLen], uint8_t *out, size_t cap);

enum class DecodeResult : uint8_t {
  Ok,
  BadLength,     // not a LOGOS packet of this version's layout
  BadVersion,    // other protocol version
  WrongNetwork,  // other netId
  BadMac,        // corrupted or not signed with our key
  BadValue,      // authentic but carries a non-finite / out-of-range rate
};

// Relay entries beyond kMaxRelayEntries (a peer built with a larger table)
// and entries with whoami 0 are authenticated but dropped.
DecodeResult decodePacket(const uint8_t *in, size_t len, uint8_t netId, const uint8_t key[kKeyLen], Packet &out);

}  // namespace logos
