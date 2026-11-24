#include <math.h>
#include <unity.h>

#include <vector>

#include "../../tools/sim/Sim.h"
#include "logos/Identity.h"

using namespace logos;

static const uint64_t kSec = 1000000;

// Ids chosen for well-separated bases with the default config:
//   slot = id * 1000 >> 16
static const uint16_t kIdLow = 1000;    // slot  15 -> 45.15 Hz
static const uint16_t kIdHigh = 60000;  // slot 915 -> 54.15 Hz

static Config testConfig() {
  Config cfg;
  cfg.netId = 3;
  for (int i = 0; i < 16; ++i) cfg.key[i] = static_cast<uint8_t>(0xA0 + i);
  return cfg;
}

void setUp() {}
void tearDown() {}

// ---------------------------------------------------------------------------

static void test_bases_of_test_ids() {
  Config cfg = testConfig();
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 45.15, baseHzForWhoami(cfg, kIdLow));
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 54.15, baseHzForWhoami(cfg, kIdHigh));
}

static void test_lone_node_goes_alone_at_base_rate() {
  Sim sim(testConfig());
  sim.add(kIdLow);
  sim.run(5 * kSec);

  const SyncState &s = sim.state(0);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(s.state));
  TEST_ASSERT_FLOAT_WITHIN(1e-5, 45.15, s.rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-5, 45.15, s.targetHz);
  // phase = base * elapsed (booted at the first 1 ms step)
  TEST_ASSERT_FLOAT_WITHIN(0.01, 45.15 * 4.999, phaseWholeCycles(sim.phase(0)) + phaseFraction(sim.phase(0)));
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

  const float mean = 0.5f * (45.15f + 54.15f);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_FLOAT_WITHIN(1e-4, mean, sim.state(i).targetHz);
    TEST_ASSERT_FLOAT_WITHIN(0.01, mean, sim.state(i).rateHz);
    TEST_ASSERT_EQUAL_UINT8(1, sim.state(i).onlinePeers);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < 0.05);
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
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 45.15, sim.state(0).rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 54.15, sim.state(1).rateHz);

  sim.run(10 * kSec);  // drift apart by ~90 cycles
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) > 10.0);

  const uint32_t epochA = sim.state(0).phaseEpoch;
  sim.isolate(0, false);
  sim.run(10 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < 0.05);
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
  sim.add(30000, 400000, 9000000, 0.0);  // slot 457 -> 49.57 Hz
  sim.run(20 * kSec);
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1, 2}) < 0.05);

  const uint32_t epoch0 = sim.state(0).phaseEpoch;
  const uint32_t epoch1 = sim.state(1).phaseEpoch;
  sim.isolate(2, true);
  sim.run(10 * kSec);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(0).state));
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 49.65, sim.state(0).targetHz);  // mean of the two remaining bases
  TEST_ASSERT_FLOAT_WITHIN(1e-4, baseHzForWhoami(cfg, 30000), sim.state(2).rateHz);

  sim.isolate(2, false);
  sim.run(10 * kSec);
  for (size_t i = 0; i < 3; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1, 2}) < 0.05);
  TEST_ASSERT_EQUAL_UINT32(epoch0, sim.state(0).phaseEpoch);
  TEST_ASSERT_EQUAL_UINT32(epoch1, sim.state(1).phaseEpoch);
}

static void test_leaving_peer_removed_immediately() {
  Sim sim(testConfig());
  converge_pair(sim);
  sim.isolate(0, true);
  sim.run(10000);  // 10 ms: leaving packet delivered, far below the stale timeout
  TEST_ASSERT_EQUAL_UINT8(0, sim.state(1).onlinePeers);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 54.15, sim.state(1).targetHz);
}

static void test_link_loss_then_merge() {
  Sim sim(testConfig());
  converge_pair(sim);

  sim.setLink(0, 1, false);  // e.g. interference
  sim.run(10 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Alone), static_cast<int>(sim.state(i).state));
  }
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 45.15, sim.state(0).rateHz);
  TEST_ASSERT_FLOAT_WITHIN(1e-4, 54.15, sim.state(1).rateHz);

  sim.setLink(0, 1, true);
  sim.run(15 * kSec);
  for (size_t i = 0; i < 2; ++i) {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(NodeState::Synced), static_cast<int>(sim.state(i).state));
    TEST_ASSERT_FLOAT_WITHIN(0.01, 49.65, sim.state(i).rateHz);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread({0, 1}) < 0.05);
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
    TEST_ASSERT_FLOAT_WITHIN(0.01, meanBase, sim.state(i).rateHz);
  }
  TEST_ASSERT_TRUE(sim.phaseSpread(ids) < 0.1);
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

  uint8_t buf[64];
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
  uint8_t buf[64];
  TEST_ASSERT_EQUAL_UINT32(kPacketLen, n.buildPacket(buf, sizeof(buf), 1000));
  Packet p;
  TEST_ASSERT_EQUAL_INT(static_cast<int>(DecodeResult::Ok), static_cast<int>(decodePacket(buf, kPacketLen, cfg.netId, cfg.key, p)));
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
  RUN_TEST(test_replay_duplicate_id_and_bad_key);
  RUN_TEST(test_tx_schedule_period_jitter_and_retry);
  RUN_TEST(test_isolated_node_is_silent_after_leaving_packet);
  return UNITY_END();
}
