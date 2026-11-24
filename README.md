# logos-core

**LOGOS — LOra Gossip Oscillator Sync.** A small C++ library that keeps a group of radio nodes running at the **same rate and the same phase**, without a master: every node gossips its state, every node computes the same consensus.

*Logos* is the ancient Greek for *word*: the account a being gives of itself. Each node knows itself (its base rate comes from its own identity), expresses it in every packet, and reaches agreement with the others through dialogue, without a master. When a node falls silent, it returns to its own voice.

The library is **hardware- and interface-independent**: no Arduino, no radio driver, no heap, no STL, C++11. The application provides time, radio packets and transmit results, and reads back a `SyncState`. It runs unchanged on the Feather M0 (SAMD21), the ESP32-S3 and on a PC (unit tests).

---

## 1. The abstract rate

Every node controls something that moves periodically: a motor, a video, a sound, lights. Instead of synchronizing rpm or bpm directly, LOGOS synchronizes one **abstract rate**: a dimensionless oscillator frequency in **cycles per second (Hz)**, plus its **phase** (how many cycles have elapsed). Each application interface converts it into its own unit:

| Interface (application side) | Conversion example |
|---|---|
| Motor | `rpm = rateHz * 60 / CYCLES_PER_REV` (50 cycles/rev: 50 Hz -> 60 rpm) |
| MIDI clock | `bpm = rateHz * 60 / CYCLES_PER_BEAT` (25 cycles/beat: 50 Hz -> 120 bpm) |
| Video | `speed = rateHz / commonBaseHz` |
| Trajectory | `position = trajectory(phase mod TRAJ_CYCLES)` |

Because all nodes share the abstract rate and phase, nodes with completely different interfaces (a motor and a video) stay in sync with each other.

The library works with four values of the abstract rate:

| Name | Meaning |
|---|---|
| **base** | The node's own preferred rate. Fixed: common value + a node-specific offset (see 2). |
| **target** | The consensus: mean of the bases of all *online* nodes (self included). |
| **rate** | The current output rate: ramps to the target, plus a small phase correction. **This is what the application uses.** |
| **phase** | Elapsed cycles of the rate (Q32.32 fixed point), locked to the group. |

## 2. Base rate from the node identity

One firmware image is flashed on every node. Each node derives a 16-bit **whoami** from the chip's unique id (`whoamiFromUid`, FNV-1a), then a **slot** and its **base**:

```
slot = (whoami * slots) >> 16                 // 0 .. slots-1, evenly spread
base = commonBaseHz + (slot - slots/2) * spreadHz / slots
```

Defaults: `commonBaseHz = 50`, `spreadHz = 10`, `slots = 1000` → bases from **45.00 to 54.99 Hz** in 0.01 Hz steps, centered on 50 Hz. Two nodes may share a slot (≈11 % chance with 16 nodes); that is harmless, they simply prefer the same rate.

## 3. Consensus (rate)

All nodes are assumed to be within radio range of each other (fully connected). Then the result of iterative average consensus is known in one step, so each node computes it directly:

```
target = mean(base of self, base of every online peer)
```

- Every node sees the same set of peers, so every node computes the same target - no drift, no master.
- The result depends only on *who is online*: a node leaving and coming back returns the group exactly to the previous value.
- When the target changes, `rate` ramps **linearly over `rampUs`** (default 1 s) from its current value to the new target.

Examples: a node goes offline → it ramps to its own base; the others ramp to the mean of the remaining bases. It comes back → everyone ramps back to the full mean.

## 4. Phase alignment

### Representation
`Phase` is an unsigned **Q32.32** number of cycles (32 bits whole cycles + 32 bits fraction), wrapping after 2³² cycles (~2.7 years at 50 Hz). Differences are wrap-safe. The whole-cycle count matters: interfaces align beats, motor revolutions or trajectory positions from it, not just the fraction of one 20 ms cycle.

### Knowing a peer's phase without a shared clock
Each packet carries the sender's phase at its **reference instant** (the moment it called `buildPacket`), plus its rate, target and remaining ramp time. The receiving application timestamps the end of reception in its radio interrupt and passes

```
refTimeUs = rxDoneUs - timeOnAirUs - txStartLatencyUs     (receiver's local clock)
```

From that, the library predicts the peer's phase *now* by integrating the peer's announced rate model (linear ramp to its target, then constant). No clock synchronization is needed; the accuracy is bounded by the timestamp jitter (tens to hundreds of µs).

### Phase lock (state SYNCED)
Every update, for each synced peer: `error = predictedPeerPhase - ownPhase`.

- **Slew** (small errors, |error| ≤ `phaseLockWindowCycles`, default 5): `correction = mean(errors, self = 0) / phaseLockTauS`, clamped to ±`maxPhaseCorrection` (2 %) of the target. Every node runs the same symmetric rule, so the group converges to its common mean phase. The correction is part of `rate` (it is a few tenths of a percent once locked).
- **Jump** (a synced peer *ahead* by more than the window, e.g. two groups merging): jump to the most advanced phase. Peers far *behind* are ignored - they will jump to us. *Highest phase wins* is deterministic, so all nodes agree without a leader.

