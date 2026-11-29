#include <math.h>
#include <unity.h>

#include <vector>

#include "../Sim.h"
#include "logos/Identity.h"

using namespace logos;

static const uint64_t kSec = 1000000;

// Ids chosen for well-separated bases with the default config:
//   slot = id * 1000 >> 16
static const uint16_t kIdLow = 1000;    // slot  15 -> 122.90 Hz
static const uint16_t kIdHigh = 60000;  // slot 915 -> 147.40 Hz
static const uint16_t kIdMid = 30000;   // slot 457 -> 134.93 Hz

static Config testConfig() {
  Config cfg;
  cfg.netId = 3;
  for (int i = 0; i < 16; ++i) cfg.key[i] = static_cast<uint8_t>(0xA0 + i);
  return cfg;
}

static const float kHzLow = baseHzForWhoami(testConfig(), kIdLow);
static const float kHzMid = baseHzForWhoami(testConfig(), kIdMid);
static const float kHzHigh = baseHzForWhoami(testConfig(), kIdHigh);

// Tolerances in time and in relative terms, so they mean the same at any base rate:
// a phase spread of `ms` milliseconds, a rate error of `ppm`.
static double cyclesFor(double ms) { return ms * 1e-3 * testConfig().commonBaseHz; }
static double hzFor(double ppm) { return ppm * 1e-6 * testConfig().commonBaseHz; }

void setUp() {}
void tearDown() {}

// ---------------------------------------------------------------------------

static void test_bases_of_test_ids() {
  Config cfg = testConfig();
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 122.8983, baseHzForWhoami(cfg, kIdLow));
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 147.3963, baseHzForWhoami(cfg, kIdHigh));
  TEST_ASSERT_FLOAT_WITHIN(1e-3, 134.9295, baseHzForWhoami(cfg, kIdMid));
}

static void test_lone_node_goes_alone_at_base_rate() {
  Sim sim(testConfig());
  sim.add(kIdLow);
  sim.run(5 * kSec);

  const SyncState &s = sim.state(0);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(s.state));
  TEST_ASSERT_FLOAT_WITHIN(1e-5, kHzLow, s.rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-5, kHzLow, s.targetHz);
  // phase = base * elapsed (booted at the first 1 ms step)
  TEST_ASSERT_FLOAT_WITHIN(0.01, kHzLow * 4.999, phaseWholeCycles(sim.phase(0)) + phaseFraction(sim.phase(0)));
}

// Converge two nodes with different clocks; node 1 boots later and must adopt
// node 0's timeline (node 0 never jumps).
static void converge_pair(Sim &sim) {
  sim.setRxNoiseUs(200);
  sim.add(kIdLow, 0, 0, -30.0);
  sim.add(kIdHigh, 500000, 777777, +40.0);
  sim.run(20 * kSec);
}

static void test_two_nodes_converge_rate_and_phase() {
  Sim sim(testConfig());
  converge_pair(sim);

  const float mean = 0.5f * (kHzLow + kHzHigh);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_FLOAT_WITHIN(1e-4, mean, sim.state(i).targetHz);
    TEST_ASSERT_FLOAT_WITHIN(hzFor(200), mean, sim.state(i).rateHz);
    TEST_ASSERT_EQUAL_UINT8(1, sim.state(i).onlinePeers);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < cyclesFor(1.0));
  TEST_ASSERT_EQUAL_UINT32(0, sim.state(0).phaseEpoch);  // the established node never jumps
  TEST_ASSERT_EQUAL_UINT32(1, sim.state(1).phaseEpoch);  // the joiner adopted once
}

static void test_isolation_and_rejoin() {
  Sim sim(testConfig());
  converge_pair(sim);
  const uint32_t epochB = sim.state(1).phaseEpoch;

  sim.isolate(0, true);
  sim.run(3 * kSec);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Isolated), static_cast<int>(sim.state(0).state));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(sim.state(1).state));
  // both ramped back to their own base
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzLow, sim.state(0).rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzHigh, sim.state(1).rateHz);

  sim.run(10 * kSec);  // drift apart by ~245 cycles
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) > 10.0);

  const uint32_t epochA = sim.state(0).phaseEpoch;
  sim.isolate(0, false);
  sim.run(10 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < cyclesFor(1.0));
  TEST_ASSERT_EQUAL_UINT32(epochA + 1, sim.state(0).phaseEpoch);  // the rejoining node adopted
  TEST_ASSERT_EQUAL_UINT32(epochB, sim.state(1).phaseEpoch);      // the remaining group did not jump
}

