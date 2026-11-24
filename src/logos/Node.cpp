#include "logos/Node.h"

#include <math.h>

#include "logos/Identity.h"

namespace logos {

namespace {

constexpr float kTargetEpsilonHz = 1e-5f;
constexpr uint8_t kMaxLeaveAttempts = 5;
constexpr double kSilentAdjustCycles = 0.01;  // phase alignments below this are not reported as a jump

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

}  // namespace

// ---------------------------------------------------------------------------
// Names (for logs)
// ---------------------------------------------------------------------------

const char *toString(NodeState s) {
  switch (s) {
    case NodeState::Joining: return "JOINING";
    case NodeState::Synced: return "SYNCED";
    case NodeState::Alone: return "ALONE";
    case NodeState::Isolated: return "ISOLATED";
  }
  return "?";
}

const char *toString(RxResult r) {
  switch (r) {
    case RxResult::Accepted: return "accepted";
    case RxResult::BadLength: return "bad-length";
    case RxResult::BadVersion: return "bad-version";
    case RxResult::WrongNetwork: return "wrong-network";
    case RxResult::BadMac: return "bad-mac";
    case RxResult::BadValue: return "bad-value";
    case RxResult::OwnId: return "own-id";
    case RxResult::Replay: return "replay";
    case RxResult::Ignored: return "ignored";
    case RxResult::TableFull: return "table-full";
  }
  return "?";
}

const char *toString(EventType t) {
  switch (t) {
    case EventType::StateChanged: return "state";
    case EventType::PeerOnline: return "peer-online";
    case EventType::PeerOffline: return "peer-offline";
    case EventType::PeerLeft: return "peer-left";
    case EventType::TargetChanged: return "target";
    case EventType::PhaseJump: return "phase-jump";
    case EventType::DuplicateId: return "duplicate-id";
  }
  return "?";
}

// ---------------------------------------------------------------------------
// Construction / lifecycle
// ---------------------------------------------------------------------------

Node::Node(const Config &cfg, uint16_t whoami, uint32_t randomSeed)
    : cfg_(cfg), whoami_(whoami), baseHz_(baseHzForWhoami(cfg, whoami)), rng_(randomSeed ? randomSeed : 0x9E3779B9u) {
  // Mix the id into the seed so identical seeds still give different jitter.
  rng_ ^= static_cast<uint32_t>(whoami) * 0x85EBCA6Bu;
  if (rng_ == 0) {
    rng_ = 0x9E3779B9u;
  }
}

void Node::begin(uint64_t nowUs) {
  lastUpdateUs_ = nowUs;
  phase_ = 0;
  rampFromHz_ = baseHz_;
  targetHz_ = baseHz_;
  rampStartUs_ = nowUs;
  rateOutHz_ = baseHz_;
  correctionHz_ = 0;
  // First broadcast at a random point within one period so that nodes
  // powered on together do not transmit in lockstep.
  nextTxUs_ = nowUs + randomRange(0, cfg_.txPeriodUs);
  nodeState_ = NodeState::Isolated;  // force a StateChanged event
  setState(NodeState::Joining, nowUs);
  refreshState(nowUs);
}

// ---------------------------------------------------------------------------
// Main update
// ---------------------------------------------------------------------------

void Node::update(uint64_t nowUs) {
  if (nowUs < lastUpdateUs_) {
    return;  // time must be monotonic
  }

  // 1. Integrate the phase over [lastUpdate, now]. The ramp is linear, so
  //    the trapezoid of the start/end rate is exact within a ramp segment.
  const float rateNow = fmaxf(0.0f, rampedHz(nowUs) + correctionHz_);
  const double dtS = static_cast<double>(nowUs - lastUpdateUs_) * 1e-6;
  phase_ = phaseAddCycles(phase_, 0.5 * (static_cast<double>(rateOutHz_) + rateNow) * dtS);
  lastUpdateUs_ = nowUs;

  // 2. Membership.
  if (nodeState_ != NodeState::Isolated) {
    expirePeers(nowUs);
  }

  // 3. State machine.
  switch (nodeState_) {
    case NodeState::Joining:
      if (nowUs - stateSinceUs_ >= cfg_.joinWindowUs) {
        finishJoin(nowUs);
      }
      break;
    case NodeState::Synced:
      if (countOnline() == 0) {
        setState(NodeState::Alone, nowUs);
      }
      break;
    case NodeState::Alone:     // leaves on reception (onPacket)
    case NodeState::Isolated:  // leaves on setIsolated(false)
      break;
  }

  // 4. Consensus target and ramp.
  updateTarget(nowUs);

  // 5. Phase lock.
  updatePhaseLock(nowUs);

  rateOutHz_ = fmaxf(0.0f, rampedHz(nowUs) + correctionHz_);
  refreshState(nowUs);
}

// ---------------------------------------------------------------------------
// Rate: target + ramp
// ---------------------------------------------------------------------------

float Node::rampedHz(uint64_t nowUs) const {
  const uint64_t elapsed = nowUs - rampStartUs_;
  if (cfg_.rampUs == 0 || elapsed >= cfg_.rampUs) {
    return targetHz_;
  }
  const float k = static_cast<float>(elapsed) / static_cast<float>(cfg_.rampUs);
  return rampFromHz_ + (targetHz_ - rampFromHz_) * k;
}

uint32_t Node::rampRemainingUs(uint64_t nowUs) const {
  const uint64_t elapsed = nowUs - rampStartUs_;
  if (elapsed >= cfg_.rampUs) {
    return 0;
  }
  return static_cast<uint32_t>(cfg_.rampUs - elapsed);
}

// target = mean of the base rates of this node and of every online peer
// (Joining/Alone peers included: they are part of the group's membership,
// they just do not pull on the phase). Isolated: own base.
void Node::updateTarget(uint64_t nowUs) {
  double sum = baseHz_;
  uint16_t n = 1;
  if (nodeState_ != NodeState::Isolated) {
    for (uint8_t i = 0; i < kMaxPeers; ++i) {
      if (peers_[i].online) {
        sum += peers_[i].baseHz;
        ++n;
      }
    }
  }
  const float target = static_cast<float>(sum / n);
  if (fabsf(target - targetHz_) > kTargetEpsilonHz) {
    rampFromHz_ = rampedHz(nowUs);
    rampStartUs_ = nowUs;
    targetHz_ = target;
    Event e;
    e.type = EventType::TargetChanged;
    e.value = target;
    pushEvent(e);
  }
}

// ---------------------------------------------------------------------------
// Phase
// ---------------------------------------------------------------------------

Phase Node::phaseAt(uint64_t nowUs) const {
  if (nowUs <= lastUpdateUs_) {
    return phase_;
  }
  return phaseAddCycles(phase_, static_cast<double>(rateOutHz_) * static_cast<double>(nowUs - lastUpdateUs_) * 1e-6);
}

// Where a peer's phase is now, assuming it follows the rate model it
// announced: linear ramp from rateHz to targetHz over rampRemaining, then
// constant targetHz. With no ramp in progress the announced rate (which
// includes its phase correction) is held.
Phase Node::predictPeerPhase(const PeerInfo &p, uint64_t nowUs) const {
  const double dt = nowUs > p.refTimeUs ? static_cast<double>(nowUs - p.refTimeUs) * 1e-6 : 0.0;
  const double r0 = p.rateHz;
  double cycles;
  if (p.rampRemainingUs == 0) {
    cycles = r0 * dt;
  } else {
    const double T = static_cast<double>(p.rampRemainingUs) * 1e-6;
    const double r1 = p.targetHz;
    if (dt <= T) {
      cycles = r0 * dt + (r1 - r0) * dt * dt / (2.0 * T);
    } else {
      cycles = 0.5 * (r0 + r1) * T + r1 * (dt - T);
    }
  }
  return phaseAddCycles(p.phase, cycles);
}

// Synced peers take part in the phase lock.
bool Node::peerIsSynced(const PeerInfo &p) const {
  return p.online && (p.flags & (kFlagJoining | kFlagAlone | kFlagLeaving)) == 0;
}

// Established peers (synced or alone) own a timeline a joiner should adopt.
bool Node::peerIsEstablished(const PeerInfo &p) const {
  return p.online && (p.flags & (kFlagJoining | kFlagLeaving)) == 0;
}

void Node::jumpPhase(Phase to) {
  Event e;
  e.type = EventType::PhaseJump;
  e.value = static_cast<float>(phaseDiffCycles(to, phase_));
  phase_ = to;
  ++phaseEpoch_;
  pushEvent(e);
}

// Synced only. Two mechanisms:
//  - a synced peer AHEAD of us by more than phaseLockWindowCycles means we
//    belong to a different timeline (e.g. two groups merging): jump to the
//    most-advanced one. Peers far BEHIND are ignored - they will jump to us.
//    "Highest phase wins" is deterministic, so all nodes agree without a leader.
//  - otherwise slew: correction = mean(error to synced peers, self = 0) / tau,
//    clamped to +/- maxPhaseCorrection * target. Every node applies the same
//    symmetric rule, so the group converges to its common mean phase.
void Node::updatePhaseLock(uint64_t nowUs) {
  correctionHz_ = 0;
  phaseErrorCycles_ = 0;
  if (nodeState_ != NodeState::Synced) {
    return;
  }

  const double window = cfg_.phaseLockWindowCycles;
  bool jump = false;
  Phase jumpTo = 0;
  double bestAhead = window;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (!peerIsSynced(peers_[i])) {
      continue;
    }
    const Phase predicted = predictPeerPhase(peers_[i], nowUs);
    const double err = phaseDiffCycles(predicted, phase_);
    if (err > bestAhead) {
      bestAhead = err;
      jumpTo = predicted;
      jump = true;
    }
  }
  if (jump) {
    jumpPhase(jumpTo);
  }

