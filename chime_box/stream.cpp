// stream.cpp: music from the PC on the BOX's own speaker, with solenoid strikes timed on the speaker's sample clock.
// The PC sends 16 kHz mono audio and the strikes ahead of time over UDP (STREAM_PORT, format in chimes.h). audioTask
// plays the audio; evTask fires each strike when its sample reaches the speaker, so the drums stay locked to the music
// whatever the WiFi jitter. A strike is only ever a sendMsg(M_EXACT) to core 1, which applies every usual limit
// (30 ms cap, heat, supply budget, mute): this file never touches a coil.
#include "chimes.h"
#include <AsyncUDP.h>

static const uint32_t RING   = 65536;          // samples in PSRAM (4.1 s at 16 kHz); the PC keeps about 1 s ahead
static const uint32_t PREBUF = 4800;           // 300 ms buffered before it starts
static const int      EVN    = 1024;           // strike slots, event id % EVN
static const uint32_t CLK_FROM = 4000;         // clock is measured once the I2S DMA queue is full (6 x 240 frames)

struct Ev { volatile uint8_t used; uint8_t out; uint16_t id; uint32_t tus; uint32_t us; };   // used: 0 free, 1 due, 2 done
static int16_t* ring = nullptr;
static Ev ev[EVN];
static AsyncUDP udp;
static volatile uint16_t reqId = 0, curId = 0;  // reqId: last START seen (UDP task); curId: the stream audioTask took
static volatile uint8_t  state = 0;             // 0 idle, 1 buffering, 2 playing
static volatile uint8_t  gain = 128;
static volatile uint32_t readPos = 0, maxPos = 0, endPos = UINT32_MAX, lastPktMs = 0;
static volatile uint32_t clk0 = 0;              // micros() - played-sample time, minimum seen (the DMA's real pace)
static volatile bool     clkOk = false;
volatile uint32_t streamFired = 0, streamLate = 0, streamUnder = 0, streamPkts = 0;

static inline uint32_t rd32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint32_t posUs(uint32_t pos) { return (uint32_t)((uint64_t)pos * 1000000ULL / STREAM_RATE); }

static void onPkt(AsyncUDPPacket& p) {          // the AsyncUDP task: copy into the ring / strike table, nothing else
  const uint8_t* d = p.data();
  size_t n = p.length();
  if (n < 8 || memcmp(d, "RMS1", 4)) return;
  uint8_t kind = d[4];
  uint16_t id = (uint16_t)(d[6] | d[7] << 8);
  if (!id) return;
  streamPkts = streamPkts + 1;
  if (kind == 0) { if (id != curId) { gain = d[5]; reqId = id; } return; }
  if (id != curId || state == 0) return;
  lastPktMs = millis();
  uint32_t rp = readPos;
  if (kind == 1 && n >= 12) {
    uint32_t pos = rd32(d + 8), cnt = (uint32_t)(n - 12) / 2;
    const uint8_t* s = d + 12;
    for (uint32_t k = 0; k < cnt; k++) {
      uint32_t q = pos + k;
      if ((int32_t)(q - rp) < 0 || q - rp >= RING - 2048) continue;   // already played, or too far ahead
      ring[q & (RING - 1)] = (int16_t)(s[2 * k] | s[2 * k + 1] << 8);
    }
    if ((int32_t)(pos + cnt - maxPos) > 0) maxPos = pos + cnt;
  } else if (kind == 2 && n >= 9) {
    const uint8_t* e = d + 9;
    for (int k = 0; k < d[8] && e + 10 <= d + n; k++, e += 10) {
      uint16_t eid = (uint16_t)(e[4] | e[5] << 8);
      uint8_t out = e[6];
      uint32_t us = (uint32_t)(e[8] | e[9] << 8);
      if (out < 1 || out > MAX_OUT || !us) continue;
      Ev& v = ev[eid % EVN];
      if (v.used && v.id == eid) continue;                         // a repeat of one we have (due or done)
      v.used = 0; __sync_synchronize();
      v.id = eid; v.out = out; v.tus = posUs(rd32(e)); v.us = constrain(us, MIN_PULSE_US, HARD_CAP_US);
      __sync_synchronize(); v.used = 1;
    }
  } else if (kind == 3 && n >= 12) {
    endPos = rd32(d + 8);
  }
}