### Joining
A node that boots, comes back from isolation, or starts hearing peers again listens for `joinWindowUs` (default 3 s, longer than one broadcast period) and then:

- **established peers exist** (synced, or alone = a group of one): it **adopts their timeline**. The joiner adapts, the group never moves because of a joiner.
- **only joining peers** (nodes powered on together): the **most advanced phase wins**.

Alignment at the end of the join window is always complete (no slewing): any change above 0.01 cycles is reported as a **phase jump**.

### Phase jumps
Every jump increments `SyncState::phaseEpoch` and emits `EventType::PhaseJump`. The application must react: a video seeks, a motor does an approach move or re-homes, MIDI sends a new song position. Between jumps the phase is continuous.

## 5. Node states

```mermaid
stateDiagram-v2
    [*] --> JOINING : begin()
    JOINING --> SYNCED : join window over, peers heard (adopt phase)
    JOINING --> ALONE : join window over, nobody heard
    SYNCED --> ALONE : all peers stale
    ALONE --> JOINING : hears an alone/synced peer
    ALONE --> SYNCED : hears a joining peer (it will adopt us)
    JOINING --> ISOLATED : setIsolated(true)
    SYNCED --> ISOLATED : setIsolated(true)
    ALONE --> ISOLATED : setIsolated(true)
    ISOLATED --> JOINING : setIsolated(false)
```

| State | Target | Phase | Transmits |
|---|---|---|---|
| JOINING | mean of bases (joiner counts immediately) | free, adopts at the end | yes, flag `JOINING` |
| SYNCED | mean of bases | locked to the group | yes |
| ALONE | own base | free | yes, flag `ALONE` |
| ISOLATED | own base | free | one `LEAVING` packet, then silent; ignores all packets |

- **Offline by command** (`setIsolated`, e.g. a button): peers drop the node immediately on its `LEAVING` packet.
- **Offline by radio loss** (interference): peers drop the node after `staleUs` (default 6 s = 3 periods) without packets; the node itself becomes ALONE the same way. Both sides ramp to their own consensus. When the link returns they merge through JOINING.

## 6. Packet format (protocol version 1)

Fixed 37 bytes, little-endian, built byte by byte (no struct casting, no unaligned access):

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | protocol version (`kProtocolVersion` = 1) |
| 1 | 1 | `netId` |
| 2 | 1 | flags: `JOINING` 0x01, `ALONE` 0x02, `LEAVING` 0x04 |
| 3 | 2 | whoami |
| 5 | 4 | sequence number |
| 9 | 4 | baseHz (float32) |
| 13 | 4 | targetHz (float32) |
| 17 | 4 | rateHz (float32, includes phase correction) |
| 21 | 2 | rampRemainingMs |
| 23 | 6 | phase, Q32.16 (32-bit whole cycles + 16-bit fraction) |
| 29 | 8 | MAC: SipHash-2-4(key, bytes 0..28) |

Airtime at SF7 / 250 kHz ≈ 41 ms → with 16 nodes and a 2 s period the channel is ≈33 % busy and each node transmits ≈2 % of the time.

### Security
- **Authentication:** SipHash-2-4 MAC with a 128-bit network key shared by all nodes (compile it in from a git-ignored file). Packets with a wrong MAC are dropped. The content is not encrypted (it is not secret).
- **Separation:** `netId` keeps installations on the same channel apart.
- **Replay protection:** while a peer is online its sequence number must increase. Limitation: once a peer has gone offline any sequence is accepted again (to allow reboots), and a peer that reboots faster than `staleUs` is ignored until its old entry goes stale.
- **Validation:** non-finite or absurd rates are rejected even when correctly signed.

## 7. Integrating it in an application

```cpp
#include <logos.h>

logos::Config cfg;                       // same values on every node
cfg.netId = 1;
memcpy(cfg.key, SECRET_KEY, 16);

logos::MicrosExtender clock64;           // 32-bit micros() -> 64-bit
logos::Node node(cfg, logos::whoamiFromUid(uid, uidLen), randomSeed);
node.begin(clock64.extend(micros()));

// main loop (>= 100 Hz)
uint64_t now = clock64.extend(micros());
if (packetReceived)
  node.onPacket(buf, len, rxDoneUs - timeOnAirUs - txLatencyUs, rssi, now);
node.update(now);
if (node.txDue(now)) {
  size_t n = node.buildPacket(buf, sizeof buf, now);   // start TX right after this
  node.onTxDone(radio.sendWithCad(buf, n), now);        // false = channel busy
}
logos::Event e;
while (node.pollEvent(e)) { /* log, react to PhaseJump */ }

const logos::SyncState &s = node.state();  // s.rateHz, s.phase, s.state, s.phaseEpoch
// between updates (e.g. a step timer): node.phaseAt(t), node.rateHz()
```

A compilable skeleton is in [examples/basic/basic.ino](examples/basic/basic.ino).

The application owns: the radio driver and listen-before-talk (CAD), the receive timestamp, time-on-air, the chip unique id, a random seed, and every interface. Call all `Node` methods from **one execution context** (no internal locking).

### Configuration (`logos::Config`)