  double sum = 0;
  uint16_t n = 1;  // ourselves, error 0
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (!peerIsSynced(peers_[i])) {
      continue;
    }
    const double err = phaseDiffCycles(predictPeerPhase(peers_[i], nowUs), phase_);
    if (fabs(err) <= window) {
      sum += err;
      ++n;
    }
  }
  const double meanErr = sum / n;
  phaseErrorCycles_ = static_cast<float>(meanErr);

  const float limit = cfg_.maxPhaseCorrection * targetHz_;
  const float tau = cfg_.phaseLockTauS > 0 ? cfg_.phaseLockTauS : 1.0f;
  correctionHz_ = clampf(static_cast<float>(meanErr / tau), -limit, limit);
}

// End of the join window: pick the phase to adopt.
//  - established peers exist (synced, or alone = a group of one): adopt
//    their timeline (mean of those within the lock window of the most
//    advanced one). The joiner adapts; a group never jumps because of a joiner.
//  - only joining peers (e.g. powered on together): the most advanced phase
//    wins, deterministically, without a leader.
void Node::finishJoin(uint64_t nowUs) {
  if (countOnline() == 0) {
    setState(NodeState::Alone, nowUs);
    return;
  }

  bool haveEstablished = false;
  Phase maxEstablished = 0;
  Phase maxAny = phase_;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (!peers_[i].online) {
      continue;
    }
    const Phase predicted = predictPeerPhase(peers_[i], nowUs);
    if (peerIsEstablished(peers_[i])) {
      if (!haveEstablished || phaseDiffRaw(predicted, maxEstablished) > 0) {
        maxEstablished = predicted;
      }
      haveEstablished = true;
    }
    if (phaseDiffRaw(predicted, maxAny) > 0) {
      maxAny = predicted;
    }
  }

  const double window = cfg_.phaseLockWindowCycles;
  Phase reference;
  if (haveEstablished) {
    double sum = 0;
    uint16_t n = 0;
    for (uint8_t i = 0; i < kMaxPeers; ++i) {
      if (!peerIsEstablished(peers_[i])) {
        continue;
      }
      const double d = phaseDiffCycles(predictPeerPhase(peers_[i], nowUs), maxEstablished);
      if (fabs(d) <= window) {
        sum += d;
        ++n;
      }
    }
    reference = phaseAddCycles(maxEstablished, n ? sum / n : 0.0);
  } else {
    reference = maxAny;
  }

  // Always align fully: if the joiner only slewed, the symmetric phase lock
  // would pull the whole group toward it. Tiny offsets are applied silently,
  // anything an interface could notice counts as a jump (phaseEpoch++).
  if (fabs(phaseDiffCycles(reference, phase_)) > kSilentAdjustCycles) {
    jumpPhase(reference);
  } else {
    phase_ = reference;
  }
  setState(NodeState::Synced, nowUs);
}

