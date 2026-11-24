#pragma once

#include <stddef.h>
#include <stdint.h>

#include "logos/Config.h"
#include "logos/Phase.h"
#include "logos/Wire.h"

namespace logos {

enum class NodeState : uint8_t {
  Joining,   // listening for the group before locking phase (boot, rejoin)
  Synced,    // hears >= 1 peer: rate -> group target, phase locked to the group
  Alone,     // hears nobody: rate -> own base, phase free-running
  Isolated,  // taken offline on purpose (setIsolated): silent, ignores peers
};

const char *toString(NodeState s);

enum class RxResult : uint8_t {
  Accepted,
  BadLength,
  BadVersion,
  WrongNetwork,
  BadMac,
  BadValue,
  OwnId,      // authentic packet carrying our own whoami: id collision
  Replay,     // sequence number not newer than the last one from this peer
  Ignored,    // node is Isolated
  TableFull,  // more than LOGOS_MAX_PEERS peers online
};

const char *toString(RxResult r);

enum class EventType : uint8_t {
  StateChanged,   // from -> to
  PeerOnline,     // whoami
  PeerOffline,    // whoami (went silent: stale timeout)
  PeerLeft,       // whoami (announced leaving)
  TargetChanged,  // value = new target Hz
  PhaseJump,      // value = jump in cycles; phaseEpoch was incremented
  DuplicateId,    // another node uses our whoami
};

const char *toString(EventType t);

struct Event {
  EventType type = EventType::StateChanged;
  uint16_t  whoami = 0;
  NodeState from = NodeState::Joining;
  NodeState to = NodeState::Joining;
  float     value = 0;
};

// What the library knows about one peer (diagnostics; read-only for the app).
struct PeerInfo {
  bool     used = false;
  bool     online = false;
  uint16_t whoami = 0;
  uint8_t  flags = 0;
  uint32_t seq = 0;
  int16_t  rssi = 0;
  uint64_t lastHeardUs = 0;   // local time of reception
  uint64_t refTimeUs = 0;     // local time of the sender's reference instant
  float    baseHz = 0;
  float    targetHz = 0;
  float    rateHz = 0;
  uint32_t rampRemainingUs = 0;
  Phase    phase = 0;         // sender phase at refTimeUs
};

// The output of the library: everything an interface needs.
struct SyncState {
  NodeState state = NodeState::Joining;
  uint64_t  timeUs = 0;        // local time this snapshot refers to
  float     baseHz = 0;        // own base abstract rate (constant)
  float     targetHz = 0;      // consensus target (mean of online bases)
  float     rateHz = 0;        // current abstract rate: ramp + phase correction
  float     correctionHz = 0;  // phase-lock part of rateHz
  float     phaseErrorCycles = 0;  // mean phase error to synced peers (diagnostics)
  Phase     phase = 0;         // current phase (cycles, Q32.32)
  uint32_t  phaseEpoch = 0;    // incremented on every phase jump (seek / re-home!)
  uint8_t   onlinePeers = 0;
  bool      ramping = false;
};

// One LOGOS node. Hardware-independent: the application feeds it time,
// received packets and transmit results, and reads SyncState.
//
// Time is a monotonic local clock in microseconds (64-bit, see Time.h to
// extend a 32-bit micros()). All calls must come from one execution context
// (no internal locking).
class Node {
 public:
  Node(const Config &cfg, uint16_t whoami, uint32_t randomSeed);

  // Start the node (state Joining). Call once before anything else.
  void begin(uint64_t nowUs);

  // Advance time: integrate phase, expire peers, run state machine, ramp
  // and phase lock. Call often (>= 100 Hz recommended).
  void update(uint64_t nowUs);

  // Hand over a received radio payload.
  //  refTimeUs: local time of the *sender's reference instant*, i.e. when it
  //             called buildPacket(). Typically: rxDoneUs - timeOnAirUs - txStartLatencyUs.
  RxResult onPacket(const uint8_t *data, size_t len, uint64_t refTimeUs, int16_t rssi, uint64_t nowUs);

  // True when the application should transmit a packet now.
  bool txDue(uint64_t nowUs) const;

  // Build the packet to transmit. Start the transmission right after this
  // call: the packet's phase refers to `nowUs`. Returns its length (0 on error).
  size_t buildPacket(uint8_t *out, size_t cap, uint64_t nowUs);

  // Report the transmission result: sent=false when the channel was busy
  // (listen-before-talk failed) and nothing went on air.
  void onTxDone(bool sent, uint64_t nowUs);

  // Take the node offline on purpose (e.g. a button) or bring it back.
  // Going offline broadcasts one "leaving" packet, then the node is silent.
  void setIsolated(bool isolated, uint64_t nowUs);

  const SyncState &state() const { return state_; }

  // Phase / rate extrapolated from the last update() - cheap, for timing
  // critical consumers between updates.
  Phase phaseAt(uint64_t nowUs) const;
  float rateHz() const { return rateOutHz_; }

  // Pop the next event (returns false when the queue is empty).
  bool pollEvent(Event &out);
  uint32_t droppedEvents() const { return droppedEvents_; }

  uint16_t whoami() const { return whoami_; }
  float baseHz() const { return baseHz_; }

  static constexpr uint8_t kMaxPeers = LOGOS_MAX_PEERS;
  const PeerInfo &peer(uint8_t index) const { return peers_[index]; }

 private:
  float rampedHz(uint64_t nowUs) const;
  uint32_t rampRemainingUs(uint64_t nowUs) const;
  Phase predictPeerPhase(const PeerInfo &p, uint64_t nowUs) const;
  bool peerIsSynced(const PeerInfo &p) const;
  bool peerIsEstablished(const PeerInfo &p) const;
  uint8_t countOnline() const;
  void expirePeers(uint64_t nowUs);
  void finishJoin(uint64_t nowUs);
  void updateTarget(uint64_t nowUs);
  void updatePhaseLock(uint64_t nowUs);
  void jumpPhase(Phase to);
  void setState(NodeState s, uint64_t nowUs);
  void goOffline(uint64_t nowUs);
  void scheduleNextTx(uint64_t nowUs, bool afterSuccess);
  void pushEvent(const Event &e);
  void refreshState(uint64_t nowUs);
  uint32_t random32();
  uint32_t randomRange(uint32_t lo, uint32_t hi);  // inclusive

  Config   cfg_;
  uint16_t whoami_;
  float    baseHz_;
  uint32_t rng_;

  NodeState nodeState_ = NodeState::Joining;
  uint64_t  stateSinceUs_ = 0;
  uint64_t  lastUpdateUs_ = 0;

  Phase    phase_ = 0;  // at lastUpdateUs_
  float    rampFromHz_ = 0;
  float    targetHz_ = 0;
  uint64_t rampStartUs_ = 0;
  float    correctionHz_ = 0;
  float    phaseErrorCycles_ = 0;
  float    rateOutHz_ = 0;  // at lastUpdateUs_
  uint32_t phaseEpoch_ = 0;

  uint32_t seq_ = 0;
  uint64_t nextTxUs_ = 0;
  bool     leavingPending_ = false;
  uint8_t  leaveAttempts_ = 0;

  PeerInfo peers_[LOGOS_MAX_PEERS];

  Event    events_[LOGOS_EVENT_QUEUE_LEN];
  uint8_t  eventHead_ = 0;
  uint8_t  eventCount_ = 0;
  uint32_t droppedEvents_ = 0;

  SyncState state_;
};

}  // namespace logos