// Strikes: every 1 ms, fire the ones whose sample is reaching the speaker. More than 40 ms late = skipped, not smeared.
static void evTask(void*) {
  for (;;) {
    vTaskDelay(1);
    if (state != 2 || !clkOk) continue;
    uint32_t now = micros(), c0 = clk0 + STREAM_Q_US;
    for (int k = 0; k < EVN; k++) {
      Ev& v = ev[k];
      if (v.used != 1) continue;
      int32_t late = (int32_t)(now - (c0 + v.tus));
      if (late < 0) continue;
      if (late > 40000) { streamLate = streamLate + 1; }
      else { sendMsg(M_EXACT, (uint8_t)(v.out - 1), 100, v.us); streamFired = streamFired + 1; }
      v.used = 2;
    }
  }
}

void streamBegin() {
  ring = (int16_t*)ps_malloc(RING * sizeof(int16_t));
  if (!ring) { evlog("music stream: no PSRAM, off"); return; }
  memset(ring, 0, RING * sizeof(int16_t));
  if (!udp.listen(STREAM_PORT)) { evlog("music stream: UDP %u did not open", (unsigned)STREAM_PORT); return; }
  udp.onPacket(onPkt);
  xTaskCreatePinnedToCore(evTask, "strikes", 3072, nullptr, 3, nullptr, 0);
  evlog("music stream on UDP %u", (unsigned)STREAM_PORT);
}

static void streamStop(const char* why) {
  state = 0;
  for (auto& v : ev) v.used = 0;
  evlog("music stream %u stopped: %s (%lu strikes, %lu late, %lu short)", (unsigned)curId, why,
        (unsigned long)streamFired, (unsigned long)streamLate, (unsigned long)streamUnder);
}

int streamPoll(bool canPlay) {
  if (!ring) return 0;
  uint32_t ms = millis();
  bool blocked = muted || updating || !canPlay;
  if (reqId != curId) {                         // a new START: reset everything, then take it
    state = 0;
    memset(ring, 0, RING * sizeof(int16_t));
    for (auto& v : ev) v.used = 0;
    readPos = 0; maxPos = 0; endPos = UINT32_MAX; clkOk = false; lastPktMs = ms;
    streamFired = 0; streamLate = 0; streamUnder = 0;
    curId = reqId;
    if (blocked) { evlog("music stream %u refused: %s", (unsigned)curId, canPlay ? "muted" : "no speaker"); return 0; }
    state = 1;
    evlog("music stream %u: buffering", (unsigned)curId);
  }
  if (!state) return 0;
  if (blocked) { streamStop(canPlay ? "muted" : "no speaker"); return 0; }
  if (state == 1 && (maxPos >= PREBUF || endPos != UINT32_MAX)) state = 2;
  if (endPos != UINT32_MAX && (int32_t)(readPos - endPos) >= 0) { streamStop("finished"); return 0; }
  if ((int32_t)(ms - lastPktMs) > 2000 && (int32_t)(readPos - maxPos) >= 0) { streamStop("no more data"); return 0; }
  return state;
}

void streamRead(int16_t* mono, int n) {         // audioTask: the next n samples (zeros where nothing arrived)
  uint32_t rp = readPos, g = gain;
  if ((int32_t)(rp + n - maxPos) > 0 && endPos == UINT32_MAX) streamUnder = streamUnder + 1;
  for (int k = 0; k < n; k++) {
    int16_t& s = ring[(rp + k) & (RING - 1)];
    mono[k] = (int16_t)((int32_t)s * (int32_t)g / 255);
    s = 0;
  }
  readPos = rp + n;
}

void streamWrote(uint32_t tUs) {                // audioTask, right after i2s.write returned: track the DMA's pace
  uint32_t rp = readPos;
  if (rp < CLK_FROM) return;
  uint32_t est = tUs - posUs(rp);
  if (!clkOk || (int32_t)(est - clk0) < 0) clk0 = est;
  clkOk = true;
}

int streamState() { return state; }
uint32_t streamPlayPos() { return state == 2 ? readPos : 0xFFFFFFFFu; }   // next sample to the speaker
uint16_t streamId() { return curId; }
int32_t streamBufMs() { return state ? (int32_t)(maxPos - readPos) / 16 : 0; }