// A group of two stays synced while a third node is isolated; when it comes
// back only the returning node jumps.
static void test_rejoin_into_group_of_two() {
  Config cfg = testConfig();
  Sim sim(cfg);
  sim.setRxNoiseUs(200);
  sim.add(kIdLow, 0, 0, -20.0);
  sim.add(kIdHigh, 200000, 5000000, +35.0);
  sim.add(30000, 400000, 9000000, 0.0);  // kIdMid
  sim.run(20 * kSec);
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1, 2}) < cyclesFor(1.0));

  const uint32_t epoch0 = sim.state(0).phaseEpoch;
  const uint32_t epoch1 = sim.state(1).phaseEpoch;
  sim.isolate(2, true);
  sim.run(10 * kSec);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(0).state));
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 0.5f * (kHzLow + kHzHigh), sim.state(0).targetHz);  // mean of the two remaining bases
  TEST_ASSERT_FLOAT_WITHIN(1e-4, baseHzForWhoami(cfg, 30000), sim.state(2).rateHz);

  sim.isolate(2, false);
  sim.run(10 * kSec);
  for (size_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1, 2}) < cyclesFor(1.0));
  TEST_ASSERT_EQUAL_UINT32(epoch0, sim.state(0).phaseEpoch);
  TEST_ASSERT_EQUAL_UINT32(epoch1, sim.state(1).phaseEpoch);
}

static void test_leaving_peer_removed_immediately() {
  Sim sim(testConfig());
  converge_pair(sim);
  sim.isolate(0, true);
  sim.run(10000);  // 10 ms: leaving packet delivered, far below the stale timeout
  TEST_ASSERT_EQUAL_UINT8(0, sim.state(1).onlinePeers);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzHigh, sim.state(1).targetHz);
}

static void test_link_loss_then_merge() {
  Sim sim(testConfig());
  converge_pair(sim);

  sim.setLink(0, 1, false);  // e.g. interference
  sim.run(10 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzLow, sim.state(0).rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzHigh, sim.state(1).rateHz);

  sim.setLink(0, 1, true);
  sim.run(15 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_FLOAT_WITHIN(hzFor(200), 0.5f * (kHzLow + kHzHigh), sim.state(i).rateHz);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < cyclesFor(1.0));
}

static void test_sixteen_nodes_staggered_boot() {
  Config cfg = testConfig();
  Sim sim(cfg);
  sim.setRxNoiseUs(300);

  uint32_t lcg = 2024;
  auto next = [&lcg]() {
    lcg = lcg * 1664525u + 1013904223u;
    return lcg >> 8;
  };

  std::vector<size_t> ids;
  double sumBase = 0;
  for (int i = 0; i < 16; ++i) {
    const uint16_t whoami = static_cast<uint16_t>(1 + i * 4093 + (next() % 1000));  // distinct
    const uint64_t bootAt = next() % (4 * kSec);
    const uint64_t offset = next() % (100 * kSec);
    const double ppm = static_cast<double>(static_cast<int>(next() % 101) - 50);
    ids.push_back(sim.add(whoami, bootAt, offset, ppm));
    sumBase += baseHzForWhoami(cfg, whoami);
  }
  const double meanBase = sumBase / 16.0;

  sim.run(40 * kSec);
  for (size_t i : ids) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_EQUAL_UINT8(15, sim.state(i).onlinePeers);
    TEST_ASSERT_FLOAT_WITHIN(1e-3, meanBase, sim.state(i).targetHz);
    TEST_ASSERT_FLOAT_WITHIN(hzFor(200), meanBase, sim.state(i).rateHz);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread(ids) < cyclesFor(2.0));
}

// ---------------------------------------------------------------------------
// Multi-hop: nodes that do not hear each other (relay lists)
// ---------------------------------------------------------------------------


// Only neighbours i, i+1 hear each other.
static void makeChain(Sim &sim, size_t n) {
  for (size_t a = 0; a < n; ++a) {
    for (size_t b = a + 1; b < n; ++b) {
      if (b != a + 1) sim.setLink(a, b, false);
    }
  }
}

static const PeerInfo *peerOf(Node &n, uint16_t whoami) {
  for (uint8_t i = 0; i < Node::kMaxPeers; ++i) {
    if (n.peer(i).used && n.peer(i).whoami == whoami) return &n.peer(i);
  }
  return nullptr;
}

// A - B - C: A and C never hear each other, yet all three agree on
// membership, target and phase.
static void chain_of_three(Sim &sim) {
  sim.setRxNoiseUs(200);
  sim.add(kIdLow, 0, 0, -20.0);
  sim.add(kIdMid, 300000, 4000000, 0.0);
  sim.add(kIdHigh, 600000, 9000000, +20.0);
  makeChain(sim, 3);
  sim.run(60 * kSec);
}