| Field | Default | Meaning |
|---|---|---|
| `commonBaseHz` | 50.0 | center of the base rates |
| `spreadHz` | 10.0 | width of the base range |
| `slots` | 1000 | number of distinct bases |
| `txPeriodUs` | 2 000 000 | broadcast period |
| `txJitterUs` | 200 000 | ± random jitter per period |
| `txRetryMinUs` / `txRetryMaxUs` | 50 000 / 250 000 | retry window after a busy channel |
| `staleUs` | 6 000 000 | silence before a peer is offline |
| `joinWindowUs` | 3 000 000 | listening time before locking phase |
| `rampUs` | 1 000 000 | ramp duration between targets |
| `phaseLockTauS` | 2.0 | phase correction time constant |
| `maxPhaseCorrection` | 0.02 | max correction (fraction of target) |
| `phaseLockWindowCycles` | 5.0 | slew below, jump above |
| `netId` | 0 | network id |
| `key[16]` | zeros | network key - **set your own** |

Compile-time: `LOGOS_MAX_PEERS` (16), `LOGOS_EVENT_QUEUE_LEN` (16).

### Output (`logos::SyncState`)
`state`, `baseHz`, `targetHz`, `rateHz`, `correctionHz`, `phase`, `phaseEpoch`, `phaseErrorCycles`, `onlinePeers`, `ramping`, `timeUs`.

### Events
`StateChanged`, `PeerOnline`, `PeerOffline` (stale), `PeerLeft` (announced), `TargetChanged`, `PhaseJump`, `DuplicateId` (another node uses our whoami).

## 8. Footprint

Measured on the Feather M0 (SAMD21, no FPU): `sizeof(logos::Node)` = 1320 bytes with 16 peers; the example sketch needs ≈17 KB flash more than an empty sketch, most of it software float/double math. Total for the example including the Arduino core: 4.7 KB RAM, 28 KB flash.

## 9. Tests

```bash
pio test -d lib/logos-core -e native      # from the logos-feather-m0 root
pio test -e native                        # from the library folder
```

Needs a host g++. The suites cover SipHash reference vectors, packet encoding (every single-bit corruption rejected), base distribution, and a **network simulator** (`tools/sim/Sim.h`) with per-node clock offsets and drift (±50 ppm) and receive-timestamp noise (±300 µs): two-node convergence, isolation and rejoin (only the returning node jumps), rejoin into a group, link loss and merge, 16 nodes with staggered boot (rate within 0.01 Hz, phase spread < 0.1 cycles), replay / duplicate id / wrong key, broadcast scheduling.

The simulator does not model packet collisions or radio loss.

### Interactive simulator (browser)

`tools/simulator` turns the same library code into an interactive page: the C++ in `src/logos` and `tools/sim/Sim.h` is compiled to WebAssembly, so nothing is reimplemented in JavaScript. The page is only the controls and the drawing.

- **Nodes:**
  - Add nodes (random or a given whoami in hex) and remove them.
  - Each node has a rotating gauge (a simulated motor), its state, base, target and rate, rpm, bpm, phase vs group, peers, jumps and tx/rx counts.
  - **Isolate** is the node's button: it announces leaving and goes silent.
  - **Radio** cuts its radio without telling it, simulating range or interference.
- **Parameters:**
  - Every `logos::Config` field; applying rebuilds all nodes from boot with the same ids.
  - Application conversions: cycles per motor revolution, cycles per MIDI beat, and the motor's maximum acceleration, to see a phase jump as a real shaft would follow it.
  - Channel model: packet loss, receive-timestamp noise, clock drift.
  - Presets: library defaults, Schumann 7.83 Hz, 432 Hz.
- **Output:** a plot of rate and phase vs group over the last 60 s, the event log from the library, the sync spread, and speed control from 0.1× to 50×.

Build (needs the [Emscripten SDK](https://emscripten.org/docs/getting_started/downloads.html)), then open `tools/simulator/dist/logos-sim.html` in any browser. It is a single file, works offline, needs no server.

```powershell
.\tools\simulator\build.ps1        # Windows (finds C:\emsdk by itself)
```

```bash
./tools/simulator/build.sh         # Linux / macOS, after: source <emsdk>/emsdk_env.sh
```

| File | Role |
|---|---|
| `tools/sim/Sim.h` | network simulator, shared with the unit tests |
| `tools/simulator/sim_api.cpp` | small C API for the page (create nodes, buttons, read values) |
| `tools/simulator/ui.js` | page logic: drawing, unit conversion, motor model |
| `tools/simulator/shell.html` | page layout and style |

## 10. Known limitations / open points

- Assumes all nodes hear each other. With partial coverage the target is still common to each connected group, but no longer the exact mean.
- Replay protection is relaxed after a peer goes offline (see 6).
- A whoami collision (≈0.2 % for 16 nodes) makes two nodes ignore each other; reported as `DuplicateId`.
- `IEEE-754` floats are assumed on all nodes (true for all targets in scope).

## Versioning

Library: semantic versions (git tags `v0.1.0`, ...). On-air protocol: `kProtocolVersion`, bumped on any packet change; nodes with different protocol versions ignore each other.
