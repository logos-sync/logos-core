#include "logos/Node.h"

#include <math.h>

#include "logos/Identity.h"

namespace logos {

namespace {

constexpr float kTargetEpsilonHz = 1e-5f;
constexpr uint8_t kMaxLeaveAttempts = 5;
constexpr double kSilentAdjustCycles = 0.01;  // phase alignments below this are not reported as a jump
// Relayed information may be this many broadcast periods older per hop
// before the peer counts as gone. One lost packet on the path must not drop
// a peer at one node only (its target would then differ from everyone else's).
constexpr uint64_t kHopSlackPeriods = 2;

inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// A packet from a node in this state carries a phase that counts for the lock.
inline bool flagsSynced(uint8_t flags) { return (flags & (kFlagJoining | kFlagAlone | kFlagLeaving)) == 0; }

// Round to an int16, false when out of range.
inline bool toInt16(double v, int16_t &out) {
  const double r = floor(v + 0.5);
  if (!(r >= -32767.0 && r <= 32767.0)) {
    return false;
  }
  out = static_cast<int16_t>(r);
  return true;
}

// Relay age of something last known at atUs, rounded UP so that relayed
// information can never get fresher on its way (no ghosts kept alive in
// loops). 255 means "does not fit": such entries are not relayed.
inline uint8_t ageUnits(uint64_t nowUs, uint64_t atUs) {
  if (nowUs <= atUs) {
    return 0;
  }
  const uint64_t u = (nowUs - atUs + kRelayAgeUnitUs - 1) / kRelayAgeUnitUs;
  return u > 255 ? 255 : static_cast<uint8_t>(u);
}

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
  // Round length in whole cycles of the shared phase: the same on every node.
  const double rc = floor(static_cast<double>(cfg_.commonBaseHz) * static_cast<double>(cfg_.roundUs) * 1e-6 + 0.5);
  roundCycles_ = rc < 1.0 ? 1u : (rc > 4.0e9 ? 4000000000u : static_cast<uint32_t>(rc));
}

void Node::begin(uint64_t nowUs) {
  lastUpdateUs_ = nowUs;
  phase_ = 0;
  rampFromHz_ = baseHz_;
  targetHz_ = baseHz_;
  rampStartUs_ = nowUs;
  rateOutHz_ = baseHz_;
  correctionHz_ = 0;
  driftHz_ = 0;
  round_ = roundOf(phase_);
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
      if (countDirect() == 0) {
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

// target = mean of the base rates of this node and of every member of the
// group, heard directly or through relays (Joining/Alone peers included: they
// are part of the membership, they just do not pull on the phase).
// Isolated: own base.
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
// includes its phase correction) is held. Corrections only change at round
// boundaries, so within a round the prediction is exact up to clock drift.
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

float Node::predictPeerRate(const PeerInfo &p, uint64_t nowUs) const {
  if (p.rampRemainingUs == 0) {
    return p.rateHz;
  }
  const uint64_t dt = nowUs > p.refTimeUs ? nowUs - p.refTimeUs : 0;
  if (dt >= p.rampRemainingUs) {
    return p.targetHz;
  }
  const float k = static_cast<float>(dt) / static_cast<float>(p.rampRemainingUs);
  return p.rateHz + (p.targetHz - p.rateHz) * k;
}

// Synced direct peers can trigger a phase jump.
bool Node::peerIsSynced(const PeerInfo &p) const { return p.online && p.direct && flagsSynced(p.flags); }

// Established direct peers (synced or alone) own a timeline a joiner should adopt.
bool Node::peerIsEstablished(const PeerInfo &p) const {
  return p.online && p.direct && (p.flags & (kFlagJoining | kFlagLeaving)) == 0;
}

void Node::jumpPhase(Phase to) {
  Event e;
  e.type = EventType::PhaseJump;
  e.value = static_cast<float>(phaseDiffCycles(to, phase_));
  phase_ = to;
  ++phaseEpoch_;
  // The round's correction was computed for the old phase: keep only the
  // learnt drift until the next round boundary.
  round_ = roundOf(phase_);
  correctionHz_ = driftHz_;
  pushEvent(e);
}

// Synced only.
//  - Jump: a direct synced peer AHEAD of us by more than phaseLockWindowCycles
//    means we belong to a different timeline (e.g. two groups merging): jump
//    to the most-advanced one. Peers far BEHIND are ignored - they will jump
//    to us. "Highest phase wins" is deterministic: no leader needed.
//  - Round: at every round boundary roundCorrection() sets the correction
//    for the whole next round.
void Node::updatePhaseLock(uint64_t nowUs) {
  if (nodeState_ != NodeState::Synced) {
    correctionHz_ = 0;
    driftHz_ = 0;
    phaseErrorCycles_ = 0;
    round_ = roundOf(phase_);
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

  const uint32_t r = roundOf(phase_);
  if (r != round_) {
    round_ = r;
    roundCorrection(nowUs);
  }
}

// Round boundary. Every synced member of the network - heard directly, or
// relayed with a snapshot from this or the previous round - counts with equal
// weight:
//   error      = mean(predicted peer phase - own phase, self = 0)
//   correction = drift + error / roundDuration       (constant for the round)
//   drift     += driftGain * clamp(error, what maxDriftPpm can cause in a round) / roundDuration
// All nodes see (almost) the same snapshot, so they all move to the same group
// mean within one round, whatever the topology. The clamp keeps steps (joins,
// target changes) out of the drift estimate: they would overshoot and then
// take many rounds to unlearn.
void Node::roundCorrection(uint64_t nowUs) {
  const double window = cfg_.phaseLockWindowCycles;
  double sum = 0;
  uint16_t n = 1;  // ourselves, error 0
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    const PeerInfo &p = peers_[i];
    if (!p.online || !p.hasSnapshot || !p.snapshotSynced) {
      continue;
    }
    if (static_cast<uint32_t>(round_ - p.snapshotRound) > 1u) {
      continue;  // older: its correction has changed since, the prediction is off
    }
    const double err = phaseDiffCycles(predictPeerPhase(p, nowUs), phase_);
    if (fabs(err) <= window) {
      sum += err;
      ++n;
    }
  }
  const double meanErr = sum / n;
  phaseErrorCycles_ = static_cast<float>(meanErr);

  const float limit = cfg_.maxPhaseCorrection * targetHz_;
  const double roundS = targetHz_ > 0 ? static_cast<double>(roundCycles_) / targetHz_ : 1.0;
  const float closeHz = static_cast<float>(meanErr / roundS);
  const double driftFraction = static_cast<double>(cfg_.maxDriftPpm) * 1e-6;
  const double plausible = driftFraction * roundCycles_;  // cycles a crystal can drift in one round
  const double learn = meanErr > plausible ? plausible : (meanErr < -plausible ? -plausible : meanErr);
  const float driftLimit = static_cast<float>(driftFraction) * targetHz_;
  driftHz_ = clampf(driftHz_ + static_cast<float>(cfg_.driftGain * learn / roundS), -driftLimit, driftLimit);
  correctionHz_ = clampf(driftHz_ + closeHz, -limit, limit);
}

// End of the join window: pick the phase to adopt (direct peers only).
//  - established peers exist (synced, or alone = a group of one): adopt
//    their timeline (mean of those within the lock window of the most
//    advanced one). The joiner adapts; a group never jumps because of a joiner.
//  - only joining peers (e.g. powered on together): the most advanced phase
//    wins, deterministically, without a leader.
void Node::finishJoin(uint64_t nowUs) {
  if (countDirect() == 0) {
    setState(NodeState::Alone, nowUs);
    return;
  }

  bool haveEstablished = false;
  Phase maxEstablished = 0;
  Phase maxAny = phase_;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (!peers_[i].online || !peers_[i].direct) {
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

uint8_t Node::countDirect() const {
  uint8_t n = 0;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (peers_[i].online && peers_[i].direct) {
      ++n;
    }
  }
  return n;
}

// Heard directly, or relayed information fresh enough for its hop count:
// every relay adds up to one broadcast period of delay, more with packet loss.
bool Node::peerIsAlive(const PeerInfo &p, uint64_t nowUs) const {
  if (p.left) {
    return false;
  }
  if (p.direct) {
    return true;
  }
  const uint64_t limit = cfg_.staleUs + static_cast<uint64_t>(p.hops) * kHopSlackPeriods * (cfg_.txPeriodUs + cfg_.txJitterUs);
  return nowUs <= p.lastSeenUs || nowUs - p.lastSeenUs <= limit;
}

int Node::findPeer(uint16_t whoami) const {
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    if (peers_[i].used && peers_[i].whoami == whoami) {
      return i;
    }
  }
  return -1;
}

// A free slot: unused first, then the offline peer known longest ago (a
// tombstone that is still being relayed is kept).
int Node::allocPeer(uint16_t whoami, uint64_t nowUs) {
  int slot = -1;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    const PeerInfo &p = peers_[i];
    if (!p.used) {
      slot = i;
      break;
    }
    if (p.online || (p.left && nowUs - p.leftAtUs <= cfg_.staleUs)) {
      continue;
    }
    if (slot < 0 || p.lastSeenUs < peers_[slot].lastSeenUs) {
      slot = i;
    }
  }
  if (slot >= 0) {
    peers_[slot] = PeerInfo();
    peers_[slot].used = true;
    peers_[slot].whoami = whoami;
    peers_[slot].baseHz = baseHzForWhoami(cfg_, whoami);  // same config on every node
  }
  return slot;
}

void Node::setPeerOnline(PeerInfo &p, bool online, bool leftEvent) {
  if (p.online == online) {
    return;
  }
  p.online = online;
  Event e;
  e.type = online ? EventType::PeerOnline : (leftEvent ? EventType::PeerLeft : EventType::PeerOffline);
  e.whoami = p.whoami;
  pushEvent(e);
}

void Node::markLeft(PeerInfo &p, uint64_t atUs, uint8_t hops) {
  p.left = true;
  p.leftAtUs = atUs;
  p.hops = hops;
  p.direct = false;
  p.hasSnapshot = false;
  setPeerOnline(p, false, true);
}

void Node::expirePeers(uint64_t nowUs) {
  bool anyDirect = false;
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    PeerInfo &p = peers_[i];
    // (guard: lastHeardUs may be slightly ahead if the app's timestamps are)
    if (p.direct && nowUs > p.lastHeardUs && nowUs - p.lastHeardUs > cfg_.staleUs) {
      p.direct = false;
    }
    anyDirect = anyDirect || (p.used && p.direct);
  }
  for (uint8_t i = 0; i < kMaxPeers; ++i) {
    PeerInfo &p = peers_[i];
    // Relayed peers are only reachable through a direct one.
    if (p.online && !(anyDirect && peerIsAlive(p, nowUs))) {
      setPeerOnline(p, false, false);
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

  int found = findPeer(pkt.whoami);

  // Replay protection: while a peer is heard directly its sequence must
  // increase. Once it went silent any sequence is accepted again (it may
  // have rebooted).
  if (found >= 0 && peers_[found].direct && static_cast<int32_t>(pkt.seq - peers_[found].seq) <= 0) {
    return RxResult::Replay;
  }

  if (pkt.flags & kFlagLeaving) {
    if (found >= 0) {
      PeerInfo &p = peers_[found];
      p.seq = pkt.seq;
      p.flags = pkt.flags;
      markLeft(p, nowUs, 0);
    }
    return RxResult::Accepted;
  }

  if (found < 0) {
    found = allocPeer(pkt.whoami, nowUs);
    if (found < 0) {
      return RxResult::TableFull;
    }
  }

  PeerInfo &p = peers_[found];
  p.direct = true;
  p.left = false;
  p.hops = 0;
  p.flags = pkt.flags;
  p.seq = pkt.seq;
  p.rssi = rssi;
  p.lastHeardUs = nowUs;
  if (nowUs > p.lastSeenUs) {
    p.lastSeenUs = nowUs;
  }
  p.baseHz = pkt.baseHz;
  p.hasSnapshot = true;
  p.snapshotSynced = flagsSynced(pkt.flags);
  p.snapshotHops = 0;
  p.snapshotRound = roundOf(pkt.phase);
  p.refTimeUs = refTimeUs;
  p.targetHz = pkt.targetHz;
  p.rateHz = pkt.rateHz;
  p.rampRemainingUs = static_cast<uint32_t>(pkt.rampRemainingMs) * 1000u;
  p.phase = pkt.phase;
  setPeerOnline(p, true, false);

  for (uint8_t k = 0; k < pkt.relayCount; ++k) {
    onRelay(pkt.relays[k], pkt, refTimeUs, nowUs);
  }

  if (nodeState_ == NodeState::Alone) {
    // A lone node is a group of one. A *joining* peer will adopt our phase,
    // so we can be synced right away. Any other peer (alone or synced) is
    // an existing timeline: listen first, then decide in finishJoin().
    setState((pkt.flags & kFlagJoining) ? NodeState::Synced : NodeState::Joining, nowUs);
  }
  return RxResult::Accepted;
}

// One entry of a direct peer's relay list: what the sender knows about
// another node. Its age says when anyone last heard that node directly.
void Node::onRelay(const RelayEntry &e, const Packet &pkt, uint64_t refTimeUs, uint64_t nowUs) {
  if (e.whoami == whoami_ || e.whoami == pkt.whoami) {
    return;
  }
  const uint64_t ageUs = static_cast<uint64_t>(e.ageUnits) * kRelayAgeUnitUs;
  const uint64_t seenUs = refTimeUs > ageUs ? refTimeUs - ageUs : 0;
  uint8_t hops = static_cast<uint8_t>((e.info & kRelayHopsMask) + 1);
  if (hops > kMaxHops) {
    hops = kMaxHops;
  }
  int idx = findPeer(e.whoami);

  if (e.info & kRelayLeft) {
    // Forget the peer, unless we know of a later sign of life.
    if (idx >= 0 && !peers_[idx].left && seenUs > peers_[idx].lastSeenUs) {
      markLeft(peers_[idx], seenUs, hops);
    }
    return;
  }

  if (idx >= 0 && peers_[idx].left && seenUs <= peers_[idx].leftAtUs) {
    return;  // older than its leaving
  }
  if (idx < 0) {
    const uint64_t limit = cfg_.staleUs + static_cast<uint64_t>(hops) * kHopSlackPeriods * (cfg_.txPeriodUs + cfg_.txJitterUs);
    if (nowUs > seenUs && nowUs - seenUs > limit) {
      return;  // already stale
    }
    idx = allocPeer(e.whoami, nowUs);
    if (idx < 0) {
      return;  // table full
    }
  }

  PeerInfo &p = peers_[idx];
  p.left = false;
  if (seenUs > p.lastSeenUs || p.lastSeenUs == 0) {
    p.lastSeenUs = seenUs;
    if (!p.direct) {
      p.hops = hops;
    }
  }

  // Phase snapshot, reconstructed relative to the sender (whose phase this
  // very packet gives exactly). Never overrides a direct snapshot.
  if (!p.direct && (e.info & kRelayPhase)) {
    const Phase ph = phaseAddCycles(pkt.phase, e.phaseOffset * kRelayPhaseUnitCycles);
    const uint32_t r = roundOf(ph);
    const bool newerRound = static_cast<int32_t>(r - p.snapshotRound) > 0;
    if (!p.hasSnapshot || newerRound || (r == p.snapshotRound && hops <= p.snapshotHops)) {
      const float rateDiffHz = static_cast<float>(e.rateDiff * kRelayRateUnit * cfg_.commonBaseHz);
      p.hasSnapshot = true;
      p.snapshotSynced = true;
      p.snapshotHops = hops;
      p.snapshotRound = r;
      p.refTimeUs = refTimeUs;
      p.phase = ph;
      p.rateHz = pkt.rateHz + rateDiffHz;
      p.targetHz = pkt.targetHz + rateDiffHz;  // the sender's ramp, shifted
      p.rampRemainingUs = static_cast<uint32_t>(pkt.rampRemainingMs) * 1000u;
    }
  }

  if (peerIsAlive(p, nowUs)) {
    setPeerOnline(p, true, false);
  }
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

  // Relay list: every member we know, plus fresh tombstones. A leaving
  // packet carries none.
  const double rateUnitHz = kRelayRateUnit * cfg_.commonBaseHz;
  for (uint8_t i = 0; i < kMaxPeers && !leavingPending_; ++i) {
    const PeerInfo &p = peers_[i];
    if (!p.used || pkt.relayCount >= kMaxRelayEntries) {
      continue;
    }
    RelayEntry e;
    e.whoami = p.whoami;
    if (p.left) {
      if (p.hops >= kMaxHops || nowUs < p.leftAtUs || nowUs - p.leftAtUs > cfg_.staleUs) {
        continue;
      }
      e.ageUnits = ageUnits(nowUs, p.leftAtUs);
      e.info = static_cast<uint8_t>(p.hops | kRelayLeft);
    } else if (p.online) {
      const uint8_t hops = p.direct ? 0 : p.hops;
      e.ageUnits = ageUnits(nowUs, p.lastSeenUs);
      if (hops >= kMaxHops || e.ageUnits == 255) {
        continue;
      }
      e.info = hops;
      // Phase relative to ours - only while the snapshot is still in the
      // round it was taken in (the peer's correction has not changed since).
      if (p.hasSnapshot && p.snapshotSynced && rateUnitHz > 0) {
        const Phase ph = predictPeerPhase(p, nowUs);
        int16_t offset;
        int16_t rateDiff;
        if (roundOf(ph) == p.snapshotRound &&
            toInt16(phaseDiffCycles(ph, pkt.phase) / kRelayPhaseUnitCycles, offset) &&
            toInt16((predictPeerRate(p, nowUs) - rateOutHz_) / rateUnitHz, rateDiff)) {
          e.info |= kRelayPhase;
          e.phaseOffset = offset;
          e.rateDiff = rateDiff;
        }
      }
    } else {
      continue;
    }
    pkt.relays[pkt.relayCount++] = e;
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
    peers_[i] = PeerInfo();  // forget the group: rejoining starts clean
  }
  setState(NodeState::Isolated, nowUs);
  leavingPending_ = true;
  leaveAttempts_ = 0;
  nextTxUs_ = nowUs;  // send the leaving packet right away
  correctionHz_ = 0;
  driftHz_ = 0;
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
  state_.round = round_;
  state_.driftHz = driftHz_;
  state_.onlinePeers = countOnline();
  state_.directPeers = countDirect();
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
