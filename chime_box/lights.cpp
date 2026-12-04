// lights.cpp: WS2812 (NeoPixel) lights that move with the beat. Core 0 only.
// It only READS strikes[] (written by core 1); it never touches a driver or a coil.
//   G39: 24-LED ring.   G12: 8 x 32 flexible panel (256 LEDs).
// Every output has its own colour and its own place. While playing, the look changes every 16 s:
//   0 ripples (each hit throws a wave out from its column), 1 equaliser bars, 2 scrolling tape (hits enter on the
//   right and march left), 3 kick spinner (the kick turns the ring and flashes the panel, the rest sparkle).
// When nothing has played for 4 s a slow dim glow drifts. Muted = dark.
// Power: 256 LEDs can pull 15 A at full white. Every frame is scaled to an estimated current budget (LIGHT_MA).
// Web: /lights?b=0..255 brightness, map=0..3 panel wiring, mode=0..3 (or 255 = auto), test=1 (not saved).
#include "chimes.h"

volatile uint8_t lightsBright = 200;
volatile bool    lightsTest   = false;
volatile uint16_t lightsRingN = 150;   // pixels on G39 (/lights?n=, kept in NVS "lrn")
volatile uint8_t lightsMap    = 0;      // 0 columns zigzag, 1 columns straight, 2 rows zigzag, 3 rows straight
volatile uint8_t lightsMode   = 5;      // 0-3 one look, 4 = RAINBOW, 5 = BEAT RAINBOW (default: Joseph "make the lights go to beats", 2026-11-24), 255 = change by itself
volatile uint32_t lightsSent = 0, lightsFail = 0;   // frames written / refused by the RMT driver (/lights)

static const int RING_PIN = 39, RING_MAX = 2400;   // G39: a ring or a neon-flex strip, lightsRingN pixels long
#define RING_N ((int)lightsRingN)
static const int PAN_PIN  = 12, PAN_W = 32, PAN_H = 8, PAN_N = PAN_W * PAN_H;
static const int LIGHT_MA = 4500;       // budget for both (est. ~20 mA per colour channel at 255): the flex has its own 6 A supply (Joseph, 2026-11-24)

struct Px { float r, g, b; };
static Px ring[RING_MAX], pan[PAN_W][PAN_H];
static float bar[PAN_W];                // equaliser heights 0..1
static rmt_data_t* buf = nullptr;       // PAN_N * 24 symbols, shared (strips are sent one after another)
static bool okRing = false, okPan = false;
static uint8_t mode = 0;
static float spin = 0;

static Px hue(float h) {                // h 0..1
  h -= floorf(h); float x = h * 6; int s = (int)x; float f = x - s;
  switch (s) { case 0: return {1, f, 0}; case 1: return {1 - f, 1, 0}; case 2: return {0, 1, f};
               case 3: return {0, 1 - f, 1}; case 4: return {f, 0, 1}; default: return {1, 0, 1 - f}; }
}
static Px colOf(int o) { return o == 0 ? Px{1, 0.2f, 0.05f} : hue(o * 0.137f + 0.08f); }
static int homeCol(int o) { return o == 0 ? PAN_W / 2 : (o * 11) % PAN_W; }
static void maxIn(Px& p, Px c, float k) { p.r = max(p.r, c.r * k); p.g = max(p.g, c.g * k); p.b = max(p.b, c.b * k); }

static int panIdx(int x, int y) {
  switch (lightsMap) {
    case 1:  return x * PAN_H + y;
    case 2:  return y * PAN_W + ((y & 1) ? PAN_W - 1 - x : x);
    case 3:  return y * PAN_W + x;
    default: return x * PAN_H + ((x & 1) ? PAN_H - 1 - y : y);
  }
}

static uint8_t px8(float v, float k) { return (uint8_t)constrain(v * k * 255.0f, 0.0f, 255.0f); }

static void send(int pin, int n, const uint8_t* grb) {
  int s = 0;
  for (int i = 0; i < n * 3; i++)
    for (int bit = 7; bit >= 0; bit--) {
      bool one = grb[i] & (1 << bit);
      buf[s].level0 = 1; buf[s].duration0 = one ? 8 : 4;   // 10 MHz: 0.8 / 0.4 us high
      buf[s].level1 = 0; buf[s].duration1 = one ? 4 : 8;
      s++;
    }
  if (rmtWrite(pin, buf, s, 100)) lightsSent++; else lightsFail++;
}

static uint8_t grbPan[PAN_N * 3], grbRing[RING_MAX * 3];

