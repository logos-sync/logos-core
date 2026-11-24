#pragma once

#include <stdint.h>

namespace logos {

// Extends a wrapping 32-bit microsecond counter (e.g. Arduino micros(),
// which wraps every ~71.6 minutes) to a monotonic 64-bit one.
// Call extend() at least once per wrap period, always from the same
// execution context (not from an ISR and the main loop at the same time).
class MicrosExtender {
 public:
  uint64_t extend(uint32_t raw) {
    if (raw < last_) {
      high_ += (static_cast<uint64_t>(1) << 32);
    }
    last_ = raw;
    return high_ | raw;
  }

 private:
  uint64_t high_ = 0;
  uint32_t last_ = 0;
};

}  // namespace logos
