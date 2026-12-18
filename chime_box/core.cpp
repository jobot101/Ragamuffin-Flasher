// core.cpp: the instrument, on core 1. The only code that ever writes a driver register or the tester GPIO.
// Spec: DESIGN.md "Safety" and "Core 1". Short fast taps only: every coil goes on through fire(), clamped to
// outCap() (never past HARD_CAP_US), with its off time set in the same block. No hold, no delay, no Serial, no NVS.
#include "chimes.h"
#include <Wire.h>
#include <HardwareSerial.h>
#include <driver/gpio.h>
#include <stdarg.h>
#include <math.h>
#include <string.h>

// ---------------- live state (core 1 writes, anyone reads) ----------------
volatile uint8_t  bState[MAX_BOARDS];
volatile uint32_t bErr[MAX_BOARDS];
volatile uint8_t  outOn[MAX_OUT];
volatile float    heat[MAX_OUT];
volatile uint32_t strikes[MAX_OUT], refusedAt[MAX_OUT];
volatile uint8_t  qn = 0, qPeak = 0, coilsOn = 0;
volatile int      maOn = 0;
volatile uint32_t nPlayed = 0, nDropped = 0, nHeat = 0, nFault = 0, nClamped = 0, nPanics = 0, nWatchdog = 0;
volatile uint16_t lastPlayed = 0;
volatile uint32_t lastPlayedMs = 0;
volatile bool     muted = false, updating = false;
volatile uint8_t  panicReq = 0;
const char* volatile panicSrc = "";
volatile uint32_t solTaps = 0;
volatile uint8_t  stuckMask = 0;
static volatile uint32_t lastPanicMs = 0;   // millis() of the last panic from any source (button hold rule)
volatile int      demoSong = 0;
volatile int      seqSlot = -1;
ShowEv*           showBuf = nullptr;
volatile uint32_t showN = 0, showPosMs = 0;
volatile bool     showReady = false;
volatile int      showOn = -1;
volatile int      seqStep = 0;
volatile int      seqNext = -1;   // queued beat change: switch at the end of the bar, keeping the beat
volatile int      seqBpmAdj = 0;
volatile int      seqSwingAdj = 0;
volatile int      seqBpmNow = 0;
volatile uint64_t seqMuteOuts = 0;
volatile int      seqFill = 0;
static int        fillIdx = 0;
volatile uint32_t logCount = 0;
// round 2 (ROUND2.md)
volatile int      pwrState = -1;            // -1 no sense pin, 0 no 24 V, 1 24 V present
volatile uint32_t nNoPower = 0;
volatile uint32_t wearCount[MAX_OUT];       // loaded by loadCfg() before coreSetup(); never zeroed here
volatile bool     wearDirty = false;
volatile int      recSlot = -1, recState = 0, recNotes = 0;
volatile int      curSlot = 0;              // loadCfg() may set it from NVS "cur"; clamped in coreSetup()

bool wearCheck(int i) {
  if (i < 0 || i >= MAX_OUT) return false;
  uint32_t k = outs[i].wearK;
  return k && wearCount[i] >= k * 1000;
}

// volatile ++ and += are deprecated in C++20 (this core builds gnu++2b), so counters go through this
template <class T> static inline void bump(volatile T& x) { x = x + 1; }

// ---------------- songs (MIDI note, length in eighths; 0 = rest) ----------------
// Westminster Quarters, the hour: changes 2-5 in E, then three E3 strikes. 5/4: three quarters and a half.
static const DN WESTMINSTER[] = {
  {64, 2}, {68, 2}, {66, 2}, {59, 4},     // E4 G#4 F#4 B3
  {64, 2}, {66, 2}, {68, 2}, {64, 4},     // E4 F#4 G#4 E4
  {68, 2}, {64, 2}, {66, 2}, {59, 4},     // G#4 E4 F#4 B3
  {59, 2}, {66, 2}, {68, 2}, {64, 4},     // B3 F#4 G#4 E4
  {0, 4},                                 // breath before the hour
  {52, 8}, {52, 8}, {52, 8},              // E3 x3
};
// Amazing Grace (New Britain) in F, 3/4: pickup C4, high note C5.
static const DN AMAZING_GRACE[] = {
  {60, 2},                                // A-
  {65, 4}, {69, 1}, {65, 1},              // maz-ing
  {69, 4}, {67, 2},                       // grace how
  {65, 4}, {62, 2},                       // sweet the
  {60, 4}, {60, 2},                       // sound that
  {65, 4}, {69, 1}, {65, 1},              // saved a
  {69, 4}, {67, 2},                       // wretch like
  {72, 10}, {69, 2},                      // me... I
  {72, 4}, {69, 1}, {65, 1},              // once was
  {69, 4}, {67, 2},                       // lost but
  {65, 4}, {62, 2},                       // now am
  {60, 4}, {60, 2},                       // found, was
  {65, 4}, {69, 1}, {65, 1},              // blind but
  {69, 4}, {67, 2},                       // now I
  {65, 10},                               // see
};
// Ode to Joy in C, 4/4.
static const DN ODE_TO_JOY[] = {
  {64, 2}, {64, 2}, {65, 2}, {67, 2},  {67, 2}, {65, 2}, {64, 2}, {62, 2},
  {60, 2}, {60, 2}, {62, 2}, {64, 2},  {64, 3}, {62, 1}, {62, 4},
  {64, 2}, {64, 2}, {65, 2}, {67, 2},  {67, 2}, {65, 2}, {64, 2}, {62, 2},
  {60, 2}, {60, 2}, {62, 2}, {64, 2},  {62, 3}, {60, 1}, {60, 4},
  {62, 2}, {62, 2}, {64, 2}, {60, 2},  {62, 2}, {64, 1}, {65, 1}, {64, 2}, {60, 2},
  {62, 2}, {64, 1}, {65, 1}, {64, 2}, {62, 2},  {60, 2}, {62, 2}, {55, 4},
  {64, 2}, {64, 2}, {65, 2}, {67, 2},  {67, 2}, {65, 2}, {64, 2}, {62, 2},
  {60, 2}, {60, 2}, {62, 2}, {64, 2},  {62, 3}, {60, 1}, {60, 4},
};
#define NN(a) (uint16_t)(sizeof(a) / sizeof(a[0]))
const Song SONGS[] = {
  {"Westminster Quarters", WESTMINSTER, NN(WESTMINSTER), 320},
  {"Amazing Grace", AMAZING_GRACE, NN(AMAZING_GRACE), 360},
  {"Ode to Joy", ODE_TO_JOY, NN(ODE_TO_JOY), 260},
};
const int NUM_SONGS = (int)(sizeof(SONGS) / sizeof(SONGS[0]));

// ---------------- event log ring (both cores) ----------------
static portMUX_TYPE logMux = portMUX_INITIALIZER_UNLOCKED;
static char     logBuf[LOG_N][64];
static uint32_t logMs[LOG_N];

void evlog(const char* fmt, ...) {
  char tmp[64];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);   // format outside the critical section
  va_end(ap);
  uint32_t ms = millis();
  portENTER_CRITICAL(&logMux);
  uint32_t n = logCount;
  memcpy(logBuf[n % LOG_N], tmp, sizeof(tmp));
  logMs[n % LOG_N] = ms;
  logCount = n + 1;
  portEXIT_CRITICAL(&logMux);
}

String logLine(uint32_t i) {
  char tmp[64];
  uint32_t ms = 0;
  bool ok = false;
  portENTER_CRITICAL(&logMux);
  uint32_t n = logCount;
  if (i < n && n - i <= (uint32_t)LOG_N) {
    memcpy(tmp, logBuf[i % LOG_N], sizeof(tmp));
    ms = logMs[i % LOG_N];
    ok = true;
  }
  portEXIT_CRITICAL(&logMux);
  if (!ok) return String();
  char out[80];
  snprintf(out, sizeof(out), "%lus %s", (unsigned long)(ms / 1000), tmp);
  return String(out);
}

// once per `ms` at most (core-1 rate limits for log lines; counters still count every event)
static bool every(uint32_t& last, uint32_t ms) {
  uint32_t n = millis();
  if (last && (int32_t)(n - last) < (int32_t)ms) return false;   // signed: last = n|1 can be 1 ms ahead
  last = n | 1;
  return true;
}

// ---------------- core 0 -> core 1 ----------------
static portMUX_TYPE panicMux = portMUX_INITIALIZER_UNLOCKED;

