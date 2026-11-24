#pragma once

#include <stddef.h>
#include <stdint.h>

namespace logos {

// SipHash-2-4 (Aumasson & Bernstein), 64-bit output, 128-bit key.
// Used as a message authentication code: small, fast in software and
// designed for short messages - a good fit for a 30-byte radio packet on a
// microcontroller without crypto hardware.
uint64_t siphash24(const uint8_t key[16], const uint8_t *data, size_t len);

}  // namespace logos
