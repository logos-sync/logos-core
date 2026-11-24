#include "logos/Wire.h"

#include <math.h>
#include <string.h>

#include "logos/SipHash.h"

namespace logos {

namespace {

// Explicit little-endian byte order (not memcpy of structs): the format is
// identical on every CPU and never does unaligned multi-byte accesses, which
// fault on the SAMD21 (Cortex-M0+).
inline void put16(uint8_t *p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

inline void put32(uint8_t *p, uint32_t v) {
  for (int i = 0; i < 4; ++i) {
    p[i] = static_cast<uint8_t>(v >> (8 * i));
  }
}

inline uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

inline uint32_t get32(const uint8_t *p) {
  uint32_t v = 0;
  for (int i = 3; i >= 0; --i) {
    v = (v << 8) | p[i];
  }
  return v;
}

inline void putFloat(uint8_t *p, float f) {
  uint32_t bits;
  memcpy(&bits, &f, sizeof(bits));
  put32(p, bits);
}

inline float getFloat(const uint8_t *p) {
  uint32_t bits = get32(p);
  float f;
  memcpy(&f, &bits, sizeof(f));
  return f;
}

inline bool plausibleRate(float hz) { return isfinite(hz) && hz >= 0.0f && hz < 1.0e6f; }

}  // namespace

size_t encodePacket(const Packet &pkt, uint8_t netId, const uint8_t key[kKeyLen], uint8_t *out, size_t cap) {
  if (cap < kPacketLen) {
    return 0;
  }
  out[0] = kProtocolVersion;
  out[1] = netId;
  out[2] = pkt.flags;
  put16(out + 3, pkt.whoami);
  put32(out + 5, pkt.seq);
  putFloat(out + 9, pkt.baseHz);
  putFloat(out + 13, pkt.targetHz);
  putFloat(out + 17, pkt.rateHz);
  put16(out + 21, pkt.rampRemainingMs);

  const uint64_t q3216 = pkt.phase >> 16;  // drop the 16 least significant fraction bits
  for (int i = 0; i < 6; ++i) {
    out[23 + i] = static_cast<uint8_t>(q3216 >> (8 * i));
  }

  const uint64_t mac = siphash24(key, out, kPacketMacOffset);
  for (int i = 0; i < 8; ++i) {
    out[kPacketMacOffset + i] = static_cast<uint8_t>(mac >> (8 * i));
  }
  return kPacketLen;
}

DecodeResult decodePacket(const uint8_t *in, size_t len, uint8_t netId, const uint8_t key[kKeyLen], Packet &out) {
  if (len < 1) {
    return DecodeResult::BadLength;
  }
  if (in[0] != kProtocolVersion) {
    return DecodeResult::BadVersion;
  }
  if (len != kPacketLen) {
    return DecodeResult::BadLength;
  }
  if (in[1] != netId) {
    return DecodeResult::WrongNetwork;
  }

  const uint64_t mac = siphash24(key, in, kPacketMacOffset);
  uint8_t diff = 0;  // constant-time compare
  for (int i = 0; i < 8; ++i) {
    diff |= static_cast<uint8_t>(in[kPacketMacOffset + i] ^ static_cast<uint8_t>(mac >> (8 * i)));
  }
  if (diff != 0) {
    return DecodeResult::BadMac;
  }

  Packet p;
  p.flags = in[2];
  p.whoami = get16(in + 3);
  p.seq = get32(in + 5);
  p.baseHz = getFloat(in + 9);
  p.targetHz = getFloat(in + 13);
  p.rateHz = getFloat(in + 17);
  p.rampRemainingMs = get16(in + 21);
  uint64_t q3216 = 0;
  for (int i = 5; i >= 0; --i) {
    q3216 = (q3216 << 8) | in[23 + i];
  }
  p.phase = q3216 << 16;

  if (p.whoami == 0 || !plausibleRate(p.baseHz) || !plausibleRate(p.targetHz) || !plausibleRate(p.rateHz)) {
    return DecodeResult::BadValue;
  }
  out = p;
  return DecodeResult::Ok;
}

}  // namespace logos