void sendMsg(uint8_t kind, uint8_t a, uint8_t v, uint32_t us) {
  Msg m = {kind, a, v, us, (uint32_t)micros()};
  if (netToChimes && xQueueSend(netToChimes, &m, 0) == pdTRUE) return;
  static uint32_t lastFull = 0;
  static uint32_t lost = 0;
  lost++;
  if (every(lastFull, 1000)) evlog("msg queue full: dropped kind %u (%lu lost)", (unsigned)kind, (unsigned long)lost);
}

// src must be a string literal (kept as a pointer)
void requestPanic(bool mute, const char* src) {
  calAbort = true;
  lastPanicMs = millis();
  if (mute) muted = true;        // refused straight away; core 1 does the all-off within one pass
  portENTER_CRITICAL(&panicMux);
  panicReq = (uint8_t)(panicReq | (mute ? 3 : 1));
  panicSrc = src ? src : "?";
  portEXIT_CRITICAL(&panicMux);
}

// The one core-0 unmute path (page, MQTT, serial, screen). Unmuting never fires anything: core 1 just stops
// refusing strikes. Refused while a firmware update is writing, and while a driver latch may still hold a coil on.
bool requestUnmute(const char* src) {
  if (updating) return false;
  if (stuckMask) {
    evlog("unmute refused (%s): a coil may be stuck on", src ? src : "?");
    return false;
  }
  bool was = muted;
  muted = false;
  if (was) evlog("unmute requested (%s)", src ? src : "?");
  return true;
}

// ---------------- helpers ----------------
String noteName(int midi) {
  static const char* const NAMES[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  if (midi <= 0 || midi > 127) return String("--");
  return String(NAMES[midi % 12]) + String(midi / 12 - 1);
}

uint32_t outCap(int i) {
  if (i < 0 || i >= MAX_OUT) return MIN_PULSE_US;
  uint32_t c = HARD_CAP_US;
  if ((uint32_t)outs[i].capUs < c) c = outs[i].capUs;
  int g = cfg.capUs;
  if (g < (int)MIN_PULSE_US) g = (int)MIN_PULSE_US;
  if ((uint32_t)g < c) c = (uint32_t)g;
  if (c < MIN_PULSE_US) c = MIN_PULSE_US;
  return c;                      // never above HARD_CAP_US
}

bool outUsable(int i) {
  if (i < 0 || i >= MAX_OUT) return false;
  if (outs[i].kind == K_OFF) return false;
  if (bState[i / 8] != B_OK) return false;
  return cfg.solo == 0 || cfg.solo == i + 1;
}

// worst case for display: the biggest coil among the usable outputs, at least 1 (the lone-strike exception)
int maxOnNow() {
  int big = 0;
  for (int i = 0; i < MAX_OUT; i++)
    if (outUsable(i) && outs[i].mA > big) big = outs[i].mA;
  int n = big > 0 ? cfg.supplyMa / big : MAX_ON_COUNT;
  if (n > MAX_ON_COUNT) n = MAX_ON_COUNT;
  if (n < 1) n = 1;
  return n;
}

String outLabel(int i) {
  if (i < 0 || i >= MAX_OUT) return String("?");
  char nm[sizeof(outs[0].name) + 1];
  memcpy(nm, outs[i].name, sizeof(outs[0].name));
  nm[sizeof(outs[0].name)] = 0;
  if (nm[0]) return String(nm);
  return String("out ") + String(i + 1);
}

// ======================= core 1 only from here =======================
// MCP23017 registers, IOCON.BANK = 0
static const uint8_t R_IODIRA = 0x00, R_IODIRB = 0x01, R_GPPUA = 0x0C, R_GPPUB = 0x0D, R_GPIOB = 0x13,
                     R_OLATA = 0x14, R_OLATB = 0x15;

static uint8_t  olat[MAX_BOARDS], olatSent[MAX_BOARDS];   // wanted / last written output latch per board
static bool     portBNow = false;                         // output port the boards were set up for
static bool     onFlag[MAX_OUT];
static uint32_t onAt[MAX_OUT], offAt[MAX_OUT];
static const uint32_t OFF_GAP_US = 15000;                 // a coil stays off at least this long between strikes
static uint16_t onMaOf[MAX_OUT];                          // mA counted when it went on
static int      onCount = 0, onMa = 0;

struct QItem { uint8_t i, vel; uint32_t us, due; };
static QItem q[QSIZE];
static int   qCount = 0;

static int  tPin = -1;           // tester GPIO, fixed at boot
static bool tInv = false, tOn = false;
static uint32_t tOnAt = 0, tOffAt = 0;

static uint32_t lastPass = 0;
static bool     muteEdge = false;  // last seen (muted || updating)
static bool     stuckNew = false;  // a board just became stuck: panic and mute at the next safe point

static uint32_t lgClamp = 0, lgStale = 0, lgFull = 0, lgHeat = 0, lgFault = 0, lgBudget = 0, lgGone = 0, lgHold = 0;
static uint32_t lgPower = 0, lgRec = 0;

// where a strike request came from (internal only, for the log)
enum : uint8_t { SRC_UI, SRC_TRIG, SRC_AUTO };   // UI = page/screen/serial/MQTT/stream; AUTO = demo, seq
static uint32_t bootMs = 0;
static int      pwrPinNow = -1;       // power sense pin, fixed at boot
static bool     pwrRaw = false;
static uint32_t pwrChanged = 0;

static void allOff();
static void boardFault(uint8_t b, const char* why);
static void trigInit();

// ---------------- raw driver access ----------------
static bool regWrite(uint8_t b, uint8_t reg, uint8_t val) {
  Wire.beginTransmission((uint8_t)(BOARD_BASE + b));
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

static bool regRead(uint8_t b, uint8_t reg, uint8_t& val) {
  Wire.beginTransmission((uint8_t)(BOARD_BASE + b));
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)(BOARD_BASE + b), (size_t)1) != 1) return false;
  int v = Wire.read();
  if (v < 0) return false;
  val = (uint8_t)v;
  return true;
}

static inline bool trigActive() { return cfg.trig && !portBNow && bState[0] == B_OK; }

// Both latches to 0. True only when both writes ACKed: then the latch is known off, and a stuck mark clears.
static bool zeroLatches(uint8_t b) {
  bool ok = regWrite(b, R_OLATA, 0);
  ok = regWrite(b, R_OLATB, 0) && ok;
  if (ok && (stuckMask & (1u << b))) {
    stuckMask = (uint8_t)(stuckMask & ~(1u << b));
    evlog("driver 0x%02X latches zeroed: its coils are off", (unsigned)(BOARD_BASE + b));
  }
  return ok;
}

// Bring the bus up once (the very first statement of setup() does it, before the config is even read).
static bool wireUp = false;
static void wireBegin() {
  if (wireUp) return;
  Wire.begin(I2C_SDA, I2C_SCL, 400000);
  Wire.setTimeOut(10);
  wireUp = true;
}

// setup(), first statement: the MCP23017s are not reset by an ESP reset (crash, watchdog, brownout, restart), so a
// coil that was on at that moment is still latched on. Zero every possible address now; needs no config. A missing
// address NACKs at once. Their IODIR is left alone until coreSetup's off-first init.
void driversOffNow() {
  wireBegin();
  for (uint8_t b = 0; b < MAX_BOARDS; b++) {
    regWrite(b, R_OLATA, 0);
    regWrite(b, R_OLATB, 0);
  }
}

// Off first: both latches to 0 BEFORE any pin becomes an output. The other port stays inputs with no pull-ups
// (0x20 port B has pull-ups while the triggers are on), except its pin 7: on current MCP23017 silicon (datasheet
// rev C on) GPA7/GPB7 are output-only, and a changing input there can corrupt SDA, so pin 7 is an output held low.
static bool boardInit(uint8_t b) {
  if (!zeroLatches(b)) return false;
  uint8_t pub = (b == 0 && cfg.trig && !portBNow) ? 0x7F : 0x00;
  bool ok = regWrite(b, R_GPPUA, 0x00) && regWrite(b, R_GPPUB, pub) &&
            regWrite(b, R_IODIRA, portBNow ? 0x7F : 0x00) && regWrite(b, R_IODIRB, portBNow ? 0x00 : 0x7F);
  olat[b] = 0;
  olatSent[b] = 0;
  return ok;
}