static void test_chain_of_three_knows_everyone() {
  Sim sim(testConfig());
  chain_of_three(sim);

  const float mean = (kHzLow + kHzMid + kHzHigh) / 3.0f;
  const uint8_t direct[3] = {1, 2, 1};
  for (size_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_EQUAL_UINT8(2, sim.state(i).onlinePeers);
    TEST_ASSERT_EQUAL_UINT8(direct[i], sim.state(i).directPeers);
    TEST_ASSERT_FLOAT_WITHIN(1e-4, mean, sim.state(i).targetHz);
  }
  const PeerInfo *far = peerOf(sim.node(0), kIdHigh);
  TEST_ASSERT_NOT_NULL(far);
  TEST_ASSERT_TRUE(far->online);
  TEST_ASSERT_FALSE(far->direct);
  TEST_ASSERT_EQUAL_UINT8(1, far->hops);
  TEST_ASSERT_TRUE(far->hasSnapshot);  // its phase arrives through B
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1, 2}) < cyclesFor(1.0));
}

// The button on C: A hears about it through B within one broadcast period,
// long before any timeout.
static void test_leaving_propagates_through_relays() {
  Sim sim(testConfig());
  chain_of_three(sim);
  int leftAtA = 0;
  sim.onEvent = [&leftAtA](size_t i, const Event &e) {
    if (i == 0 && e.type == EventType::PeerLeft && e.whoami == kIdHigh) ++leftAtA;
  };
  sim.isolate(2, true);
  sim.run(2500000);  // B's next broadcast is at most txPeriod + jitter away
  TEST_ASSERT_EQUAL_INT(1, leftAtA);
  TEST_ASSERT_EQUAL_UINT8(1, sim.state(0).onlinePeers);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 0.5f * (kHzLow + kHzMid), sim.state(0).targetHz);

  sim.run(30 * kSec);  // the tombstone must not come back as a member
  TEST_ASSERT_EQUAL_UINT8(1, sim.state(0).onlinePeers);
}

// A powered-off node at the far end of A - B - C - D ages out everywhere and
// is not kept alive by the others relaying it to each other.
static void test_dead_node_expires_everywhere_without_ghosts() {
  Config cfg = testConfig();
  Sim sim(cfg);
  sim.setRxNoiseUs(200);
  const uint16_t ids[4] = {kIdLow, kIdMid, kIdHigh, 12345};
  for (size_t i = 0; i < 4; ++i) sim.add(ids[i], i * 300000, i * 3000000, 0.0);
  makeChain(sim, 4);
  sim.run(60 * kSec);
  for (size_t i = 0; i < 4; ++i) TEST_ASSERT_EQUAL_UINT8(3, sim.state(i).onlinePeers);

  sim.remove(3);
  // 3 hops from A: stale after staleUs + 3 * 2 * (period + jitter) = 19.2 s
  sim.run(25 * kSec);
  const float mean3 = (baseHzForWhoami(cfg, ids[0]) + baseHzForWhoami(cfg, ids[1]) + baseHzForWhoami(cfg, ids[2])) / 3.0f;
  for (size_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_UINT8(2, sim.state(i).onlinePeers);
    TEST_ASSERT_FLOAT_WITHIN(1e-4, mean3, sim.state(i).targetHz);
  }
  sim.run(60 * kSec);
  for (size_t i = 0; i < 3; ++i) TEST_ASSERT_EQUAL_UINT8(2, sim.state(i).onlinePeers);
}

// A loses its only link: it does not keep the peers it knew through B.
static void test_losing_only_link_drops_relayed_peers() {
  Sim sim(testConfig());
  chain_of_three(sim);
  sim.setLink(0, 1, false);
  sim.run(8 * kSec);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(sim.state(0).state));
  TEST_ASSERT_EQUAL_UINT8(0, sim.state(0).onlinePeers);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, kHzLow, sim.state(0).rateHz);
  sim.run(20 * kSec);  // B and C: the relayed copy of A ages out too
  for (size_t i = 1; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_EQUAL_UINT8(1, sim.state(i).onlinePeers);
    TEST_ASSERT_FLOAT_WITHIN(1e-4, 0.5f * (kHzMid + kHzHigh), sim.state(i).targetHz);
  }
}

// Six nodes in a line with clock drift: one target everywhere, and the ends
// (5 hops apart) stay within 1 ms.
static void test_long_chain_locks_phase_end_to_end() {
  Config cfg = testConfig();
  Sim sim(cfg);
  sim.setRxNoiseUs(100);
  std::vector<size_t> ids;
  double sumBase = 0;
  for (size_t i = 0; i < 6; ++i) {
    const uint16_t whoami = static_cast<uint16_t>(1000 + i * 9973);
    ids.push_back(sim.add(whoami, i * 250000, i * 7000000, 20.0 - 8.0 * static_cast<double>(i)));
    sumBase += baseHzForWhoami(cfg, whoami);
  }
  makeChain(sim, 6);
  sim.run(300 * kSec);

  double maxSpread = 0;
  for (int k = 0; k < 60; ++k) {
    sim.run(kSec);
    const double s = sim.phaseSpread(ids);
    if (s > maxSpread) maxSpread = s;
  }
  for (size_t i : ids) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_EQUAL_UINT8(5, sim.state(i).onlinePeers);
    TEST_ASSERT_FLOAT_WITHIN(1e-3, sumBase / 6.0, sim.state(i).targetHz);
  }
  TEST_ASSERT_TRUE(maxSpread < cyclesFor(1.0));
}