// ---------------------------------------------------------------------------
// Membership
// ---------------------------------------------------------------------------

uint8_t Node::countOnline() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (peers_[i].online) {
      ++n;
    }
  }
  return n;
}

void Node::expirePeers(uint64_t nowUs) {
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    PeerInfo &p = peers_[i];
    // (guard: lastHeardUs may be slightly ahead if the app's timestamps are)
    if (p.online && nowUs > p.lastHeardUs && nowUs - p.lastHeardUs > cfg_.staleUs) {
      p.online = false;
      Event e;
      e.type = EventType::PeerOffline;
      e.whoami = p.whoami;
      pushEvent(e);
    }
  }
}

RxResult Node::onPacket(const uint8_t *data, size_t len, uint64_t refTimeUs, int16_t rssi, uint64_t nowUs) {
  if (nodeState_ == NodeState::Isolated) {
    return RxResult::Ignored;
  }

  Packet pkt;
  switch (decodePacket(data, len, cfg_.netId, cfg_.key, pkt)) {
    case DecodeResult::Ok: break;
    case DecodeResult::BadLength: return RxResult::BadLength;
    case DecodeResult::BadVersion: return RxResult::BadVersion;
    case DecodeResult::WrongNetwork: return RxResult::WrongNetwork;
    case DecodeResult::BadMac: return RxResult::BadMac;
    case DecodeResult::BadValue: return RxResult::BadValue;
  }

  if (pkt.whoami == whoami_) {
    Event e;
    e.type = EventType::DuplicateId;
    e.whoami = pkt.whoami;
    pushEvent(e);
    return RxResult::OwnId;
  }

  // Find the peer, or a free slot (unused first, then the offline peer heard
  // longest ago).
  int found = -1;
  int freeSlot = -1;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (peers_[i].used && peers_[i].whoami == pkt.whoami) {
      found = i;
      break;
    }
    if (!peers_[i].used) {
      if (freeSlot < 0 || peers_[freeSlot].used) {
        freeSlot = i;
      }
    } else if (!peers_[i].online && (freeSlot < 0 || (peers_[freeSlot].used && peers_[i].lastHeardUs < peers_[freeSlot].lastHeardUs))) {
      freeSlot = i;
    }
  }

  // Replay protection: while a peer is online its sequence must increase.
  // Once it went offline any sequence is accepted again (it may have rebooted).
  if (found >= 0 && peers_[found].online && static_cast<int32_t>(pkt.seq - peers_[found].seq) <= 0) {
    return RxResult::Replay;
  }

  if (pkt.flags & kFlagLeaving) {
    if (found >= 0) {
      PeerInfo &p = peers_[found];
      p.seq = pkt.seq;
      p.flags = pkt.flags;
      if (p.online) {
        p.online = false;
        Event e;
        e.type = EventType::PeerLeft;
        e.whoami = p.whoami;
        pushEvent(e);
      }
    }
    return RxResult::Accepted;
  }

  if (found < 0) {
    if (freeSlot < 0) {
      return RxResult::TableFull;
    }
    found = freeSlot;
    peers_[found] = PeerInfo();
    peers_[found].used = true;
    peers_[found].whoami = pkt.whoami;
  }

  PeerInfo &p = peers_[found];
  const bool wasOnline = p.online;
  p.online = true;
  p.flags = pkt.flags;
  p.seq = pkt.seq;
  p.rssi = rssi;
  p.lastHeardUs = nowUs;
  p.refTimeUs = refTimeUs;
  p.baseHz = pkt.baseHz;
  p.targetHz = pkt.targetHz;
  p.rateHz = pkt.rateHz;
  p.rampRemainingUs = static_cast<uint32_t>(pkt.rampRemainingMs) * 1000u;
  p.phase = pkt.phase;

  if (!wasOnline) {
    Event e;
    e.type = EventType::PeerOnline;
    e.whoami = p.whoami;
    pushEvent(e);
  }

  if (nodeState_ == NodeState::Alone) {
    // A lone node is a group of one. A *joining* peer will adopt our phase,
    // so we can be synced right away. Any other peer (alone or synced) is
    // an existing timeline: listen first, then decide in finishJoin().
    setState((pkt.flags & kFlagJoining) ? NodeState::Synced : NodeState::Joining, nowUs);
  }
  return RxResult::Accepted;
}

