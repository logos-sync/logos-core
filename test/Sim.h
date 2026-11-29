#pragma once

// Tiny discrete-time network simulator for logos-core.
//
// Shared by the unit tests (test/test_node) and the browser simulator
// (logos-configurator, simulator/). It drives real logos::Node objects - no protocol or
// consensus logic lives here.
//
// Every node has its own local clock (offset + drift in ppm) like real
// boards. Radio: ideal broadcast channel (no collisions, no airtime) with
// optional per-link cut, per-node radio cut, packet loss and receive-timestamp
// noise.

#include <math.h>
#include <stdint.h>

#include <functional>
#include <memory>
#include <vector>

#include "logos/Node.h"

struct SimNode {
  SimNode(const logos::Config &cfg, uint16_t whoami, uint32_t seed) : node(cfg, whoami, seed) {}
  logos::Node node;
  uint64_t offsetUs = 0;
  double ppm = 0;
  uint64_t bootAtUs = 0;  // global time
  bool powered = false;
  bool removed = false;   // powered off for good
  bool radioOff = false;  // radio cut (out of range / interference): the node is not told
  uint32_t txCount = 0;
  uint32_t rxCount = 0;   // accepted packets
  uint64_t lastTxUs = 0;  // global time of the last transmission

  uint64_t local(uint64_t globalUs) const {
    return offsetUs + static_cast<uint64_t>(static_cast<double>(globalUs) * (1.0 + ppm * 1e-6));
  }
};

class Sim {
 public:
  explicit Sim(const logos::Config &cfg) : cfg_(cfg) {}

  size_t add(uint16_t whoami, uint64_t bootAtUs = 0, uint64_t offsetUs = 0, double ppm = 0) {
    std::unique_ptr<SimNode> n(new SimNode(cfg_, whoami, 1000u + static_cast<uint32_t>(nodes_.size()) * 7919u));
    n->offsetUs = offsetUs;
    n->ppm = ppm;
    n->bootAtUs = bootAtUs;
    nodes_.push_back(std::move(n));
    for (auto &row : link_) row.push_back(true);
    link_.push_back(std::vector<bool>(nodes_.size(), true));
    return nodes_.size() - 1;
  }

  // Power a node off for good (its index stays valid).
  void remove(size_t i) { nodes_[i]->removed = true; }
  bool removed(size_t i) const { return nodes_[i]->removed; }

  void setLink(size_t a, size_t b, bool up) {
    link_[a][b] = up;
    link_[b][a] = up;
  }

  // Cut all radio traffic of one node without telling it.
  void setRadio(size_t i, bool on) { nodes_[i]->radioOff = !on; }

  void setRxNoiseUs(uint32_t n) { rxNoiseUs_ = n; }
  void setLossPercent(double p) { lossPercent_ = p; }

  void isolate(size_t i, bool on) { nodes_[i]->node.setIsolated(on, local(i)); }

  // Called for every library event: (node index, event).
  std::function<void(size_t, const logos::Event &)> onEvent;

  logos::Node &node(size_t i) { return nodes_[i]->node; }
  const SimNode &simNode(size_t i) const { return *nodes_[i]; }
  const logos::SyncState &state(size_t i) { return nodes_[i]->node.state(); }
  uint64_t local(size_t i) const { return nodes_[i]->local(now_); }
  uint64_t now() const { return now_; }
  size_t size() const { return nodes_.size(); }

  logos::Phase phase(size_t i) const { return nodes_[i]->node.phaseAt(local(i)); }

  // Largest pairwise phase difference (cycles) among the given nodes, all
  // sampled at the same global instant.
  double phaseSpread(const std::vector<size_t> &ids) const {
    double maxD = 0;
    for (size_t a = 0; a < ids.size(); ++a) {
      for (size_t b = a + 1; b < ids.size(); ++b) {
        const double d = fabs(logos::phaseDiffCycles(phase(ids[a]), phase(ids[b])));
        if (d > maxD) maxD = d;
      }
    }
    return maxD;
  }

  void run(uint64_t durationUs, uint64_t stepUs = 1000) {
    const uint64_t end = now_ + durationUs;
    while (now_ < end) {
      now_ += stepUs;
      step();
    }
  }

  uint32_t packetsSent = 0;

 private:
  void step() {
    for (size_t i = 0; i < nodes_.size(); ++i) {
      SimNode &n = *nodes_[i];
      if (n.removed) continue;
      if (!n.powered) {
        if (now_ >= n.bootAtUs) {
          n.powered = true;
          n.node.begin(n.local(now_));
        }
        continue;
      }
      const uint64_t t = n.local(now_);
      n.node.update(t);
      if (n.node.txDue(t)) {
        uint8_t buf[logos::kMaxPacketLen];
        const size_t len = n.node.buildPacket(buf, sizeof(buf), t);
        ++packetsSent;
        ++n.txCount;
        n.lastTxUs = now_;
        for (size_t j = 0; j < nodes_.size(); ++j) {
          SimNode &r = *nodes_[j];
          if (j == i || !r.powered || r.removed || !link_[i][j] || n.radioOff || r.radioOff) continue;
          if (lossPercent_ > 0 && (rand32() % 10000) < lossPercent_ * 100.0) continue;
          const uint64_t tj = r.local(now_);
          const int64_t noise = rxNoiseUs_ ? static_cast<int64_t>(rand32() % (2 * rxNoiseUs_ + 1)) - rxNoiseUs_ : 0;
          if (r.node.onPacket(buf, len, static_cast<uint64_t>(static_cast<int64_t>(tj) + noise), -60, tj + rxNoiseUs_) ==
              logos::RxResult::Accepted) {
            ++r.rxCount;
          }
        }
        n.node.onTxDone(true, t);
      }
      logos::Event e;
      while (n.node.pollEvent(e)) {
        if (onEvent) onEvent(i, e);
      }
    }
  }

  uint32_t rand32() {
    seed_ ^= seed_ << 13;
    seed_ ^= seed_ >> 17;
    seed_ ^= seed_ << 5;
    return seed_;
  }

  logos::Config cfg_;
  std::vector<std::unique_ptr<SimNode>> nodes_;
  std::vector<std::vector<bool>> link_;
  uint64_t now_ = 0;
  uint32_t rxNoiseUs_ = 0;
  double lossPercent_ = 0;
  uint32_t seed_ = 12345;
};