// force: every board (boot, rescan, port/trigger change). Otherwise only boards that aren't OK (auto-rescan).
// The triggers are re-read only on a forced scan or when board 0 itself was set up again, so the periodic
// auto-rescan (0x24..0x27 are usually just absent) never resets a trigger or the B6 hold-to-unmute.
static void scanBoards(bool force) {
  portBNow = cfg.portB != 0;
  bool board0 = false;
  for (uint8_t b = 0; b < MAX_BOARDS; b++) {
    uint8_t was = bState[b];
    if (!force && was == B_OK) continue;
    // a board's coils are off before its init (init writes zeros first anyway)
    for (int p = 0; p < 8; p++) {
      int i = b * 8 + p;
      if (onFlag[i]) { onFlag[i] = false; onCount--; onMa -= onMaOf[i]; }
      outOn[i] = 0;
    }
    olat[b] = 0;
    olatSent[b] = 0;
    // a missing address NACKs the first write at once
    Wire.beginTransmission((uint8_t)(BOARD_BASE + b));
    bool here = Wire.endTransmission() == 0;
    if (!here) {
      if (force && was != B_MISSING) {
        bState[b] = B_MISSING;
        evlog("driver 0x%02X not found", (unsigned)(BOARD_BASE + b));
      }
      continue;
    }
    if (b == 0) board0 = true;
    if (boardInit(b)) {
      bState[b] = B_OK;
      if (was != B_OK) {
        evlog("driver 0x%02X OK%s", (unsigned)(BOARD_BASE + b), was == B_FAULT ? " again" : "");
      }
    } else {
      boardFault(b, "init");
    }
  }
  if (force || board0) trigInit();
}

// I2C access failed: mark it, try zeros on both latches, forget its coils, log. When the zeros don't ACK either,
// the latch may still hold a coil on: mark the board stuck. Core 1 then retries the zeros every few ms whatever
// else is going on, and keeps the chimes muted until they land.
static void boardFault(uint8_t b, const char* why) {
  bump(bErr[b]);
  uint8_t was = bState[b];
  bState[b] = B_FAULT;
  if (!zeroLatches(b) && !(stuckMask & (1u << b))) {
    stuckMask = (uint8_t)(stuckMask | (1u << b));
    stuckNew = true;
    evlog("driver 0x%02X: coil may be stuck on, cut 24 V", (unsigned)(BOARD_BASE + b));
  }
  olat[b] = 0;
  olatSent[b] = 0;
  for (int p = 0; p < 8; p++) {
    int i = b * 8 + p;
    if (onFlag[i]) { onFlag[i] = false; onCount--; onMa -= onMaOf[i]; }
    outOn[i] = 0;
  }
  if (was != B_FAULT) evlog("driver 0x%02X FAULT (%s): its coils off", (unsigned)(BOARD_BASE + b), why);
}

static inline void testerWrite(bool on) {
  if (tPin >= 0) digitalWrite(tPin, (on != tInv) ? HIGH : LOW);
}

// Everything off now: tester, every coil, both latches of every board that has answered.
static void allOff() {
  testerWrite(false);
  tOn = false;
  for (int i = 0; i < MAX_OUT; i++) { onFlag[i] = false; outOn[i] = 0; }
  onCount = 0;
  onMa = 0;
  for (uint8_t b = 0; b < MAX_BOARDS; b++) {
    olat[b] = 0;
    olatSent[b] = 0;
    if (bState[b] == B_MISSING && !(stuckMask & (1u << b))) continue;
    if (!zeroLatches(b) && bState[b] == B_OK) boardFault(b, "all off");
  }
  coilsOn = 0;
  maOn = 0;
}

// A stuck board: retry its zeros, one board every 3 ms, with no condition on what else is on, queued or playing.
static uint32_t lastZero = 0;
static uint8_t  zeroNext = 0;
static void serviceStuck(uint32_t now) {
  uint8_t m = stuckMask;
  if (!m || now - lastZero < 3000) return;
  lastZero = now;
  for (int k = 0; k < MAX_BOARDS; k++) {
    uint8_t b = (uint8_t)((zeroNext + k) % MAX_BOARDS);
    if (!(m & (1u << b))) continue;
    zeroLatches(b);
    zeroNext = (uint8_t)(b + 1);
    return;
  }
}

// a non-panic path that clears the queue counts and logs what it drops (nothing is dropped silently)
static void dropQueue(const char* why);

// one OLAT write per board per pass, only when it changed
static void flushOut() {
  for (uint8_t b = 0; b < MAX_BOARDS; b++) {
    if (bState[b] != B_OK || olat[b] == olatSent[b]) continue;
    if (regWrite(b, portBNow ? R_OLATB : R_OLATA, olat[b])) olatSent[b] = olat[b];
    else boardFault(b, "write");
  }
}

// ---------------- the strike queue ----------------
static void clearQueue() { qCount = 0; qn = 0; }

static void dropQueue(const char* why) {
  if (qCount) {
    nDropped = nDropped + (uint32_t)qCount;
    evlog("%s: dropped %d queued (%lu dropped)", why, qCount, (unsigned long)nDropped);
  }
  clearQueue();
}

static void qRemove(int k) {
  for (int j = k; j < qCount - 1; j++) q[j] = q[j + 1];
  qCount--;
  qn = (uint8_t)qCount;
}

static void refuseFault(int i) {
  bump(nFault);
  if (every(lgFault, 2000))
    evlog("out %d refused: driver 0x%02X not OK (%lu)", i + 1, (unsigned)(BOARD_BASE + i / 8), (unsigned long)nFault);
}

// THE one place a coil goes on. Clamp, count, log; the off time is set in the same block as the on bit.
static void fire(uint8_t i, uint32_t us, uint8_t vel, uint32_t now) {
  uint32_t cap = outCap(i);
  if (us > cap) {
    bump(nClamped);
    if (every(lgClamp, 1000))
      evlog("clamp out %d: %lu -> %lu us (%lu)", i + 1, (unsigned long)us, (unsigned long)cap, (unsigned long)nClamped);
    us = cap;
  }
  if (us > HARD_CAP_US) us = HARD_CAP_US;   // outCap already guarantees this; belt and braces
  if (us < MIN_PULSE_US) us = MIN_PULSE_US;
  uint8_t b = i / 8;
  {
    olat[b] = (uint8_t)(olat[b] | (1u << (i % 8)));
    onFlag[i] = true;
    onAt[i] = now;
    offAt[i] = now + us;
  }
  onMaOf[i] = outs[i].mA;
  onCount++;
  onMa += onMaOf[i];
  outOn[i] = 1;
  heat[i] = heat[i] + us / 1000.0f;
  bump(strikes[i]);
  bump(nPlayed);
  bump(wearCount[i]);                          // lifetime count; core 0 saves blob "wear" when dirty
  wearDirty = true;
  lastPlayed = (uint16_t)((uint16_t)i << 8 | vel);
  lastPlayedMs = millis();
  if (chimesToNet) {
    NoteMsg m = {outs[i].note, vel};
    xQueueSend(chimesToNet, &m, 0);
  }
}

// Queue a strike. us = 0: velocity curve. Due = t0 + fixed latency, kept sorted by due time.
// src: SRC_* (which prompt a refusal may trigger; it never changes what is allowed).
static bool requestOut(int i, uint8_t vel, uint32_t us, uint32_t t0, uint8_t src) {
  if (updating) return false;
  if (muted) return false;
  if (i < 0 || i >= MAX_OUT) return false;
  if (pwrState == 0) {                         // no 24 V: refuse everything, so nothing queues up waiting
    bump(nNoPower);
    if (every(lgPower, 5000)) evlog("no 24 V: plug in the power supply (%lu refused)", (unsigned long)nNoPower);
    return false;
  }
  const OutCfg& o = outs[i];
  if (o.kind == K_OFF) return false;
  if (cfg.solo && cfg.solo != i + 1) return false;
  if (bState[i / 8] != B_OK) { refuseFault(i); return false; }
  if (!us) {
    if (!vel) return false;
    if (vel > 127) vel = 127;
    uint32_t mn = o.minUs, fu = o.fullUs;
    if (fu < mn) fu = mn;
    float g = cfg.gamma;
    if (!(g > 0.1f && g < 10.0f)) g = 1.6f;
    us = mn + (uint32_t)((float)(fu - mn) * powf(vel / 127.0f, g) + 0.5f);
  }
  int lat = cfg.latUs;
  if (lat < 0) lat = 0;
  if (lat > 30000) lat = 30000;
  if (!t0) t0 = micros();
  uint32_t due = t0 + (uint32_t)lat;
  if (qCount >= QSIZE) {
    bump(nDropped);
    if (every(lgFull, 1000)) evlog("queue full: dropped out %d (%lu dropped)", i + 1, (unsigned long)nDropped);
    return false;
  }
  int k = qCount;
  while (k > 0 && (int32_t)(q[k - 1].due - due) > 0) { q[k] = q[k - 1]; k--; }
  q[k].i = (uint8_t)i;
  q[k].vel = vel;
  q[k].us = us;
  q[k].due = due;
  qCount++;
  qn = (uint8_t)qCount;
  if (qCount > qPeak) qPeak = (uint8_t)qCount;
  return true;
}