// ---------------------------------------------------------------------------
// Transmission
// ---------------------------------------------------------------------------

bool Node::txDue(uint64_t nowUs) const {
  if (nodeState_ == NodeState::Isolated && !leavingPending_) {
    return false;
  }
  return nowUs >= nextTxUs_;
}

size_t Node::buildPacket(uint8_t *out, size_t cap, uint64_t nowUs) {
  Packet pkt;
  pkt.whoami = whoami_;
  pkt.seq = ++seq_;
  pkt.baseHz = baseHz_;
  pkt.targetHz = targetHz_;
  pkt.rateHz = rateOutHz_;
  const uint32_t rampMs = (rampRemainingUs(nowUs) + 999u) / 1000u;
  pkt.rampRemainingMs = static_cast<uint16_t>(rampMs > 0xFFFFu ? 0xFFFFu : rampMs);
  pkt.phase = phaseAt(nowUs);
  if (leavingPending_) {
    pkt.flags = kFlagLeaving;
  } else if (nodeState_ == NodeState::Joining) {
    pkt.flags = kFlagJoining;
  } else if (nodeState_ == NodeState::Alone) {
    pkt.flags = kFlagAlone;
  }
  return encodePacket(pkt, cfg_.netId, cfg_.key, out, cap);
}

void Node::onTxDone(bool sent, uint64_t nowUs) {
  if (leavingPending_) {
    ++leaveAttempts_;
    if (sent || leaveAttempts_ >= kMaxLeaveAttempts) {
      leavingPending_ = false;  // done: from now on silent
      return;
    }
    scheduleNextTx(nowUs, false);
    return;
  }
  scheduleNextTx(nowUs, sent);
}

