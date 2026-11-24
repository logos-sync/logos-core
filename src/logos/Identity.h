#pragma once

#include <stddef.h>
#include <stdint.h>

#include "logos/Config.h"

namespace logos {

// 16-bit node id ("whoami") from a hardware unique id (e.g. the SAMD21's
// 128-bit serial number or an ESP32's MAC address): FNV-1a over the bytes,
// folded to 16 bits. Never returns 0 (0 is reserved as "no node").
// The same firmware image therefore gives every board a stable, distinct id
// without provisioning. Collisions are possible but rare (~0.2% for 16 nodes);
// the library reports them as RxResult::OwnId / EventType::DuplicateId.
uint16_t whoamiFromUid(const uint8_t *uid, size_t len);

// Slot of a node in [0, cfg.slots): spreads the 65535 possible ids evenly.
uint16_t slotForWhoami(const Config &cfg, uint16_t whoami);

// The node's base abstract rate: commonBaseHz + (slot - slots/2) * spreadHz/slots.
// Centered around commonBaseHz. Two nodes may share a slot (accepted: it only
// means they prefer the same rate).
float baseHzForWhoami(const Config &cfg, uint16_t whoami);

}  // namespace logos