// Fire what is due, in due order. Rearm-waiting outputs let others behind them go; the supply budget does not.
static void serviceQueue(uint32_t now) {
  int k = 0;
  while (k < qCount) {
    QItem& e = q[k];
    int32_t late = (int32_t)(now - e.due);
    if (late < 0) break;                       // sorted: nothing further is due
    int i = e.i;
    if (late > (int32_t)STALE_US) {
      bump(nDropped);
      if (every(lgStale, 1000))
        evlog("stale: dropped out %d, %ld ms late (%lu dropped)", i + 1, (long)(late / 1000), (unsigned long)nDropped);
      qRemove(k);
      continue;
    }
    if (bState[i / 8] != B_OK) { refuseFault(i); qRemove(k); continue; }
    if (outs[i].kind == K_OFF || (cfg.solo && cfg.solo != i + 1)) {
      bump(nDropped);
      if (every(lgGone, 1000)) evlog("dropped out %d: turned off or not solo (%lu dropped)", i + 1, (unsigned long)nDropped);
      qRemove(k);
      continue;
    }
    // rearm: it waits. Counted from the strike AND from its off time, so a long pulse can never be followed in
    // the same pass by the next strike (that would skip the off write and merge two strikes into one long ON).
    if (onFlag[i] || now - onAt[i] < REARM_US || now - offAt[i] < OFF_GAP_US) { k++; continue; }
    float add = e.us / 1000.0f;
    if (heat[i] + add > HEAT_CAP_MS) {
      bump(nHeat);
      refusedAt[i] = millis() | 1;
      if (every(lgHeat, 1000)) evlog("out %d too hot: refused (%lu)", i + 1, (unsigned long)nHeat);
      qRemove(k);
      continue;
    }
    if (onCount >= MAX_ON_COUNT) break;
    int need = outs[i].mA;
    if (onMa + need > cfg.supplyMa) {
      if (onCount > 0) break;                  // waits for a coil to drop out
      // nothing on: one strike may go alone, or the queue could never move
      if (every(lgBudget, 60000))
        evlog("out %d alone over budget: %d > %d mA", i + 1, need, cfg.supplyMa);
    }
    uint32_t us = e.us;
    uint8_t vel = e.vel;
    qRemove(k);
    fire((uint8_t)i, us, vel, now);
  }
}

// ---------------- heat and off times ----------------
static uint32_t lastLeak = 0;
static void serviceOff(uint32_t now) {
  float dtMs = (float)(now - lastLeak) / 1000.0f;
  lastLeak = now;
  if (dtMs > 1000.0f) dtMs = 1000.0f;
  for (int i = 0; i < MAX_OUT; i++) {
    float h = heat[i];
    if (h > 0.0f) {
      h -= dtMs * HEAT_LEAK;
      heat[i] = h > 0.0f ? h : 0.0f;
    }
    if (!onFlag[i]) continue;
    if ((int32_t)(now - offAt[i]) >= 0 || now - onAt[i] >= HARD_CAP_US) {
      uint8_t b = i / 8;
      olat[b] = (uint8_t)(olat[b] & ~(1u << (i % 8)));
      onFlag[i] = false;
      onCount--;
      onMa -= onMaOf[i];
      outOn[i] = 0;
    }
  }
}

// ---------------- tester GPIO: strike only ----------------
static void testerTap() {
  if (muted || updating || tPin < 0 || tOn) return;
  if (holdWord & 0xFF) {                       // a flash write is waiting for quiet: no tap now
    if (every(lgHold, 1000)) evlog("tester tap refused: saving settings");
    return;
  }
  uint32_t now = micros();
  if (solTaps && now - tOnAt < SOL_REARM_US) return;
  int ms = cfg.solMs;
  if (ms < SOL_MS_MIN) ms = SOL_MS_MIN;
  if (ms > SOL_MS_MAX) ms = SOL_MS_MAX;
  uint32_t us = (uint32_t)ms * 1000;
  if (us > HARD_CAP_US) us = HARD_CAP_US;
  {
    testerWrite(true);
    tOn = true;
    tOnAt = now;
    tOffAt = now + us;
  }
  bump(solTaps);
}

static inline void testerService(uint32_t now) {
  if (tOn && ((int32_t)(now - tOffAt) >= 0 || now - tOnAt >= HARD_CAP_US)) { testerWrite(false); tOn = false; }
}

// ---------------- demo and sequencer ----------------
static int      demoIdx = 0;
static uint32_t demoNext = 0;
static int      seqK = 0;
static uint32_t seqT = 0;     // on-grid start of step seqK (swing added on top)
static bool     seqOnce = false;  // play one pass whatever the loop setting (a free-run take's playback)
// Intro build (/seqbuild): the pattern starts slow and sparse and grows into itself. Stage k plays rows 0..k
// (row 0 on quarters only for stages 0..3); the tempo slides from buildFrom to the pattern's own bpm.
// Each stage lasts buildPer passes; after BUILD_STAGES stages it is just the pattern.
static const int BUILD_STAGES = 12;
static bool     buildOn = false;
static int      buildPer = 2, buildFrom = 60, buildPass = 0;
// Beat change glide: after a queued switch the tempo slides from the old beat's to the new one's over GLIDE_BARS bars.
static const int GLIDE_BARS = 2;
static float    glideFrom = 0;
static int      glideK = 0, glideLen = 0;
static int      skipStep = -1;    // overdub: cells just recorded on the step about to play aren't struck twice
static uint16_t skipRows = 0;

static void stopDemo() { demoSong = 0; demoIdx = 0; }
// ---------------- shows (show.cpp loads showBuf; here it is only read) ----------------
static uint32_t showIdx = 0, showStartUs = 0;
static void stopShow() { showOn = -1; showIdx = 0; showPosMs = 0; }
static void stopSeq() { seqFill = 0; seqMuteOuts = 0; glideLen = 0; seqBpmNow = 0; buildOn = false; seqSlot = -1; seqStep = 0; seqK = 0; seqNext = -1; seqOnce = false; skipStep = -1; }

static inline int slotNow() { int c = curSlot; return (c >= 0 && c < SEQ_SLOTS) ? c : 0; }
static inline int patSteps(const Pattern& p) {
  int s = p.steps;
  return s < 1 ? 1 : (s > SEQ_STEPS ? SEQ_STEPS : s);
}
static inline int effBpm(const Pattern& p) {           // the pattern's tempo plus the live knob offset
  int bpm = (int)p.bpm + seqBpmAdj;
  return bpm < 30 ? 30 : (bpm > 240 ? 240 : bpm);
}
static inline uint32_t patStepUs(const Pattern& p) {   // 60000/bpm/4 ms: a 16th
  return 15000000UL / (uint32_t)effBpm(p);
}
static inline uint32_t patSwingUs(const Pattern& p, uint32_t stepUs) {   // odd steps are late by swing% of a step
  int s = (int)p.swing + seqSwingAdj;                   // plus the live knob offset
  uint32_t sw = s < 0 ? 0 : (s > 75 ? 75 : s);
  return stepUs * sw / 100;
}
// steps in a bar of the pattern's time signature (TIME_SIGS[ts].steps); a pattern shorter than that is one bar
static inline int patBar(const Pattern& p, int steps) {
  int ts = p.ts < NUM_TS ? p.ts : 0;
  int b = TIME_SIGS[ts].steps;
  return (b < 1 || b > steps) ? steps : b;
}

static void recDone(bool playback);

// a MIDI note -> every output with that note (fold into 48..72 if none, when fold is on)
static void noteStrike(uint8_t note, uint8_t vel, uint32_t t0, uint8_t src) {
  if (!note || !vel) return;
  for (int pass = 0; pass < 2; pass++) {
    int n = 0;
    for (int i = 0; i < MAX_OUT; i++) {
      if (outs[i].kind == K_OFF || outs[i].note != note) continue;
      n++;
      requestOut(i, vel, 0, t0, src);
    }
    if (n || !cfg.fold || pass) return;
    uint8_t f = note;
    while (f < 48) f = (uint8_t)(f + 12);
    while (f > 72) f = (uint8_t)(f - 12);
    if (f == note) return;
    note = f;
  }
}