static void show() {
  float k = lightsBright / 255.0f;
  // estimated current at this brightness; scale down to the budget
  float sum = 0;
  for (int i = 0; i < RING_N; i++) sum += ring[i].r + ring[i].g + ring[i].b;
  for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) sum += pan[x][y].r + pan[x][y].g + pan[x][y].b;
  float mA = sum * k * 20.0f + (RING_N + PAN_N) * 0.6f;
  if (mA > LIGHT_MA) k *= LIGHT_MA / mA;
  for (int i = 0; i < RING_N; i++) { grbRing[i*3] = px8(ring[i].g, k); grbRing[i*3+1] = px8(ring[i].r, k); grbRing[i*3+2] = px8(ring[i].b, k); }
  for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) {
    int i = panIdx(x, y);
    grbPan[i*3] = px8(pan[x][y].g, k); grbPan[i*3+1] = px8(pan[x][y].r, k); grbPan[i*3+2] = px8(pan[x][y].b, k);
  }
  if (okRing) send(RING_PIN, RING_N, grbRing);
  if (okPan)  send(PAN_PIN, PAN_N, grbPan);
}

// ---- ripples: waves travelling out from a column ----
struct Wave { float x, r, life; Px c; bool on; };
static Wave waves[16];

static void hit(int o) {
  Px c = colOf(o);
  int hc = homeCol(o);
  // ring: kick = whole ring (and a turn in mode 3), others a sector
  if (o == 0) { for (int i = 0; i < RING_N; i++) maxIn(ring[i], c, 1); spin += 3; }
  else { int rc = (o * 7 + (int)spin) % RING_N; int w = RING_N / 8 > 3 ? RING_N / 8 : 3;    // a longer strip lights a longer stretch per hit
         for (int d = -w; d <= w; d++) maxIn(ring[(rc + d + RING_N) % RING_N], c, 1 - abs(d) * 0.66f / w); }
  switch (mode) {
    case 0: for (auto& w : waves) if (!w.on) { w = {(float)hc, 0, 1, c, true}; break; }
            if (o == 0) for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], c, 0.25f);
            break;
    case 1: { int band = o == 0 ? 0 : 1 + (o * 5) % (PAN_W / 4 - 1);          // 8 bands of 4 columns
              bar[band] = min(1.0f, bar[band] + (o == 0 ? 1.0f : 0.7f)); break; }
    case 2: for (int y = 0; y < PAN_H; y++) if (o == 0 || y == (o * 3) % PAN_H || y == (o * 3 + 1) % PAN_H) maxIn(pan[PAN_W - 1][y], c, 1);
            break;
    case 3: if (o == 0) for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], c, 0.8f);
            else for (int n = 0; n < 6; n++) maxIn(pan[random(PAN_W)][random(PAN_H)], c, 1);
            break;
  }
}

static void step(uint32_t t) {
  float fade = mode == 2 ? 0.97f : 0.86f;
  for (auto& p : ring) { p.r *= 0.86f; p.g *= 0.86f; p.b *= 0.86f; }
  if (mode == 2 && t % 3 == 0) {                         // tape: march left
    for (int x = 0; x < PAN_W - 1; x++) for (int y = 0; y < PAN_H; y++) pan[x][y] = pan[x + 1][y];
    for (int y = 0; y < PAN_H; y++) pan[PAN_W - 1][y] = {0, 0, 0};
  }
  for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) { auto& p = pan[x][y]; p.r *= fade; p.g *= fade; p.b *= fade; }
  if (mode == 0) for (auto& w : waves) if (w.on) {
    for (int s = -1; s <= 1; s += 2) {
      int x = (int)roundf(w.x + s * w.r);
      if (x >= 0 && x < PAN_W) for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], w.c, w.life);
    }
    w.r += 0.9f; w.life *= 0.9f; if (w.life < 0.05f || w.r > PAN_W) w.on = false;
  }
  if (mode == 1) for (int b = 0; b < PAN_W / 4; b++) {
    int h = (int)roundf(bar[b] * PAN_H);
    for (int y = 0; y < h; y++) for (int x = b * 4; x < b * 4 + 3; x++) maxIn(pan[x][PAN_H - 1 - y], hue(b * 0.125f + y * 0.03f), 1);
    bar[b] *= 0.88f;
  }
}

static void idle(uint32_t t) {
  int p = (t / 6) % RING_N;
  maxIn(ring[p], {1, 0.4f, 0}, 0.18f);
  int x = (t / 4) % (PAN_W * 2); if (x >= PAN_W) x = PAN_W * 2 - 1 - x;
  for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], {1, 0.35f, 0}, 0.12f);
}

