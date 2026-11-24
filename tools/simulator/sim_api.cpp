// Thin C API between the browser UI (ui.js) and the logos-core library.
//
// Everything LOGOS-specific (identity, consensus, phase lock, packets, MAC)
// runs in the real library code in src/logos, driven by tools/sim/Sim.h.
// This file only creates nodes, forwards button presses and reads values out.

#include <stdint.h>
#include <stdio.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "Sim.h"
#include "logos/Identity.h"

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#define API extern "C" EMSCRIPTEN_KEEPALIVE
#else
#define API extern "C"
#endif

namespace {

struct Meta {
  uint16_t whoami;
  double ppm;
  bool isolated;
  bool radioOff;
};

logos::Config g_cfg;
std::unique_ptr<Sim> g_sim;
std::vector<Meta> g_meta;  // same indices as the Sim
std::deque<std::string> g_events;
std::string g_eventOut;
double g_lossPercent = 0;
uint32_t g_noiseUs = 0;
double g_maxDriftPpm = 0;
double g_pendingUs = 0;
uint32_t g_rng = 0x9e3779b9u;

uint32_t rnd() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 17;
  g_rng ^= g_rng << 5;
  return g_rng;
}

double timeS() { return g_sim ? static_cast<double>(g_sim->now()) * 1e-6 : 0.0; }

void logEvent(size_t i, const logos::Event &e) {
  char buf[160];
  const double t = timeS();
  const unsigned me = g_meta[i].whoami;
  switch (e.type) {
    case logos::EventType::StateChanged:
      snprintf(buf, sizeof(buf), "%9.3f  %04X  %s -> %s", t, me, logos::toString(e.from), logos::toString(e.to));
      break;
    case logos::EventType::TargetChanged:
      snprintf(buf, sizeof(buf), "%9.3f  %04X  target %.4f Hz", t, me, static_cast<double>(e.value));
      break;
    case logos::EventType::PhaseJump:
      snprintf(buf, sizeof(buf), "%9.3f  %04X  phase jump %+.3f cycles", t, me, static_cast<double>(e.value));
      break;
    default:
      snprintf(buf, sizeof(buf), "%9.3f  %04X  %s %04X", t, me, logos::toString(e.type), e.whoami);
      break;
  }
  g_events.push_back(buf);
  if (g_events.size() > 500) g_events.pop_front();
}

size_t addToSim(const Meta &m) {
  // Random clock offset: the boards do not share a time base.
  const uint64_t offset = (static_cast<uint64_t>(rnd()) << 8) | (rnd() & 0xff);
  const size_t i = g_sim->add(m.whoami, g_sim->now(), offset, m.ppm);
  g_sim->setRadio(i, !m.radioOff);
  return i;
}

void buildSim() {
  g_sim.reset(new Sim(g_cfg));
  g_sim->setRxNoiseUs(g_noiseUs);
  g_sim->setLossPercent(g_lossPercent);
  g_sim->onEvent = logEvent;
  g_events.clear();
  g_pendingUs = 0;
}

// Config fields exposed to the UI, by index. Defaults come from logos::Config.
double cfgGet(const logos::Config &c, int k) {
  switch (k) {
    case 0: return c.commonBaseHz;
    case 1: return c.spreadHz;
    case 2: return c.slots;
    case 3: return c.txPeriodUs;
    case 4: return c.txJitterUs;
    case 5: return c.staleUs;
    case 6: return c.joinWindowUs;
    case 7: return c.rampUs;
    case 8: return c.phaseLockTauS;
    case 9: return c.maxPhaseCorrection;
    case 10: return c.phaseLockWindowCycles;
    default: return 0;
  }
}

uint32_t toU32(double v, double lo) { return static_cast<uint32_t>(v < lo ? lo : (v > 4.0e9 ? 4.0e9 : v)); }

}  // namespace

// ---- configuration --------------------------------------------------------

API double sim_cfg_default(int k) { return cfgGet(logos::Config(), k); }
API double sim_cfg_get(int k) { return cfgGet(g_cfg, k); }

// Stores one field; call sim_restart() afterwards to apply.
API void sim_cfg_set(int k, double v) {
  switch (k) {
    case 0: g_cfg.commonBaseHz = static_cast<float>(v); break;
    case 1: g_cfg.spreadHz = static_cast<float>(v < 0 ? 0 : v); break;
    case 2: g_cfg.slots = static_cast<uint16_t>(v < 1 ? 1 : (v > 65535 ? 65535 : v)); break;
    case 3: g_cfg.txPeriodUs = toU32(v, 10000); break;
    case 4: g_cfg.txJitterUs = toU32(v, 0); break;
    case 5: g_cfg.staleUs = toU32(v, 10000); break;
    case 6: g_cfg.joinWindowUs = toU32(v, 0); break;
    case 7: g_cfg.rampUs = toU32(v, 0); break;
    case 8: g_cfg.phaseLockTauS = static_cast<float>(v < 0.01 ? 0.01 : v); break;
    case 9: g_cfg.maxPhaseCorrection = static_cast<float>(v < 0 ? 0 : v); break;
    case 10: g_cfg.phaseLockWindowCycles = static_cast<float>(v < 0 ? 0 : v); break;
    default: break;
  }
}