static void startDemo(int s) {
  if (s < 1 || s > NUM_SONGS) return;
  if (muted || updating) { evlog("demo: muted, not started"); return; }
  if (seqSlot >= 0) stopSeq();
  if (showOn >= 0) { stopShow(); evlog("show: stopped (song)"); }
  demoIdx = 0;
  demoNext = micros();
  demoSong = s;
  evlog("demo: %s", SONGS[s - 1].name);
}

static void serviceDemo(uint32_t now) {
  int s = demoSong;
  if (s < 1 || s > NUM_SONGS) return;
  const Song& sg = SONGS[s - 1];
  if ((int32_t)(now - demoNext) > 200000) demoNext = now;   // fell far behind (stall): carry on from now
  while ((int32_t)(now - demoNext) >= 0) {
    if (demoIdx >= sg.count) { stopDemo(); evlog("demo: done"); return; }
    const DN& d = sg.n[demoIdx++];
    if (d.note) noteStrike(d.note, 100, demoNext, SRC_AUTO);
    demoNext += (uint32_t)d.len * sg.eighthMs * 1000;    // absolute: no drift
  }
}

static void startShow(int slot) {
  if (slot < 0 || slot >= SHOW_SLOTS) return;
  if (muted || updating) { evlog("show: muted, not started"); return; }
  if (!showReady || !showBuf || !showN) { evlog("show: not loaded"); return; }
  if (demoSong) stopDemo();
  if (seqSlot >= 0) stopSeq();
  showIdx = 0;
  showStartUs = micros() + 100000;             // a breath before the first hit
  showPosMs = 0;
  showOn = slot;
  evlog("show: playing %d, %lu hits", slot + 1, (unsigned long)showN);
}

// Hits go into the strike queue when their time comes (t0 = their exact time, so the fixed latency keeps the
// spacing exact). A stall (a flash write) shifts the rest of the show later instead of bunching it up.
static void serviceShow(uint32_t now) {
  if (showOn < 0) return;
  if (!showReady || !showBuf) { stopShow(); evlog("show: unloaded, stopped"); return; }
  uint32_t n = showN;
  while (showIdx < n) {
    const ShowEv& e = showBuf[showIdx];
    uint32_t t0 = showStartUs + e.tMs * 1000u;
    int32_t late = (int32_t)(now - t0);
    if (late < 0) break;
    if (late > 200000) { showStartUs += (uint32_t)late; t0 = now; }
    if (e.out >= SERVO_BASE) {                 // a servo shaker hit: hand it to the servo task, never wait
      if (e.out < SERVO_BASE + SERVO_CH && servoQ) {
        ServoMsg m = {(uint8_t)(e.out - SERVO_BASE), (uint8_t)(e.vel ? e.vel : 100)};
        if (xQueueSend(servoQ, &m, 0) != pdTRUE) servoLost = servoLost + 1;
      }
    } else {
      requestOut(e.out, e.vel ? e.vel : 100, e.us, t0, SRC_AUTO);
    }
    showIdx++;
  }
  int32_t pos = (int32_t)(now - showStartUs);
  showPosMs = pos > 0 ? (uint32_t)pos / 1000u : 0;
  if (showIdx >= n) { stopShow(); evlog("show: done"); }
}

static void startSeq(int slot) {
  if (slot < 0 || slot >= SEQ_SLOTS) return;
  if (muted || updating) { evlog("seq: muted, not started"); return; }
  if (demoSong) stopDemo();
  if (showOn >= 0) { stopShow(); evlog("show: stopped (beat)"); }
  seqK = 0;
  seqT = micros();
  seqStep = 0;
  seqNext = -1;
  seqOnce = false;
  skipStep = -1;
  buildOn = false;
  buildPass = 0;
  glideLen = 0;
  seqFill = 0;
  seqSlot = slot;
  evlog("seq: playing %d %.12s", slot + 1, pats[slot].name);
}

// Steps follow p.steps (the time signature's beat groups are only drawn); swing up to 75 %.
static void serviceSeq(uint32_t now) {
  int slot = seqSlot;
  if (slot < 0 || slot >= SEQ_SLOTS) return;
  const Pattern& p = pats[slot];
  int steps = patSteps(p);
  if (seqK >= steps) {                         // steps shortened while playing
    if ((!p.loop || seqOnce) && seqNext < 0) { stopSeq(); evlog("seq: done"); return; }
    seqK = 0;
  }
  uint32_t stepUs = patStepUs(p);
  int stage = BUILD_STAGES;
  if (buildOn) {
    stage = buildPass / buildPer;
    if (stage >= BUILD_STAGES) { buildOn = false; stage = BUILD_STAGES; evlog("seq: intro done, %.12s", p.name); }
    else {
      float prog = (buildPass + (float)seqK / steps) / (float)(BUILD_STAGES * buildPer);
      float bpm = buildFrom + (effBpm(p) - buildFrom) * prog;
      if (bpm < 30) bpm = 30;
      if (bpm > 240) bpm = 240;
      stepUs = (uint32_t)(15000000.0f / bpm);
    }
  } else if (glideK < glideLen) {                // just switched beats: slide to the new tempo
    float bpm = glideFrom + (effBpm(p) - glideFrom) * (float)glideK / (float)glideLen;
    if (bpm < 30) bpm = 30;
    if (bpm > 240) bpm = 240;
    stepUs = (uint32_t)(15000000.0f / bpm);
  }
  uint32_t at = seqT + ((seqK & 1) ? patSwingUs(p, stepUs) : 0);
  if ((int32_t)(now - at) < 0) return;
  if ((int32_t)(now - at) > 200000) { seqT = now; at = now; }   // fell far behind: carry on from now
  seqStep = seqK;
  seqBpmNow = (int)(15000000UL / stepUs);
  if (glideK < glideLen) glideK++;
  bool skip = skipStep == seqK;
  // fill: the last half bar (up to 8 steps) becomes a roll round the beat's drums (row 0 keeps going):
  // eighths, then sixteenths, getting louder. It ends on the bar line, where a queued beat comes in.
  int bar = patBar(p, steps), inBar = seqK % bar, fillLen = bar >= 8 ? 8 : bar;
  if (seqFill == 1 && !buildOn && inBar == bar - fillLen) { seqFill = 2; fillIdx = 0; }
  bool filling = seqFill == 2;
  if (filling) {
    int pos = inBar - (bar - fillLen);
    if (pos >= 0 && (pos >= fillLen / 2 || (pos & 1) == 0)) {
      uint8_t fo[SEQ_ROWS]; int n = 0;
      uint8_t r0 = p.row[0];
      for (int r = 0; r < SEQ_ROWS; r++) {
        uint8_t o = p.row[r];
        if (o == SEQ_NONE || o >= MAX_OUT || o == r0 || outs[o].kind == K_OFF || ((seqMuteOuts >> o) & 1ULL)) continue;
        bool dup = false; for (int i = 0; i < n; i++) if (fo[i] == o) dup = true;
        if (!dup) fo[n++] = o;
      }
      if (n) {
        int v = 70 + (57 * pos) / (fillLen > 1 ? fillLen - 1 : 1);
        requestOut(fo[fillIdx++ % n], (uint8_t)(v > 127 ? 127 : v), 0, at, SRC_AUTO);
      }
    }
  }
  for (int r = 0; r < SEQ_ROWS; r++) {
    uint8_t o = p.row[r];
    if (o == SEQ_NONE || o >= MAX_OUT) continue;
    uint8_t v = p.vel[r][seqK];
    if (!v) continue;
    if (buildOn && r > stage) continue;                       // intro: this row hasn't come in yet
    if (buildOn && r == 0 && stage < 4) continue;             // intro: row 0 is the steady pulse below instead
    if (skip && ((skipRows >> r) & 1)) continue;   // just played live and recorded here
    if ((seqMuteOuts >> o) & 1ULL) continue;                  // live: dropped out of the beat
    if (filling && r != 0) continue;                          // fill: the roll above replaces the other rows
    requestOut(o, v > 127 ? 127 : v, 0, at, SRC_AUTO);
  }
  if (buildOn && stage < 4 && (seqK % 4) == 0 && p.row[0] != SEQ_NONE && p.row[0] < MAX_OUT) {
    uint8_t pv = 0;                                           // intro: row 0's instrument on every beat,
    for (int c = 0; c < steps; c++) if (p.vel[0][c] > pv) pv = p.vel[0][c];   // as loud as its loudest cell
    if (pv) requestOut(p.row[0], pv > 127 ? 127 : pv, 0, at, SRC_AUTO);
  }
  if (skip) { skipStep = -1; skipRows = 0; }
  seqT += stepUs;
  seqK++;
  if (seqK >= steps) {
    seqK = 0;
    if (buildOn) buildPass++;
    if ((!p.loop || seqOnce) && seqNext < 0) { stopSeq(); evlog("seq: done"); return; }
  }
  if (seqFill == 2 && seqK % bar == 0) seqFill = 0;          // fill done on the bar line
  // a queued slot change: switch at the end of the bar (or of the pattern), keeping the beat
  int nx = seqNext;
  if (nx >= 0 && seqK % patBar(p, steps) == 0) {
    seqNext = -1;
    if (nx < SEQ_SLOTS && nx != slot) {
      const Pattern& np = pats[nx];
      glideFrom = 15000000.0f / (float)stepUs;   // the tempo we are at now (intro, glide or plain)
      glideK = 0;
      glideLen = (fabsf(glideFrom - effBpm(np)) < 0.5f) ? 0 : GLIDE_BARS * patBar(np, patSteps(np));
      buildOn = false;
      seqOnce = false;
      skipStep = -1;
      seqK = 0;
      seqSlot = nx;
      evlog("seq: playing %d %.12s", nx + 1, pats[nx].name);
    }
  }
}