static void testSweep() {
  for (int s = 0; s < 90; s++) {
    for (int i = 0; i < RING_N; i++) ring[i] = hue(i / (float)RING_N + s * 0.02f);
    for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) pan[x][y] = hue(x / (float)PAN_W + y * 0.02f + s * 0.02f);
    show(); vTaskDelay(pdMS_TO_TICKS(30));
  }
  for (int y = 0; y < PAN_H; y++) {                      // then one row at a time, top first, so wiring can be checked
    for (int x = 0; x < PAN_W; x++) for (int yy = 0; yy < PAN_H; yy++) pan[x][yy] = yy == y ? Px{1, 1, 1} : Px{0, 0, 0};
    show(); vTaskDelay(pdMS_TO_TICKS(250));
  }
  memset(pan, 0, sizeof(pan)); memset(ring, 0, sizeof(ring));
}

void lightsTask(void*) {
  size_t nb = sizeof(rmt_data_t) * (RING_MAX > PAN_N ? RING_MAX : PAN_N) * 24;   // 57 KB for 600 lights: PSRAM is fine
  buf = (rmt_data_t*)heap_caps_malloc(nb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) buf = (rmt_data_t*)heap_caps_malloc(nb, MALLOC_CAP_DEFAULT | MALLOC_CAP_8BIT);
  if (buf) {
    okRing = rmtInit(RING_PIN, RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_1, 10000000);
    okPan  = rmtInit(PAN_PIN,  RMT_TX_MODE, RMT_MEM_NUM_BLOCKS_2, 10000000);
  }
  evlog("lights: ring G%d %s, panel G%d %s", RING_PIN, okRing ? "ok" : "FAILED", PAN_PIN, okPan ? "ok" : "FAILED");
  if (!okRing && !okPan) { vTaskDelete(nullptr); return; }
  uint32_t seen[MAX_OUT];
  for (int i = 0; i < MAX_OUT; i++) seen[i] = strikes[i];
  uint32_t lastHit = 0, t = 0, modeAt = 0;
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(15));
    t++;
    if (lightsTest) { lightsTest = false; testSweep(); }
    mode = lightsMode < 4 ? lightsMode : mode;
    for (int o = 0; o < MAX_OUT; o++) {
      uint32_t s = strikes[o];
      if (s == seen[o]) continue;
      if (s > seen[o]) {
        hit(o); lastHit = millis();
        if (lightsMode == 255 && millis() - modeAt > 16000) { modeAt = millis(); mode = (mode + 1) % 4; memset(bar, 0, sizeof(bar)); }
      }
      seen[o] = s;
    }
    step(t);
    if (lightsMode == 5) {                     // BEAT RAINBOW: a dim moving rainbow that pumps up on every hit;
      static float pump = 0;                   // the kick throws a bright wave down the whole strip
      static uint32_t seenHit = 0;
      if (lastHit != seenHit) { seenHit = lastHit; pump = 1.0f; }
      pump *= 0.90f;
      float sh = t * 0.008f + pump * 0.05f, lvl = 0.22f + 0.78f * pump;
      for (int i = 0; i < RING_N; i++) {
        Px c = hue(i / (float)RING_N + sh);
        ring[i] = {max(ring[i].r, c.r * lvl), max(ring[i].g, c.g * lvl), max(ring[i].b, c.b * lvl)};
      }
      for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], hue(x / (float)PAN_W + y * 0.02f + sh), lvl);
      show();
      continue;
    }
    if (lightsMode == 4) {                     // RAINBOW: a full moving rainbow all the time; hits flash white on top
      float sh = t * 0.008f;
      for (int i = 0; i < RING_N; i++) {
        Px c = hue(i / (float)RING_N + sh);
        float wr = ring[i].r > c.r ? ring[i].r : c.r;  // a fading hit stays brighter than the rainbow
        ring[i] = {wr, max(ring[i].g, c.g), max(ring[i].b, c.b)};
      }
      for (int x = 0; x < PAN_W; x++) for (int y = 0; y < PAN_H; y++) maxIn(pan[x][y], hue(x / (float)PAN_W + y * 0.02f + sh), 1);
      show();
      continue;
    }
    if (millis() - lastHit > 4000) idle(t);
    if (muted) { memset(pan, 0, sizeof(pan)); memset(ring, 0, sizeof(ring)); }
    show();
  }
}
