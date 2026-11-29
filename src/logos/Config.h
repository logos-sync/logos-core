#pragma once

#include <stddef.h>
#include <stdint.h>

// Compile-time capacities. Override with build flags, e.g. -D LOGOS_MAX_PEERS=24
#ifndef LOGOS_MAX_PEERS
#define LOGOS_MAX_PEERS 16
#endif

#ifndef LOGOS_EVENT_QUEUE_LEN
#define LOGOS_EVENT_QUEUE_LEN 16
#endif

namespace logos {

// On-air protocol version. Bump on any change of the packet layout or of its
// meaning: nodes with different versions ignore each other.
constexpr uint8_t kProtocolVersion = 1;

constexpr size_t kKeyLen = 16;

// Default common base rate: 136.1 Hz, the "Om" frequency (the Earth's orbital
// frequency, 1 / 365.24 days, raised by 32 octaves). Applications derive their
// conversions from it, e.g. cycles per motor revolution = kDefaultBaseHz * 60 / rpm.
constexpr float kDefaultBaseHz = 136.1f;

// Runtime configuration. Every node of one network must use the same values
// (except where noted), otherwise their consensus diverges.
//
// All rates are values of the *abstract rate*: a dimensionless oscillator
// frequency in cycles per second (Hz) that the library synchronizes. The
// application converts it into its own unit (rpm, bpm, playback speed, ...).
struct Config {
  // --- Abstract rate: each node's base = commonBaseHz + its slot offset ----
  // slot = f(whoami) in [0, slots); base spans
  // [commonBaseHz - spreadHz/2, commonBaseHz + spreadHz/2) in steps of
  // spreadHz/slots. Default: 136.1 Hz ("Om": the Earth's year, 32 octaves up)
  // +-10 %, i.e. 122.49 .. 149.68 Hz in steps of 0.02722 Hz.
  float    commonBaseHz = kDefaultBaseHz;
  float    spreadHz     = kDefaultBaseHz * 0.2f;
  uint16_t slots        = 1000;

  // --- Gossip (broadcast) timing ------------------------------------------
  uint32_t txPeriodUs   = 2000000;  // nominal broadcast period
  uint32_t txJitterUs   = 200000;   // +/- random jitter added to each period
  uint32_t txRetryMinUs = 50000;    // retry window when the channel was busy
  uint32_t txRetryMaxUs = 250000;
  uint32_t staleUs      = 6000000;  // peer silent this long -> offline
  uint32_t joinWindowUs = 3000000;  // listen this long before locking phase

  // --- Rate ramp ------------------------------------------------------------
  uint32_t rampUs = 1000000;        // time to move from one target to the next

  // --- Phase lock (rounds) ------------------------------------------------------
  // The phase correction changes only at round boundaries and is constant in
  // between, so every node can predict every other node's phase exactly from
  // relayed information. A round is a fixed number of cycles of the shared
  // phase: round(commonBaseHz * roundUs) cycles, about roundUs long.
  // Phases relayed over h hops only arrive within the same round if
  //   roundUs >= (h + 1) * (txPeriodUs + txJitterUs)
  // (default 10 s: up to 3 hops). Farther nodes still count for the target and
  // still pull indirectly; they just miss some rounds of the average.
  uint32_t roundUs             = 10000000;
  // Clock drift learning: each round, driftGain of the remaining error is
  // learnt as a permanent rate offset - but only as much error as a crystal
  // off by maxDriftPpm could cause in one round. Steps (joins, target
  // changes) are far larger and are not mistaken for drift.
  float driftGain              = 0.5f;   // 0 = off
  float maxDriftPpm            = 100.0f; // relative clock error, node vs group
  float maxPhaseCorrection     = 0.02f;  // max correction, fraction of target rate
  float phaseLockWindowCycles  = 5.0f;   // larger errors are fixed by a jump, not by slewing

  // --- Network identity / security ---------------------------------------------
  uint8_t netId = 0;                 // separates installations on one channel
  uint8_t key[kKeyLen] = {0};        // shared secret for packet authentication
};

}  // namespace logos