// ---------------- note record into a pattern (ROUND2.md) ----------------
// Overdub when the slot is playing: each note-on goes to the nearest step of the running pattern. Otherwise the
// first note starts a free-running take (step 0 = that note) for one pattern length, which then plays back once.
// Core 1 writes only single bytes of pats[]; recState 3 = take over, core 0 saves it and speaks.
static bool     recFree = false;      // the take runs on its own clock (slot not playing)
static uint32_t recT0 = 0, recStepUs = 0, recSwUs = 0, recDoneMs = 0;
static int      recSteps = 0;

// The step nearest time t, among baseK-1..baseK+1; base = on-grid time of step baseK, odd steps swung by swUs.
static int nearestStep(uint32_t t, uint32_t base, int baseK, uint32_t stepUs, uint32_t swUs) {
  int best = baseK;
  uint32_t bestD = 0xFFFFFFFFu;
  for (int d = -1; d <= 1; d++) {
    int k = baseK + d;
    uint32_t at = base + (uint32_t)((int32_t)stepUs * d) + ((k & 1) ? swUs : 0);
    int32_t df = (int32_t)(t - at);
    uint32_t a = df < 0 ? (uint32_t)(-df) : (uint32_t)df;
    if (a < bestD) { bestD = a; best = k; }
  }
  return best;
}

static inline uint8_t recVel(uint8_t v) { return v < 80 ? 60 : (v < 114 ? 100 : 127); }   // ghost/medium/accent

static bool rowEmptyCells(const Pattern& p, int r) {
  for (int k = 0; k < SEQ_STEPS; k++) if (p.vel[r][k]) return false;
  return true;
}

// The row for a note: the row whose output answers it, else the first empty row (preferring one labelled with that
// output's drum role, then an unlabelled one, then any empty row with no cells), which takes the first usable
// output answering the note. -1 = nowhere to put it.
static int recRow(Pattern& p, uint8_t note) {
  uint8_t n = note;
  bool any = false;
  for (int i = 0; i < MAX_OUT && !any; i++) any = outs[i].kind != K_OFF && outs[i].note == n;
  if (!any && cfg.fold) {                      // as noteStrike: a note nothing answers folds into 48..72
    while (n < 48) n = (uint8_t)(n + 12);
    while (n > 72) n = (uint8_t)(n - 12);
  }
  for (int r = 0; r < SEQ_ROWS; r++) {
    uint8_t o = p.row[r];
    if (o < MAX_OUT && outs[o].kind != K_OFF && outs[o].note == n) return r;
  }
  int out = -1;
  for (int i = 0; i < MAX_OUT && out < 0; i++) if (outUsable(i) && outs[i].note == n) out = i;
  if (out < 0) return -1;
  uint8_t role = outs[out].role;
  int r = -1, how = 0;
  for (int k = 0; k < SEQ_ROWS && r < 0; k++)
    if (p.row[k] == SEQ_NONE && role != R_NONE && p.rowRole[k] == role) { r = k; how = 1; }
  for (int k = 0; k < SEQ_ROWS && r < 0; k++)
    if (p.row[k] == SEQ_NONE && p.rowRole[k] == R_NONE) { r = k; how = 2; }
  for (int k = 0; k < SEQ_ROWS && r < 0; k++)
    if (p.row[k] == SEQ_NONE && rowEmptyCells(p, k)) { r = k; how = 3; }
  if (r < 0) return -1;
  if (how == 2) for (int k = 0; k < SEQ_STEPS; k++) if (p.vel[r][k]) p.vel[r][k] = 0;   // leftovers would play
  if (how != 1) p.rowRole[r] = role;
  p.row[r] = (uint8_t)out;                     // last: the row only plays once its cells are as meant
  return r;
}

// A played note (from the page/screen/MQTT). It still strikes normally; this only records.
static void recNote(uint8_t note, uint8_t vel, uint32_t t) {
  int st = recState, s = recSlot;
  if ((st != 1 && st != 2) || s < 0 || s >= SEQ_SLOTS || !note || !vel) return;
  Pattern& p = pats[s];
  int k;
  bool ahead = false;
  if (st == 1 && seqSlot == s) { recState = 2; recFree = false; st = 2; }   // started playing meanwhile: overdub
  if (st == 1) {                               // armed, slot not playing: this note starts the take, at step 0
    recSteps = patSteps(p);
    recStepUs = patStepUs(p);
    recSwUs = patSwingUs(p, recStepUs);
    recT0 = t;
    recFree = true;
    recState = 2;
    evlog("rec: take started, slot %d, %d steps", s + 1, recSteps);
    k = 0;
  } else if (recFree) {
    uint32_t el = (int32_t)(t - recT0) > 0 ? t - recT0 : 0;
    if (el >= (uint32_t)recSteps * recStepUs) return;   // after the take (it ends this pass)
    int k0 = (int)(el / recStepUs);
    k = nearestStep(t, recT0 + (uint32_t)k0 * recStepUs, k0, recStepUs, recSwUs);
    if (k < 0) k = 0;
    if (k >= recSteps) k = 0;                  // the last half step rounds to the next downbeat
  } else {
    if (seqSlot != s) return;
    int steps = patSteps(p);
    uint32_t stepUs = patStepUs(p);
    int base = seqK;                           // seqK: the next step to play, on-grid at seqT
    k = nearestStep(t, seqT, base, stepUs, patSwingUs(p, stepUs));
    ahead = k >= base;
    k = ((k % steps) + steps) % steps;
  }
  int r = recRow(p, note);
  if (r < 0) {
    if (every(lgRec, 2000)) evlog("rec: no free row (or no usable output) for note %u", (unsigned)note);
    return;
  }
  p.vel[r][k] = recVel(vel);
  if (ahead) {                                 // that step hasn't played yet: don't strike it a second time
    if (skipStep != k) { skipStep = k; skipRows = 0; }
    skipRows = (uint16_t)(skipRows | (1u << r));
  }
  recNotes = recNotes + 1;
  patEdited(s);
}

// End the take: state 3, core 0 saves and speaks. A free-run take that ran its full length plays back once.
static void recDone(bool playback) {
  int st = recState, s = recSlot;
  if (st != 1 && st != 2) return;
  bool wasFree = recFree && st == 2;
  recFree = false;
  recDoneMs = millis() | 1;
  recState = 3;
  evlog("rec: slot %d done, %d note(s)", s + 1, (int)recNotes);
  if (playback && wasFree && recNotes > 0 && !muted && !updating && s >= 0 && s < SEQ_SLOTS) {
    if (demoSong) stopDemo();
    stopShow();
    seqK = 0;
    seqT = recT0 + (uint32_t)recSteps * recStepUs;   // on the beat the take ended on
    seqStep = 0;
    seqNext = -1;
    seqOnce = true;
    skipStep = -1;
    seqSlot = s;
    evlog("rec: playing the take back");
  }
}

