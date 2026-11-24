// logos-core usage skeleton (Arduino). Shows how an application wires the
// library to its radio; radioSend()/radioReceive() are placeholders for the
// real driver (e.g. RadioLib). Not a working node on its own.

#include <logos.h>

static logos::MicrosExtender clock64;
static logos::Node *node = nullptr;

// --- placeholders for the application's radio driver -----------------------
static bool radioSend(const uint8_t *, size_t) { return true; }  // false = channel busy (CAD)
static size_t radioReceive(uint8_t *, size_t, uint32_t *rxDoneMicros, int16_t *rssi) {
  (void)rxDoneMicros;
  (void)rssi;
  return 0;  // nothing received
}
static const uint32_t kTimeOnAirUs = 40000;      // from the radio driver, for kPacketLen bytes
static const uint32_t kTxStartLatencyUs = 200;   // buildPacket() -> radio actually transmitting
// -----------------------------------------------------------------------------

void setup() {
  Serial.begin(115200);

  logos::Config cfg;  // defaults: 50 Hz +/- 5 Hz, 1000 slots, 2 s period, 1 s ramp
  cfg.netId = 1;
  const uint8_t key[16] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};  // use your own secret
  memcpy(cfg.key, key, sizeof(key));

  const uint8_t uid[4] = {0xDE, 0xAD, 0xBE, 0xEF};  // use the chip's unique id
  static logos::Node instance(cfg, logos::whoamiFromUid(uid, sizeof(uid)), micros());
  node = &instance;
  node->begin(clock64.extend(micros()));
}

void loop() {
  const uint64_t now = clock64.extend(micros());

  uint8_t buf[64];
  uint32_t rxDone;
  int16_t rssi;
  const size_t len = radioReceive(buf, sizeof(buf), &rxDone, &rssi);
  if (len > 0) {
    const uint64_t rxDone64 = now - static_cast<uint32_t>(micros() - rxDone);
    node->onPacket(buf, len, rxDone64 - kTimeOnAirUs - kTxStartLatencyUs, rssi, now);
  }

  node->update(now);

  if (node->txDue(now)) {
    const size_t n = node->buildPacket(buf, sizeof(buf), now);
    node->onTxDone(radioSend(buf, n), clock64.extend(micros()));
  }

  logos::Event e;
  while (node->pollEvent(e)) {
    Serial.print("event ");
    Serial.println(logos::toString(e.type));
  }

  // The interfaces only read the state:
  const logos::SyncState &s = node->state();
  (void)s.rateHz;  // abstract rate -> rpm / bpm / speed in the application
  (void)s.phase;   // cycles (Q32.32) -> position / beat / frame
}
