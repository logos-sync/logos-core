#include "logos/Identity.h"

namespace logos {

uint16_t whoamiFromUid(const uint8_t *uid, size_t len) {
  uint32_t hash = 2166136261UL;
  for (size_t i = 0; i < len; ++i) {
    hash ^= uid[i];
    hash *= 16777619UL;
  }
  const uint16_t id = static_cast<uint16_t>(hash ^ (hash >> 16));
  return id == 0 ? 1 : id;
}

uint16_t slotForWhoami(const Config &cfg, uint16_t whoami) {
  if (cfg.slots == 0) {
    return 0;
  }
  return static_cast<uint16_t>((static_cast<uint32_t>(whoami) * cfg.slots) >> 16);
}

float baseHzForWhoami(const Config &cfg, uint16_t whoami) {
  if (cfg.slots == 0) {
    return cfg.commonBaseHz;
  }
  const double step = static_cast<double>(cfg.spreadHz) / cfg.slots;
  const int32_t centered = static_cast<int32_t>(slotForWhoami(cfg, whoami)) - static_cast<int32_t>(cfg.slots / 2);
  return static_cast<float>(cfg.commonBaseHz + centered * step);
}

}  // namespace logos
