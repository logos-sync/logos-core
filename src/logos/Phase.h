#pragma once

#include <math.h>
#include <stdint.h>

namespace logos {

// Phase of the abstract-rate oscillator, in cycles, as unsigned Q32.32 fixed
// point: the upper 32 bits count whole cycles, the lower 32 bits are the
// fraction of the current cycle. It wraps after 2^32 cycles (one year at the
// default 136.1 Hz, which is the year raised by 32 octaves); differences are
// computed wrap-safe.
//
// Fixed point (not float/double) so that a long-running counter keeps full
// sub-microsecond resolution: a float would lose the fraction within a minute
// at 136.1 Hz.
typedef uint64_t Phase;

constexpr double kPhaseOne = 4294967296.0;  // 1 cycle in Q32.32

inline uint32_t phaseWholeCycles(Phase p) { return static_cast<uint32_t>(p >> 32); }

inline double phaseFraction(Phase p) { return static_cast<double>(static_cast<uint32_t>(p)) / kPhaseOne; }

// a - b in cycles, wrap-safe (valid while |a - b| < 2^31 cycles).
inline int64_t phaseDiffRaw(Phase a, Phase b) { return static_cast<int64_t>(a - b); }

inline double phaseDiffCycles(Phase a, Phase b) { return static_cast<double>(phaseDiffRaw(a, b)) / kPhaseOne; }

inline Phase phaseAddCycles(Phase p, double cycles) {
  int64_t delta = static_cast<int64_t>(llround(cycles * kPhaseOne));
  return p + static_cast<uint64_t>(delta);
}

}  // namespace logos