// Channel model; applies immediately (drift only to nodes added afterwards).
API void sim_set_channel(double lossPercent, double noiseUs, double maxDriftPpm) {
  g_lossPercent = lossPercent;
  g_noiseUs = static_cast<uint32_t>(noiseUs < 0 ? 0 : noiseUs);
  g_maxDriftPpm = maxDriftPpm;
  if (g_sim) {
    g_sim->setLossPercent(g_lossPercent);
    g_sim->setRxNoiseUs(g_noiseUs);
  }
}

// Rebuilds all nodes (same ids and clock drift) with the current config.
API void sim_restart() {
  std::vector<Meta> keep;
  for (size_t i = 0; i < g_meta.size(); ++i) {
    if (g_sim && !g_sim->removed(i)) {
      Meta m = g_meta[i];
      m.isolated = false;
      keep.push_back(m);
    }
  }
  buildSim();
  g_meta.clear();
  for (const Meta &m : keep) {
    g_meta.push_back(m);
    addToSim(m);
  }
}

// ---- nodes ----------------------------------------------------------------

// whoami 0 = random. Returns the node index.
API int sim_add(int whoami) {
  if (!g_sim) buildSim();
  uint16_t id = static_cast<uint16_t>(whoami);
  while (id == 0) id = static_cast<uint16_t>(rnd());
  Meta m;
  m.whoami = id;
  m.ppm = g_maxDriftPpm > 0 ? (static_cast<double>(rnd() % 20001) / 10000.0 - 1.0) * g_maxDriftPpm : 0.0;
  m.isolated = false;
  m.radioOff = false;
  g_meta.push_back(m);
  return static_cast<int>(addToSim(m));
}

API void sim_remove(int i) { g_sim->remove(static_cast<size_t>(i)); }

API void sim_set_isolated(int i, int on) {
  g_meta[i].isolated = on != 0;
  g_sim->isolate(static_cast<size_t>(i), on != 0);
}

API void sim_set_radio(int i, int on) {
  g_meta[i].radioOff = on == 0;
  g_sim->setRadio(static_cast<size_t>(i), on != 0);
}

API int sim_count() { return static_cast<int>(g_meta.size()); }

// Node values by field index (see FIELD in ui.js).
API double sim_get(int i, int k) {
  const size_t n = static_cast<size_t>(i);
  const SimNode &sn = g_sim->simNode(n);
  const logos::SyncState &s = sn.node.state();
  switch (k) {
    case 0: return sn.removed ? 1 : 0;
    case 1: return g_meta[n].whoami;
    case 2: return logos::slotForWhoami(g_cfg, g_meta[n].whoami);
    case 3: return sn.powered ? static_cast<double>(s.state) : 0;
    case 4: return sn.node.baseHz();
    case 5: return s.targetHz;
    case 6: return sn.node.rateHz();
    case 7: return s.correctionHz;
    case 8: return s.phaseErrorCycles;
    case 9: {  // phase now, in cycles
      const logos::Phase p = g_sim->phase(n);
      return static_cast<double>(logos::phaseWholeCycles(p)) + logos::phaseFraction(p);
    }
    case 10: return s.phaseEpoch;
    case 11: return s.onlinePeers;
    case 12: return s.ramping ? 1 : 0;
    case 13: return g_meta[n].ppm;
    case 14: return g_meta[n].isolated ? 1 : 0;
    case 15: return g_meta[n].radioOff ? 1 : 0;
    case 16: return sn.txCount;
    case 17: return sn.rxCount;
    default: return 0;
  }
}

// Phase difference a - b in cycles (wrap-safe, same instant).
API double sim_phase_diff(int a, int b) {
  return logos::phaseDiffCycles(g_sim->phase(static_cast<size_t>(a)), g_sim->phase(static_cast<size_t>(b)));
}

// ---- time and events -------------------------------------------------------

API void sim_advance(double ms) {
  if (!g_sim) buildSim();
  g_pendingUs += ms * 1000.0;
  const uint64_t steps = static_cast<uint64_t>(g_pendingUs / 1000.0);
  if (steps == 0) return;
  g_pendingUs -= static_cast<double>(steps) * 1000.0;
  g_sim->run(steps * 1000, 1000);
}

API double sim_time_s() { return timeS(); }

API uint32_t sim_packets() { return g_sim ? g_sim->packetsSent : 0; }

// Next log line, or "" when there is none.
API const char *sim_next_event() {
  if (g_events.empty()) return "";
  g_eventOut = g_events.front();
  g_events.pop_front();
  return g_eventOut.c_str();
}