static void recArm(int slot) {
  if (slot < 0 || slot >= SEQ_SLOTS || updating) return;
  if (muted) { evlog("rec: muted, not armed"); return; }
  if (recState == 3 && millis() - recDoneMs < 2000) { evlog("rec: still saving the last take"); return; }
  if (demoSong) { stopDemo(); evlog("demo: stopped (recording)"); }
  recNotes = 0;
  recFree = false;
  skipStep = -1;
  recSlot = slot;
  if (seqSlot == slot) { recState = 2; evlog("rec: overdub into slot %d", slot + 1); }
  else { recState = 1; evlog("rec: slot %d armed, waiting for the first note", slot + 1); }
}

// once per pass: overdub follows the playing slot; a free-run take ends after one pattern length
static void serviceRec(uint32_t now) {
  int st = recState;
  if (st == 1 && seqSlot == recSlot) { recState = 2; recFree = false; evlog("rec: overdub into slot %d", recSlot + 1); }
  else if (st == 2 && !recFree && seqSlot != recSlot) recDone(false);          // stopped or switched: take over
  else if (st == 2 && recFree && seqSlot == recSlot) recFree = false;          // started meanwhile: now overdub
  else if (st == 2 && recFree && (int32_t)(now - (recT0 + (uint32_t)recSteps * recStepUs)) >= 0) recDone(true);
}

// ---------------- panic ----------------
static void doPanic(bool mute, const char* src) {
  lastPanicMs = millis();
  if (mute) muted = true;
  allOff();
  clearQueue();
  stopDemo();
  stopSeq();
  stopShow();
  recDone(false);
  calAbort = true;
  bump(nPanics);
  muteEdge = muted || updating;                // the mute edge below needn't repeat this
  evlog("PANIC (%s)%s", src ? src : "?", mute ? ", muted" : "");
}

// Panel button, BOOT and trigger B6: a press always panics and mutes. Held 1.5 s it unmutes, but only when the
// chimes were already muted before that press, calmly: no panic from ANY source (any button, screen, page, MQTT,
// serial, a stuck coil) in the last 5 s, and this button released for more than 2 s before the press. So a burst
// of emergency presses, contact chatter, or a press right after another panic can never arm the unmute.
// seq: nPanics right after this press's own panic; any other panic during the hold cancels the unmute.
struct PBtn { bool raw, stable, wasMuted, holdDone; uint32_t changed, downAt, upAt; const char* name; uint32_t seq; };
static PBtn btnPanel = {false, false, false, true, 0, 0, 0, "panic button", 0};
static PBtn btnBoot  = {false, false, false, true, 0, 0, 0, "BOOT", 0};
static PBtn btnTrig  = {false, false, false, true, 0, 0, 0, "trigger B6", 0};
static int  btnPin = -1;

static void btnUpdate(PBtn& b, bool low, uint32_t ms) {
  if (low != b.raw) { b.raw = low; b.changed = ms; }
  if (b.raw != b.stable && ms - b.changed >= 15) {
    b.stable = b.raw;
    if (b.stable) {
      b.wasMuted = muted && ms - lastPanicMs > 5000 && ms - b.upAt > 2000;   // decided before this press panics
      b.downAt = ms;
      b.holdDone = false;
      doPanic(true, b.name);
      b.seq = nPanics;
    } else {
      b.upAt = ms;
    }
  }
  if (b.stable && !b.holdDone && ms - b.downAt >= 1500) {
    b.holdDone = true;
    if (b.wasMuted && nPanics != b.seq) evlog("unmute cancelled (%s held): another panic came in", b.name);
    else if (b.wasMuted && stuckMask) evlog("unmute refused (%s held): a coil may be stuck on", b.name);
    else if (b.wasMuted && !updating) {
      muted = false;
      muteEdge = muted || updating;
      evlog("unmuted (%s held)", b.name);
    }
  }
}

// ---------------- triggers: contacts to GND on 0x20 port B ----------------
// B0..B5 strike, B6 is the panic contact, B7 is never read (output-only on current MCP23017s; held low).
static const uint8_t TRIG_OUT[6] = {0, 7, 12, 16, 19, 24};   // B0..B5 -> outputs 1, 8, 13, 17, 20, 25
static bool     trigStable[6], trigRaw[6];
static uint32_t trigChanged[6];
static uint32_t trigLast = 0;

static void trigInit() {
  uint32_t ms = millis();
  uint8_t g = 0xFF;
  if (trigActive() && !regRead(0, R_GPIOB, g)) { boardFault(0, "trigger read"); g = 0xFF; }
  for (int k = 0; k < 6; k++) {                // a contact already closed doesn't count as a press
    trigStable[k] = trigRaw[k] = !((g >> k) & 1);
    trigChanged[k] = ms;
  }
  btnTrig.raw = btnTrig.stable = !((g >> 6) & 1);
  btnTrig.changed = ms;
  btnTrig.holdDone = true;
}

static void serviceTriggers(uint32_t now) {
  if (!trigActive() || now - trigLast < 2000) return;
  trigLast = now;
  uint8_t g;
  if (!regRead(0, R_GPIOB, g)) { boardFault(0, "trigger read"); return; }
  uint32_t ms = millis();
  for (int k = 0; k < 6; k++) {
    bool low = !((g >> k) & 1);
    if (low != trigRaw[k]) { trigRaw[k] = low; trigChanged[k] = ms; }
    if (trigRaw[k] == trigStable[k] || ms - trigChanged[k] < 10) continue;
    trigStable[k] = trigRaw[k];
    if (trigStable[k]) requestOut(TRIG_OUT[k], 110, 0, now, SRC_TRIG);
  }
  btnUpdate(btnTrig, !((g >> 6) & 1), ms);
}

// a pin the power sense may take: a header pin with no other job (never the tester's MOSFET gate)
static bool pinFree(int p) {
  if (p < 0 || !hdrPin(p)) return false;
  if (p == 9) return false;                    // G9 is where the tester MOSFET is wired: a pull-up there could hold it on
  if (p == cfg.solPin || p == cfg.btnPin || p == cfg.pzPin) return false;
  return true;
}

// ---------------- messages from core 0 ----------------
static void handleMsg(const Msg& m) {
  switch (m.kind) {
    case M_NOTE:  noteStrike(m.a, m.v, m.t0, SRC_UI); recNote(m.a, m.v, m.t0); break;
    case M_OUT:   requestOut(m.a, m.v, 0, m.t0, SRC_UI); break;
    case M_EXACT: if (m.us) requestOut(m.a, m.v ? m.v : 100, m.us, m.t0, SRC_UI); break;   // still clamped in fire()
    case M_TAP:   testerTap(); break;
    case M_RESCAN:
      allOff(); dropQueue("rescan");
      evlog("rescan");
      scanBoards(true); allOff();
      lastPass = micros();
      break;
    case M_PORT:
      if ((m.a ? 1 : 0) == cfg.portB) break;   // no change: nothing goes off, nothing re-inits
      allOff(); dropQueue("port change");
      cfg.portB = m.a ? 1 : 0;
      evlog("outputs on port %c", m.a ? 'B' : 'A');
      scanBoards(true); allOff();
      lastPass = micros();
      break;
    case M_TRIG:
      if ((m.a ? 1 : 0) == cfg.trig) break;
      allOff(); dropQueue("trigger change");
      cfg.trig = m.a ? 1 : 0;
      evlog("triggers %s", m.a ? "on" : "off");
      scanBoards(true); allOff();
      lastPass = micros();
      break;
    case M_DEMO:  if (m.a == 0) { if (demoSong) evlog("demo: stopped"); stopDemo(); } else startDemo(m.a); break;
    case M_SEQ:   if (m.a == SEQ_NONE) { if (seqSlot >= 0) evlog("seq: stopped"); stopSeq(); }
                  else if (!m.v && seqSlot >= 0 && m.a < SEQ_SLOTS) {
                    // already playing: never cut off. Another beat comes in at the next bar line (and the tempo
                    // glides); the beat that is playing just cancels a queued change.
                    seqNext = (m.a == seqSlot) ? -1 : (int)m.a;
                    if (seqNext >= 0) evlog("seq: %.12s next, at the bar line", pats[m.a].name);
                  } else {
                    startSeq(m.a);
                    if (m.v && seqSlot == m.a) {   // v = passes per intro stage, us = starting bpm
                      buildOn = true; buildPass = 0;
                      buildPer = m.v > 8 ? 8 : m.v;
                      buildFrom = m.us < 30 ? 30 : (m.us > 240 ? 240 : (int)m.us);
                      evlog("seq: intro from %d BPM, %d pass(es) a stage", buildFrom, buildPer);
                    }
                  }
                  break;
    case M_SHOW:  if (m.a == 255) { if (showOn >= 0) evlog("show: stopped"); stopShow(); } else startShow(m.a); break;
    case M_REC:                                // a slot arms; 255, or any M_REC while armed/recording, stops
      if (m.a == SEQ_NONE || recState == 1 || recState == 2) recDone(false);
      else recArm(m.a);
      break;
    default: break;
  }
}