void Node::scheduleNextTx(uint64_t nowUs, bool afterSuccess) {
  if (afterSuccess) {
    const uint32_t jitter = randomRange(0, 2 * cfg_.txJitterUs);
    nextTxUs_ = nowUs + cfg_.txPeriodUs - cfg_.txJitterUs + jitter;
  } else {
    nextTxUs_ = nowUs + randomRange(cfg_.txRetryMinUs, cfg_.txRetryMaxUs);
  }
}

// ---------------------------------------------------------------------------
// Isolation
// ---------------------------------------------------------------------------

void Node::setIsolated(bool isolated, uint64_t nowUs) {
  if (isolated) {
    if (nodeState_ != NodeState::Isolated) {
      goOffline(nowUs);
    }
  } else if (nodeState_ == NodeState::Isolated) {
    leavingPending_ = false;
    setState(NodeState::Joining, nowUs);
    nextTxUs_ = nowUs + randomRange(0, cfg_.txJitterUs);  // announce soon
  }
}

void Node::goOffline(uint64_t nowUs) {
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    peers_[i].online = false;  // forget the group: rejoining starts clean
  }
  setState(NodeState::Isolated, nowUs);
  leavingPending_ = true;
  leaveAttempts_ = 0;
  nextTxUs_ = nowUs;  // send the leaving packet right away
  correctionHz_ = 0;
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

void Node::setState(NodeState s, uint64_t nowUs) {
  if (s == nodeState_) {
    return;
  }
  Event e;
  e.type = EventType::StateChanged;
  e.from = nodeState_;
  e.to = s;
  nodeState_ = s;
  stateSinceUs_ = nowUs;
  pushEvent(e);
}

void Node::pushEvent(const Event &e) {
  if (eventCount_ >= LOGOS_EVENT_QUEUE_LEN) {
    ++droppedEvents_;
    return;
  }
  events_[(eventHead_ + eventCount_) % LOGOS_EVENT_QUEUE_LEN] = e;
  ++eventCount_;
}

bool Node::pollEvent(Event &out) {
  if (eventCount_ == 0) {
    return false;
  }
  out = events_[eventHead_];
  eventHead_ = static_cast<uint8_t>((eventHead_ + 1) % LOGOS_EVENT_QUEUE_LEN);
  --eventCount_;
  return true;
}

void Node::refreshState(uint64_t nowUs) {
  state_.state = nodeState_;
  state_.timeUs = nowUs;
  state_.baseHz = baseHz_;
  state_.targetHz = targetHz_;
  state_.rateHz = rateOutHz_;
  state_.correctionHz = correctionHz_;
  state_.phaseErrorCycles = phaseErrorCycles_;
  state_.phase = phase_;
  state_.phaseEpoch = phaseEpoch_;
  state_.onlinePeers = countOnline();
  state_.ramping = rampRemainingUs(nowUs) > 0;
}

// xorshift32: only used for broadcast jitter, not for anything secret.
uint32_t Node::random32() {
  uint32_t x = rng_;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  rng_ = x;
  return x;
}

uint32_t Node::randomRange(uint32_t lo, uint32_t hi) {
  if (hi <= lo) {
    return lo;
  }
  return lo + random32() % (hi - lo + 1);
}

}  // namespace logos