// ---------------------------------------------------------------------------
// Direct API tests
// ---------------------------------------------------------------------------

static void test_replay_duplicate_id_and_bad_key() {
  Config cfg = testConfig();
  Node rx(cfg, 100, 1);
  Node tx(cfg, 200, 2);
  rx.begin(0);
  tx.begin(0);

  uint8_t buf[kMaxPacketLen];
  size_t len = tx.buildPacket(buf, sizeof(buf), 1000);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RxResult::Accepted), static_cast<int>(rx.onPacket(buf, len, 1000, -50, 1100)));
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RxResult::Replay), static_cast<int>(rx.onPacket(buf, len, 1000, -50, 1200)));

  Node twin(cfg, 100, 3);  // same whoami as rx
  twin.begin(0);
  len = twin.buildPacket(buf, sizeof(buf), 2000);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RxResult::OwnId), static_cast<int>(rx.onPacket(buf, len, 2000, -50, 2100)));

  Config other = cfg;
  other.key[0] ^= 0xFF;
  Node stranger(other, 300, 4);
  stranger.begin(0);
  len = stranger.buildPacket(buf, sizeof(buf), 3000);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RxResult::BadMac), static_cast<int>(rx.onPacket(buf, len, 3000, -50, 3100)));
}

static void test_tx_schedule_period_jitter_and_retry() {
  Config cfg = testConfig();
  Node n(cfg, 100, 42);
  n.begin(0);

  uint64_t t = 0;
  while (!n.txDue(t)) t += 1000;
  TEST_ASSERT_TRUE(t <= cfg.txPeriodUs + 1000);

  for (int k = 0; k < 50; ++k) {
    n.onTxDone(true, t);
    uint64_t next = t;
    while (!n.txDue(next)) next += 1000;
    const uint64_t gap = next - t;
    TEST_ASSERT_TRUE(gap + 1000 >= cfg.txPeriodUs - cfg.txJitterUs);
    TEST_ASSERT_TRUE(gap <= cfg.txPeriodUs + cfg.txJitterUs + 1000);
    t = next;
  }

  n.onTxDone(false, t);  // channel busy
  uint64_t next = t;
  while (!n.txDue(next)) next += 1000;
  TEST_ASSERT_TRUE(next - t + 1000 >= cfg.txRetryMinUs);
  TEST_ASSERT_TRUE(next - t <= cfg.txRetryMaxUs + 1000);
}

static void test_isolated_node_is_silent_after_leaving_packet() {
  Config cfg = testConfig();
  Node n(cfg, 100, 42);
  n.begin(0);
  n.setIsolated(true, 1000);
  TEST_ASSERT_TRUE(n.txDue(1000));
  uint8_t buf[kMaxPacketLen];
  TEST_ASSERT_EQUAL_UINT32(kMinPacketLen, n.buildPacket(buf, sizeof(buf), 1000));
  Packet p;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kMinPacketLen, cfg.netId, cfg.key, p)));
  TEST_ASSERT_TRUE(p.flags & kFlagLeaving);
  n.onTxDone(true, 1000);
  for (uint64_t t = 1000; t < 20 * kSec; t += 10000) {
    n.update(t);
    TEST_ASSERT_FALSE(n.txDue(t));
  }
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_bases_of_test_ids);
  RUN_TEST(test_lone_node_goes_alone_at_base_rate);
  RUN_TEST(test_two_nodes_converge_rate_and_phase);
  RUN_TEST(test_isolation_and_rejoin);
  RUN_TEST(test_rejoin_into_group_of_two);
  RUN_TEST(test_leaving_peer_removed_immediately);
  RUN_TEST(test_link_loss_then_merge);
  RUN_TEST(test_sixteen_nodes_staggered_boot);
  RUN_TEST(test_chain_of_three_knows_everyone);
  RUN_TEST(test_leaving_propagates_through_relays);
  RUN_TEST(test_dead_node_expires_everywhere_without_ghosts);
  RUN_TEST(test_losing_only_link_drops_relayed_peers);
  RUN_TEST(test_long_chain_locks_phase_end_to_end);
  RUN_TEST(test_replay_duplicate_id_and_bad_key);
  RUN_TEST(test_tx_schedule_period_jitter_and_retry);
  RUN_TEST(test_isolated_node_is_silent_after_leaving_packet);
  return UNITY_END();
}