// ---------------- setup and the pass ----------------
void coreSetup() {
  tPin = cfg.solPin;                           // pins are applied at boot only
  tInv = cfg.solInv != 0;
  if (tPin >= 0) {                             // off level first, then make it an output
    gpio_set_level((gpio_num_t)tPin, tInv ? 1 : 0);
    pinMode(tPin, OUTPUT);
    testerWrite(false);
  }
  wireBegin();                                 // already up from driversOffNow()
  for (uint8_t b = 0; b < MAX_BOARDS; b++) { bState[b] = B_MISSING; bErr[b] = 0; }
  for (int i = 0; i < MAX_OUT; i++) { onFlag[i] = false; outOn[i] = 0; heat[i] = 0; strikes[i] = 0; refusedAt[i] = 0; }
  scanBoards(true);
  allOff();
  pinMode(BOOT_BTN, INPUT_PULLUP);
  btnPin = cfg.btnPin;
  if (btnPin >= 0) pinMode(btnPin, INPUT_PULLUP);
  // 24 V sense (boot-only pin), never another role's pin
  pwrPinNow = -1;
  pwrState = -1;
  if (cfg.pwrPin >= 0) {
    if (pinFree(cfg.pwrPin)) {
      pinMode(cfg.pwrPin, INPUT);               // 100k/15k divider from 24 V: ~3.1 V with the supply on
      pwrPinNow = cfg.pwrPin;
      pwrRaw = digitalRead(pwrPinNow) == HIGH;
      pwrChanged = millis();
      pwrState = pwrRaw ? 1 : 0;
    } else {
      evlog("power sense pin %d not allowed or in use, off", cfg.pwrPin);
    }
  }
  if (curSlot < 0 || curSlot >= SEQ_SLOTS) curSlot = 0;
  recSlot = -1;
  recState = 0;
  recNotes = 0;
  stopDemo();
  stopSeq();
  stopShow();
  muteEdge = muted || updating;
  lastLeak = micros();
  char list[40] = "";
  int found = 0;
  for (uint8_t b = 0; b < MAX_BOARDS; b++) {
    if (bState[b] != B_OK) continue;
    size_t l = strlen(list);
    snprintf(list + l, sizeof(list) - l, " %02X", (unsigned)(BOARD_BASE + b));
    found++;
  }
  evlog("boot %s: %d driver(s)%s, port %c", FW_VERSION, found, found ? list : "", portBNow ? 'B' : 'A');
  if (pwrState == 0) evlog("no 24 V: plug in the power supply");
  bootMs = millis();
}

// 24 V sense: HIGH = power, 100 ms debounce. Losing it drops the queue (nothing waits for the supply).
static void servicePower(uint32_t ms) {
  if (pwrPinNow < 0) return;
  bool hi = digitalRead(pwrPinNow) == HIGH;
  if (hi != pwrRaw) { pwrRaw = hi; pwrChanged = ms; }
  int want = pwrRaw ? 1 : 0;
  if (want == pwrState || ms - pwrChanged < 100) return;
  pwrState = want;
  if (want) evlog("24 V back");
  else { evlog("no 24 V: plug in the power supply"); dropQueue("no 24 V"); }
}

void coreLoop() {
  uint32_t now = micros();

  // 1. watchdog, then panic requests from core 0
  if (lastPass && now - lastPass > WATCHDOG_US) {
    allOff();
    bump(nWatchdog);
    evlog("watchdog: pass %lu ms late, all off", (unsigned long)((now - lastPass) / 1000));
    dropQueue("watchdog");
  }
  lastPass = now;
  // the flash-write hold, read once: while it is in force this pass starts no strike and no tester tap
  uint32_t hw = holdWord;
  bool hold = (hw & 0xFF) != 0;
  uint8_t req;
  const char* src;
  portENTER_CRITICAL(&panicMux);
  req = panicReq;
  src = panicSrc;
  panicReq = 0;
  portEXIT_CRITICAL(&panicMux);
  if (req) doPanic(req & 2, src);

  // 1b. a driver latch that couldn't be zeroed: retry its zeros, and stay muted until they land
  serviceStuck(now);
  if (stuckNew) { stuckNew = false; doPanic(true, "coil may be stuck"); }
  else if (stuckMask && !muted) { muted = true; evlog("muted: a coil may be stuck on, cut 24 V"); }

  // 2. tester off time
  testerService(now);

  // 4. inputs
  uint32_t ms = millis();
  if (btnPin >= 0) btnUpdate(btnPanel, digitalRead(btnPin) == LOW, ms);
  btnUpdate(btnBoot, digitalRead(BOOT_BTN) == LOW, ms);
  serviceTriggers(micros());
  servicePower(ms);

  // 5. messages
  Msg m;
  for (int n = 0; n < 32 && netToChimes && xQueueReceive(netToChimes, &m, 0) == pdTRUE; n++) handleMsg(m);

  // 6, 7. demo, sequencer
  now = micros();
  serviceDemo(now);
  serviceShow(now);
  serviceSeq(now);
  serviceRec(now);

  // 8. mute / update edge
  bool mNow = muted || updating;
  if (mNow != muteEdge) {
    muteEdge = mNow;
    if (mNow) {
      allOff();
      clearQueue();
      stopDemo();
      stopSeq();
      stopShow();
      recDone(false);
      calAbort = true;
      evlog(updating ? "updating: all off, muted" : "muted: all off");
    } else {
      evlog("unmuted");
    }
  }

  // 9, 10, 11. heat leak and off times, the queue, then the driver writes
  now = micros();
  testerService(now);
  serviceOff(now);
  if (!muted && !updating && !hold) serviceQueue(now);   // under a hold, strikes wait (stale ones dropped later)
  flushOut();
  if (stuckNew) { stuckNew = false; doPanic(true, "coil may be stuck"); }   // flushOut just found one

  // 12. publish what is on (recounted from the flags)
  int c = 0, ma = 0;
  for (int i = 0; i < MAX_OUT; i++) {
    uint8_t o = onFlag[i] ? 1 : 0;
    if (o) { c++; ma += onMaOf[i]; }
    if (outOn[i] != o) outOn[i] = o;
  }
  onCount = c;
  onMa = ma;
  coilsOn = (uint8_t)c;
  maOn = ma;

  // 12b. ack the hold: this whole pass ran under it (nothing started), no coil or tester is on, and every OK
  // board has its zeros written. Core 0 may now write flash.
  if (hold && c == 0 && !tOn && !stuckMask) {   // never while a latch may still be stuck on
    bool sent = true;
    for (uint8_t b = 0; b < MAX_BOARDS; b++) if (bState[b] == B_OK && olat[b] != olatSent[b]) sent = false;
    if (sent) holdAck = hw >> 8;
  }

  // 12c. every 2 s, while no coil is on: a board that lost its own power and came back still ACKs, but its
  // MCP23017 reset to all inputs, so every strike after that is silent. Read the output port's IODIR back; if it
  // isn't all outputs the board was reset: set it up again (boardInit writes the zeros first). 2026-12-18.
  static uint32_t lastCheck = 0;
  if (ms - lastCheck >= 2000 && onCount == 0 && !tOn && !stuckMask) {
    lastCheck = ms;
    for (uint8_t b = 0; b < MAX_BOARDS; b++) {
      if (bState[b] != B_OK) continue;
      uint8_t dir = 0;
      if (!regRead(b, portBNow ? R_IODIRB : R_IODIRA, dir)) { boardFault(b, "check"); continue; }
      if (dir == 0x00) continue;                 // the output port: every pin an output (power-on reset = 0xFF)
      evlog("driver 0x%02X was reset (lost power?): set up again", (unsigned)(BOARD_BASE + b));
      if (!boardInit(b)) boardFault(b, "set up again");
      else if (b == 0) trigInit();
    }
    lastPass = micros();
  }

  // 13. every 3 s, while nothing is on or queued, look again for drivers that aren't OK
  static uint32_t lastAuto = 0;
  if (ms - lastAuto >= 3000) {
    lastAuto = ms;
    bool any = false;
    for (uint8_t b = 0; b < MAX_BOARDS; b++) if (bState[b] != B_OK) any = true;
    if (any && onCount == 0 && qCount == 0 && !tOn) {
      scanBoards(false);
      lastPass = micros();
    }
  }
}
