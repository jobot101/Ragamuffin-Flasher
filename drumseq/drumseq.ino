// drumseq - phone-controlled MIDI drum sequencer, ESP32-S3 (N16R8)
//
//   phone UI:  http://drumseq.local  (on ClarkShop)  or hotspot "Raga-drumseq" / ragamuffin -> http://192.168.4.1
//   MIDI out:  USB MIDI on the S3's native USB port ("DrumSeq"), and
//              DIN/TRS MIDI on GPIO17 (31250 baud) -> 10R to DIN pin 5, 3V3 -> 33R to DIN pin 4, GND -> pin 2
//   reflash:   Arduino network port "drumseq" or http://drumseq.local/update  (ragamuffin_ota.h)
//
// 8 tracks x 16 steps x 8 patterns. GM drum notes, channel 10 by default.
// Solenoids: track row N fires channel N-1 on the Adafruit 8-ch solenoid driver (MCP23017 @0x20, I2C GPIO8/9).
// Timing runs on the board (esp_timer, 96 PPQN). The phone only edits and displays,
// so WiFi lag never moves the beat. Optional MIDI clock out (24 PPQN + start/stop).
//
// Build: ESP32S3 Dev Module, Flash 16MB, PSRAM OPI, Partition "16M Flash (3MB APP/9.9MB FATFS)",
//        USB Mode "USB-OTG (TinyUSB)", USB CDC On Boot "Disabled"  (Serial = UART0 = CH343 COM port)

#include <Wire.h>
#include <Preferences.h>
#include "USB.h"
#include "USBMIDI.h"
#include "esp_timer.h"
#include "ragamuffin_ota.h"
#include "page.h"
#include <DNSServer.h>

// ---- hotel mode (captive portal): joining the hotspot pops the drum page up ----
static DNSServer dns;
static bool captive = false;

static void toPortal() {                          // any OS "is there internet?" probe -> our page
  ragaWeb.sendHeader("Location", "http://192.168.4.1/", true);
  ragaWeb.sendHeader("Cache-Control", "no-store");
  ragaWeb.send(302, "text/plain", "");
}
static void startCaptive() {
  if (!(WiFi.getMode() & WIFI_AP)) return;        // only on our own hotspot
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  captive = dns.start(53, "*", WiFi.softAPIP());  // every hostname resolves to the board
  // Android, iOS/macOS, Windows, Firefox, Samsung connectivity checks
  for (const char *p : {"/generate_204", "/gen_204", "/hotspot-detect.html", "/library/test/success.html",
                        "/connecttest.txt", "/ncsi.txt", "/redirect", "/canonical.html", "/success.txt",
                        "/fwlink", "/mobile/status.php", "/kindle-wifi/wifistub.html"})
    ragaWeb.on(p, toPortal);
  ragaWeb.onNotFound(toPortal);
  Serial.printf("hotel mode: %s (join the hotspot, the drum page pops up)\n", captive ? "on" : "DNS FAILED");
}

#define HOSTNAME     "drumseq"
#define MIDI_TX_PIN  17
#define MIDI_RX_PIN  18          // reserved for a future MIDI in
#define SERVO_SDA    8           // I2C: Adafruit solenoid driver (0x20) and/or hexapod PCA9685 board
#define SERVO_SCL    9

#define TRACKS 8
#define STEPS  16
#define PATS   8
#define PPQN   96
#define TPS    (PPQN / 4)        // internal ticks per 16th step
#define SONG_MAGIC 0xD8

struct Song {
  uint8_t  magic;
  uint8_t  swing;                // 50..75 %
  uint16_t bpm;                  // 40..300
  uint8_t  chan;                 // 1..16
  uint8_t  clockOut;             // send MIDI clock + start/stop
  uint8_t  len[PATS];            // 1..16 steps
  uint8_t  note[TRACKS];
  uint8_t  mute[TRACKS];
  uint8_t  st[PATS][TRACKS][STEPS];   // 0 off, 1 soft, 2 on, 3 accent
  int8_t   sol[TRACKS];          // solenoid channel 0..31 on the PCA9685 board, -1 = none
  uint8_t  solMs;                // strike length for a normal hit, ms
};
static Song song;
static const uint8_t VEL[4] = {0, 60, 100, 127};
static const uint8_t DEF_NOTE[TRACKS] = {36, 38, 39, 42, 46, 45, 50, 49};

USBMIDI usbMidi;                 // name comes from USB.productName("DrumSeq") (core 3.2 has no name ctor)
static SemaphoreHandle_t midiLock;
static esp_timer_handle_t seqTimer;

// ---- shared state (read by web, written by sequencer) ----
static volatile bool     playing = false, startReq = false, stopReq = false, recArm = false;
static volatile uint8_t  curPat = 0, nextPat = 0;
static volatile uint8_t  stepIdx = 0;        // position of the step that fired last
static volatile uint32_t nstep = 0;          // global count of that step since play
static volatile int64_t  stepAtUs = 0;       // when it fired
static volatile uint32_t version = 1, savedVersion = 1;

// ---- sequencer-private ----
static uint32_t tick = 0, playN = 0;
static uint8_t  stepPos = 0;
static int64_t  nextTickNs = 0;
static int64_t  offAt[TRACKS];
static uint8_t  offNote[TRACKS];
static uint32_t skipN[TRACKS];

// ================= solenoids =================
// Primary: Adafruit I2C 8-channel solenoid driver (MCP23017 @ 0x20, MOSFETs + flyback diodes on GPA0-7)
//          -> channels 0-7. Solenoid power goes into that board's own terminal.
// Fallback: PCA9685s on the old hexapod servo board (0x41 = ch 0-15, 0x40 = ch 16-31), logic outputs only.
// A hit = output ON for a short pulse, then OFF.
#define MCP_ADDR 0x20
#define PCA_A 0x41
#define PCA_B 0x40
#define SOL_MAX_MS 100            // hard cap on any pulse, so a coil can't be left on
#define SOL_ALLOFF -1
#define SOL_REPORT -2
#define HAS_PCA_A 1
#define HAS_PCA_B 2
#define HAS_MCP   4
struct SolEv { int8_t ch; uint8_t ms; uint8_t verify; };
static QueueHandle_t solQ;
static volatile uint8_t pcaMask = 0;          // HAS_* bits: which driver boards answered
static volatile uint32_t solHits = 0, solFails = 0;
static uint8_t mcpOlat = 0;                   // shadow of OLATA
static const uint8_t SOLV[4] = {0, 6, 10, 14}; // pulse length x/10 per velocity (soft/normal/accent)

static bool i2cPresent(uint8_t a) { Wire.beginTransmission(a); return Wire.endTransmission() == 0; }
static bool regW(uint8_t a, uint8_t r, uint8_t v) { Wire.beginTransmission(a); Wire.write(r); Wire.write(v); return Wire.endTransmission() == 0; }
static int regR(uint8_t a, uint8_t r) {
  Wire.beginTransmission(a); Wire.write(r);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(a, (uint8_t)1) != 1) return -1;
  return Wire.read();
}
static void pcaInit(uint8_t a) {
  regW(a, 0x00, 0x10);            // MODE1 sleep
  regW(a, 0xFE, 121);             // 50 Hz
  regW(a, 0x00, 0x20);            // wake, auto-increment
  delay(1);
  regW(a, 0x01, 0x04);            // MODE2 totem-pole
  regW(a, 0xFD, 0x10);            // ALL_LED_OFF
}
static void mcpInit() {
  mcpOlat = 0;
  regW(MCP_ADDR, 0x14, 0x00);     // OLATA = 0 first, so nothing fires when the pins become outputs
  regW(MCP_ADDR, 0x00, 0x00);     // IODIRA = all outputs (solenoids). Port B left as inputs.
}
static void solProbe(bool report) {
  // MCP23017 solenoid board; also re-inits it after a power cycle (IODIRA back to 0xFF)
  bool ok = i2cPresent(MCP_ADDR);
  if (ok) {
    int dir = regR(MCP_ADDR, 0x00);
    if (!(pcaMask & HAS_MCP)) { mcpInit(); Serial.printf("solenoids: MCP23017 solenoid driver 0x%02X found (ch 0-7), all off\n", MCP_ADDR); }
    else if (dir != 0x00) { mcpInit(); Serial.println("solenoids: solenoid driver was reset -> re-initialized"); }
    else if (report) Serial.printf("solenoids: MCP23017 0x%02X ok, outputs 0x%02X\n", MCP_ADDR, regR(MCP_ADDR, 0x12));
  } else if (pcaMask & HAS_MCP) Serial.println("solenoids: solenoid driver 0x20 LOST");
  else if (report) Serial.println("solenoids: MCP23017 0x20 not found");
  pcaMask = ok ? (pcaMask | HAS_MCP) : (pcaMask & ~HAS_MCP);
  for (int i = 0; i < 2; i++) {   // PCA9685 servo boards
    uint8_t a = i ? PCA_B : PCA_A, bit = i ? HAS_PCA_B : HAS_PCA_A;
    bool p = i2cPresent(a);
    if (p && !(pcaMask & bit)) { pcaInit(a); Serial.printf("solenoids: PCA9685 0x%02X found (ch %d-%d), all off\n", a, i * 16, i * 16 + 15); }
    else if (!p && (pcaMask & bit)) Serial.printf("solenoids: PCA9685 0x%02X LOST\n", a);
    else if (report) Serial.printf("solenoids: PCA9685 0x%02X %s\n", a, p ? "ok" : "not found");
    pcaMask = p ? (pcaMask | bit) : (pcaMask & ~bit);
  }
}
static bool useMcp(int ch) { return ch < 8 && (pcaMask & HAS_MCP); }
static bool solSet(int ch, bool on) {
  if (useMcp(ch)) {
    mcpOlat = on ? (mcpOlat | (1 << ch)) : (mcpOlat & ~(1 << ch));
    return regW(MCP_ADDR, 0x14, mcpOlat);          // OLATA
  }
  int i = ch >= 16;
  if (!(pcaMask & (i ? HAS_PCA_B : HAS_PCA_A))) return false;
  Wire.beginTransmission(i ? PCA_B : PCA_A);
  Wire.write(0x06 + 4 * (ch % 16));
  Wire.write(0); Wire.write(on ? 0x10 : 0x00);      // LEDn_ON  (bit 4 = full on)
  Wire.write(0); Wire.write(on ? 0x00 : 0x10);      // LEDn_OFF (bit 4 = full off)
  return Wire.endTransmission() == 0;
}
static int solRead(int ch) {                         // actual output: 1 on, 0 off, -1 error
  if (useMcp(ch)) { int g = regR(MCP_ADDR, 0x12); return g < 0 ? -1 : (g >> ch) & 1; }   // GPIOA = real pin level
  uint8_t a = ch >= 16 ? PCA_B : PCA_A;
  Wire.beginTransmission(a); Wire.write(0x06 + 4 * (ch % 16));
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom(a, (uint8_t)4) != 4) return -1;
  uint8_t b[4]; for (int k = 0; k < 4; k++) b[k] = Wire.read();
  return ((b[1] & 0x10) && !(b[3] & 0x10)) ? 1 : 0;
}
static const char *solState(int r) { return r < 0 ? "READ FAILED" : r ? "ON (pin high)" : "off (pin low)"; }
static const char *solBoard(int ch) { return useMcp(ch) ? "solenoid driver" : "PCA9685"; }

static void solTask(void *) {                        // owns the I2C bus
  int64_t offAtS[32] = {0};
  uint32_t verifyOff = 0, lastProbe = 0;
  for (;;) {
    SolEv e;
    if (xQueueReceive(solQ, &e, 1)) {
      if (e.ch == SOL_ALLOFF) {
        for (int c = 0; c < 32; c++) if (offAtS[c]) { solSet(c, false); offAtS[c] = 0; }
      } else if (e.ch == SOL_REPORT) {
        // line levels: I2C idles HIGH. LOW = no pull-ups / board unpowered / shorted.
        Serial.printf("i2c: SDA(GPIO%d)=%s SCL(GPIO%d)=%s (idle should be HIGH)\n",
                      SERVO_SDA, gpio_get_level((gpio_num_t)SERVO_SDA) ? "HIGH" : "LOW",
                      SERVO_SCL, gpio_get_level((gpio_num_t)SERVO_SCL) ? "HIGH" : "LOW");
        for (int sw = 0; sw < 2; sw++) {
          if (sw) { Wire.end(); Wire.begin(SERVO_SCL, SERVO_SDA); Wire.setClock(100000); Wire.setTimeOut(20); }
          String f;
          for (uint8_t a = 1; a < 127; a++) if (i2cPresent(a)) { char b[8]; snprintf(b, sizeof b, " 0x%02X", a); f += b; }
          Serial.printf("i2c scan %s: %s\n", sw ? "SWAPPED (SDA=9,SCL=8)" : "normal (SDA=8,SCL=9)", f.length() ? f.c_str() : " nothing");
        }
        Wire.end(); Wire.begin(SERVO_SDA, SERVO_SCL); Wire.setClock(100000); Wire.setTimeOut(20);
        // read-only ID of expanders 0x20-0x27: plain 8-byte read, no register write (safe for PCF8574)
        for (uint8_t a = 0x20; a <= 0x27; a++) if (i2cPresent(a)) {
          int n = Wire.requestFrom(a, (uint8_t)8);
          Serial.printf("i2c 0x%02X raw read (%d):", a, n);
          while (Wire.available()) Serial.printf(" %02X", Wire.read());
          Serial.println("   (MCP23017: FF FF 00 00..., MCP23008: FF 00 00..., PCF8574: same byte repeated)");
        }
        solProbe(true);
        Serial.printf("solenoids: %lu pulses sent, %lu I2C failures\n", (unsigned long)solHits, (unsigned long)solFails);
      } else if (e.ch >= 0 && e.ch < 32) {
        bool ok = solSet(e.ch, true);
        if (ok) solHits++; else if (pcaMask) solFails++;
        offAtS[e.ch] = esp_timer_get_time() + (int64_t)(e.ms > SOL_MAX_MS ? SOL_MAX_MS : e.ms) * 1000;
        if (e.verify) {
          Serial.printf("sol ch %d (%s): %s, readback %s, %u ms\n", e.ch, solBoard(e.ch),
                        ok ? "write ok" : "WRITE FAILED (no driver board for this channel?)", ok ? solState(solRead(e.ch)) : "-", e.ms);
          verifyOff |= 1u << e.ch;
        }
      }
    }
    int64_t now = esp_timer_get_time();
    for (int c = 0; c < 32; c++) if (offAtS[c] && now >= offAtS[c]) {
      bool ok = solSet(c, false);
      if (!ok && pcaMask) solFails++;
      offAtS[c] = 0;
      if (verifyOff & (1u << c)) { verifyOff &= ~(1u << c); Serial.printf("sol ch %d: off, readback %s\n", c, solState(solRead(c))); }
    }
    if (millis() - lastProbe > 3000) { lastProbe = millis(); solProbe(false); }   // hot-plug + re-init after power loss
  }
}
static void solFire(int ch, int msx10, bool verify) {
  if (ch < 0 || ch > 31) return;
  int ms = song.solMs * msx10 / 10;
  SolEv e = {(int8_t)ch, (uint8_t)constrain(ms, 1, SOL_MAX_MS), (uint8_t)verify};
  xQueueSend(solQ, &e, 0);
}
static void solCmd(int8_t c) { SolEv e = {c, 0, 0}; xQueueSend(solQ, &e, 0); }

// ================= MIDI out (call with midiLock held) =================
static void midi3(uint8_t s, uint8_t a, uint8_t b) {
  midiEventPacket_t p = {(uint8_t)(s >> 4), s, a, b};   // cable 0, CIN = status nibble
  usbMidi.writePacket(&p);
  uint8_t buf[3] = {s, a, b};
  Serial1.write(buf, 3);
}
static void midiRT(uint8_t s) {
  midiEventPacket_t p = {0x0F, s, 0, 0};
  usbMidi.writePacket(&p);
  Serial1.write(s);
}
static uint8_t ch() { return (song.chan - 1) & 0x0F; }

static void noteOffNow(int tr) {
  if (offAt[tr]) { midi3(0x80 | ch(), offNote[tr], 0); offAt[tr] = 0; }
}
static void trigger(int tr, uint8_t v, int64_t now, bool verify = false) {   // v = 1 soft, 2 normal, 3 accent
  noteOffNow(tr);
  uint8_t n = song.note[tr] & 0x7F;
  midi3(0x90 | ch(), n, VEL[v & 3]);
  solFire(song.sol[tr], SOLV[v & 3], verify);
  int64_t gate = 15000000LL / song.bpm / 2;               // half a 16th...
  if (gate > 60000) gate = 60000;                          // ...max 60 ms
  offAt[tr] = now + gate;
  offNote[tr] = n;
}
static void allNotesOff() {
  for (int t = 0; t < TRACKS; t++) noteOffNow(t);
  midi3(0xB0 | ch(), 123, 0);
}

// ================= sequencer (esp_timer task) =================
static void fireStep(int64_t now) {
  uint8_t len = song.len[curPat];
  if (stepPos >= len) stepPos = 0;
  if (stepPos == 0 && nextPat != curPat) { curPat = nextPat; len = song.len[curPat]; }
  for (int t = 0; t < TRACKS; t++) {
    uint8_t v = song.st[curPat][t][stepPos];
    if (skipN[t] == playN) { skipN[t] = UINT32_MAX; continue; }   // already played live (rec)
    if (v && !song.mute[t]) trigger(t, v, now);
  }
  stepIdx = stepPos; nstep = playN; stepAtUs = now;
  stepPos = (stepPos + 1) % len;
  playN++;
}

static void seqTick(void *) {
  int64_t now = esp_timer_get_time();
  xSemaphoreTake(midiLock, portMAX_DELAY);

  for (int t = 0; t < TRACKS; t++)
    if (offAt[t] && now >= offAt[t]) noteOffNow(t);

  if (stopReq) {
    stopReq = false;
    if (playing) { playing = false; allNotesOff(); if (song.clockOut) midiRT(0xFC); }
  }
  if (startReq) {
    startReq = false;
    tick = 0; playN = 0; stepPos = 0; curPat = nextPat;
    for (int t = 0; t < TRACKS; t++) skipN[t] = UINT32_MAX;
    nextTickNs = now * 1000;
    if (song.clockOut) midiRT(0xFA);
    playing = true;
  }

  int64_t delayUs;
  if (playing) {
    if (song.clockOut && tick % (PPQN / 24) == 0) midiRT(0xF8);
    uint32_t inPair = tick % (2 * TPS);
    uint32_t swingTick = ((uint32_t)song.swing * 2 * TPS + 50) / 100;   // 24 = straight
    if (inPair == 0 || inPair == swingTick) fireStep(now);
    tick++;
    nextTickNs += 60000000000LL / ((int64_t)song.bpm * PPQN);
    if (nextTickNs < (now - 50000) * 1000) nextTickNs = now * 1000;     // fell behind (flash write): catch up
    delayUs = nextTickNs / 1000 - esp_timer_get_time();
  } else {
    delayUs = 1000;                                                     // idle: 1 ms for note-offs/start
  }
  xSemaphoreGive(midiLock);
  esp_timer_start_once(seqTimer, delayUs < 20 ? 20 : delayUs);
}

// live pad hit from the phone (web task)
static void liveHit(int tr, int v) {
  int64_t now = esp_timer_get_time();
  xSemaphoreTake(midiLock, portMAX_DELAY);
  trigger(tr, v, now);
  if (recArm && playing) {                     // quantize into the pattern
    int64_t stepUs = 15000000LL / song.bpm;
    uint8_t len = song.len[curPat];
    int s = stepIdx;
    if (now - stepAtUs > stepUs / 2) { s = (s + 1) % len; skipN[tr] = nstep + 1; }
    song.st[curPat][tr][s] = v;
    version++;
  }
  xSemaphoreGive(midiLock);
}

// ================= storage =================
static void defaultSong() {
  memset(&song, 0, sizeof song);
  song.magic = SONG_MAGIC; song.bpm = 110; song.swing = 54; song.chan = 10; song.clockOut = 0;
  for (int p = 0; p < PATS; p++) song.len[p] = 16;
  memcpy(song.note, DEF_NOTE, TRACKS);
  for (int t = 0; t < TRACKS; t++) song.sol[t] = t;      // row 1 -> ch 0 ... row 8 -> ch 7
  song.solMs = 25;
  auto set = [](int p, int t, const char *s) { for (int i = 0; i < STEPS && s[i]; i++) song.st[p][t][i] = s[i] - '0'; };
  // A: boom bap
  set(0, 0, "3000000020300000");
  set(0, 1, "0000300000003000");
  set(0, 3, "2020202020202010");
  set(0, 4, "0000000000000020");
  // B: four on the floor
  set(1, 0, "3000300030003000");
  set(1, 2, "0000300000003000");
  set(1, 3, "1010101010101010");
  set(1, 4, "0020002000200020");
  set(1, 7, "3000000000000000");
  // C: breakbeat fill
  set(2, 0, "3000002000302000");
  set(2, 1, "0000300100003010");
  set(2, 3, "2222222222222222");
  set(2, 5, "0000000000002020");
  set(2, 6, "0000000000000303");
}
static void loadSong() {
  Preferences pr; pr.begin("drumseq", true);
  size_t n = pr.getBytesLength("song");
  bool ok = n == sizeof song && pr.getBytes("song", &song, sizeof song) == sizeof song && song.magic == SONG_MAGIC;
  pr.end();
  if (!ok) defaultSong();
  Serial.printf("song: %s\n", ok ? "loaded from flash" : "defaults");
}
static bool saveSong() {
  Preferences pr; pr.begin("drumseq", false);
  bool ok = pr.putBytes("song", &song, sizeof song) == sizeof song;
  pr.end();
  if (ok) savedVersion = version;
  return ok;
}

// ================= web =================
static String posJson() {
  int64_t age = playing ? esp_timer_get_time() - stepAtUs : 0;
  char b[200];
  snprintf(b, sizeof b,
           "{\"v\":%lu,\"sv\":%lu,\"p\":%d,\"s\":%u,\"n\":%lu,\"a\":%lld,\"c\":%u,\"q\":%u,\"r\":%d,\"bpm\":%u,\"sw\":%u,\"k\":%u}",
           (unsigned long)version, (unsigned long)savedVersion, playing ? 1 : 0, stepIdx, (unsigned long)nstep,
           (long long)age, curPat, nextPat, recArm ? 1 : 0, song.bpm, song.swing, pcaMask);
  return b;
}
static String stateJson() {
  String j; j.reserve(1700);
  j += "{\"ch\":"; j += song.chan; j += ",\"ck\":"; j += song.clockOut;
  j += ",\"len\":["; for (int p = 0; p < PATS; p++) { if (p) j += ','; j += song.len[p]; }
  j += "],\"note\":["; for (int t = 0; t < TRACKS; t++) { if (t) j += ','; j += song.note[t]; }
  j += "],\"sol\":["; for (int t = 0; t < TRACKS; t++) { if (t) j += ','; j += song.sol[t]; }
  j += "],\"sms\":"; j += song.solMs;
  j += ",\"mute\":["; for (int t = 0; t < TRACKS; t++) { if (t) j += ','; j += song.mute[t]; }
  j += "],\"st\":[";
  for (int p = 0; p < PATS; p++) {
    if (p) j += ',';
    j += '"';
    for (int t = 0; t < TRACKS; t++) for (int s = 0; s < STEPS; s++) j += (char)('0' + song.st[p][t][s]);
    j += '"';
  }
  j += "],\"pos\":"; j += posJson(); j += '}';
  return j;
}

// requests come from the web server, or from the USB serial bridge ("@<id> /do?a=..")
static bool fromSerial = false;
static String serialQuery, serialReply;
static int serialCode = 200;
static String qarg(const char *k) {
  if (!fromSerial) return ragaWeb.arg(k);
  String q = "&" + serialQuery + "&", key = String("&") + k + "=";
  int i = q.indexOf(key);
  if (i < 0) return "";
  i += key.length();
  return q.substring(i, q.indexOf('&', i));
}
static void reply(int code, const String &body) {
  if (fromSerial) { serialCode = code; serialReply = body; }
  else ragaWeb.send(code, code == 200 ? "application/json" : "text/plain", body);
}
static int argi(const char *k, int def = -1) { String v = qarg(k); return v.length() ? v.toInt() : def; }

static void handleDo() {
  String a = qarg("a");
  int p = argi("p"), t = argi("t"), s = argi("s"), v = argi("v");
  bool pOk = p >= 0 && p < PATS, tOk = t >= 0 && t < TRACKS;
  bool edit = true;

  if      (a == "play")   { startReq = true; edit = false; }
  else if (a == "stop")   { stopReq = true; solCmd(SOL_ALLOFF); edit = false; }
  else if (a == "step" && pOk && tOk && s >= 0 && s < STEPS && v >= 0 && v <= 3) song.st[p][t][s] = v;
  else if (a == "bpm")    song.bpm = constrain(v, 40, 300);
  else if (a == "swing")  song.swing = constrain(v, 50, 75);
  else if (a == "chan")   { xSemaphoreTake(midiLock, portMAX_DELAY); allNotesOff(); song.chan = constrain(v, 1, 16); xSemaphoreGive(midiLock); }
  else if (a == "clock")  song.clockOut = v ? 1 : 0;
  else if (a == "len" && pOk) song.len[p] = constrain(v, 1, STEPS);
  else if (a == "note" && tOk) { xSemaphoreTake(midiLock, portMAX_DELAY); noteOffNow(t); song.note[t] = constrain(v, 0, 127); xSemaphoreGive(midiLock); }
  else if (a == "mute" && tOk) song.mute[t] = v ? 1 : 0;
  else if (a == "sol" && tOk) song.sol[t] = constrain(v, -1, 31);
  else if (a == "sms")    song.solMs = constrain(v, 2, SOL_MAX_MS);
  else if (a == "solmap") for (int k = 0; k < TRACKS; k++) song.sol[k] = k;   // row 1..8 -> ch 0..7
  else if (a == "pat" && pOk) { nextPat = p; if (!playing) curPat = p; edit = false; }
  else if (a == "hit" && tOk) { liveHit(t, v < 1 ? 2 : v); edit = false; }
  else if (a == "rec")    { recArm = v > 0; edit = false; }
  else if (a == "clear" && pOk) memset(song.st[p], 0, sizeof song.st[p]);
  else if (a == "copy" && pOk && v >= 0 && v < PATS) { memcpy(song.st[v], song.st[p], sizeof song.st[p]); song.len[v] = song.len[p]; }
  else if (a == "save")   { edit = false; Serial.printf("save: %s\n", saveSong() ? "ok" : "FAILED"); }
  else if (a == "panic")  { edit = false; xSemaphoreTake(midiLock, portMAX_DELAY); allNotesOff(); xSemaphoreGive(midiLock); }
  else { reply(400, "bad command"); return; }

  if (edit) version++;
  reply(200, posJson());
}

// ================= boot =================
static void otaStart() {                          // stop + silence before any reflash
  stopReq = true;
  delay(5);
  xSemaphoreTake(midiLock, portMAX_DELAY); allNotesOff(); xSemaphoreGive(midiLock);
  solCmd(SOL_ALLOFF);
  delay(5);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\ndrumseq - MIDI drum sequencer");
  loadSong();
  Wire.begin(SERVO_SDA, SERVO_SCL);
  Wire.setClock(100000);                          // 400 kHz locked this servo board's bus up
  Wire.setTimeOut(20);
  solProbe(true);                                 // all outputs off before anything else
  solQ = xQueueCreate(64, sizeof(SolEv));
  xTaskCreatePinnedToCore(solTask, "sol", 4096, nullptr, 15, nullptr, 1);
  for (int t = 0; t < TRACKS; t++) { offAt[t] = 0; skipN[t] = UINT32_MAX; }

  Serial1.setTxBufferSize(256);
  Serial1.begin(31250, SERIAL_8N1, MIDI_RX_PIN, MIDI_TX_PIN);
  USB.manufacturerName("Ragamuffin");
  USB.productName("DrumSeq");
  usbMidi.begin();
  USB.begin();
  Serial.printf("midi: USB (native port) + UART TX GPIO%d, channel %u\n", MIDI_TX_PIN, song.chan);

  midiLock = xSemaphoreCreateMutex();
  esp_timer_create_args_t ta = {};
  ta.callback = seqTick; ta.name = "seq"; ta.dispatch_method = ESP_TIMER_TASK;
  esp_timer_create(&ta, &seqTimer);
  esp_timer_start_once(seqTimer, 1000);

  ragaOtaStartHook = otaStart;
  ragaOtaBegin(HOSTNAME);
  ragaWeb.on("/", []() { ragaWeb.send(200, "text/html", PAGE); });
  ragaWeb.on("/state", []() { ragaWeb.sendHeader("Cache-Control", "no-store"); ragaWeb.send(200, "application/json", stateJson()); });
  ragaWeb.on("/pos", []() { ragaWeb.sendHeader("Cache-Control", "no-store"); ragaWeb.send(200, "application/json", posJson()); });
  ragaWeb.on("/do", handleDo);
  startCaptive();
  Serial.printf("ready. heap %u, psram %u\n", ESP.getFreeHeap(), ESP.getFreePsram());
  Serial.println("serial cmds: play | stop | bpm <n> | pat <0-7> | save | status | scan | sol <ch> [ms] | wifi <ssid> <pass>");
}

static void serialCmd(String l) {
  l.trim();
  if (l.startsWith("@")) {                        // USB bridge: "@<id> /pos" | "@<id> /state" | "@<id> /do?a=.."
    int sp = l.indexOf(' ');
    String id = l.substring(1, sp), path = l.substring(sp + 1), q;
    int qi = path.indexOf('?');
    if (qi >= 0) { q = path.substring(qi + 1); path = path.substring(0, qi); }
    String body;
    if (path == "/pos") body = posJson();
    else if (path == "/state") body = stateJson();
    else if (path == "/do") { fromSerial = true; serialQuery = q; handleDo(); fromSerial = false; body = serialCode == 200 ? serialReply : "{}"; }
    else body = "{}";
    Serial.print("@" + id + " " + body + "\n");
    return;
  }
  if (l == "play") startReq = true;
  else if (l == "stop") stopReq = true;
  else if (l.startsWith("bpm ")) { song.bpm = constrain(l.substring(4).toInt(), 40, 300); version++; }
  else if (l.startsWith("pat ")) { int p = constrain(l.substring(4).toInt(), 0, PATS - 1); nextPat = p; if (!playing) curPat = p; }
  else if (l == "save") Serial.printf("save: %s\n", saveSong() ? "ok" : "FAILED");
  else if (l.startsWith("wifi ")) {               // wifi <ssid> <password>  -> saved on the board, reboot
    int sp = l.indexOf(' ', 5);
    Preferences pr; pr.begin("raga", false);
    pr.putString("ssid", sp > 0 ? l.substring(5, sp) : l.substring(5));
    pr.putString("pass", sp > 0 ? l.substring(sp + 1) : "");
    pr.end();
    Serial.println("wifi saved, rebooting"); delay(300); ESP.restart();
  }
  else if (l == "scan") { solCmd(SOL_REPORT); return; }
  else if (l == "voices") {                       // fire voice 1..8 through the real trigger path, with pin readback
    for (int t = 0; t < TRACKS; t++) {
      Serial.printf("voice %d (note %u%s) -> solenoid ch %d\n", t + 1, song.note[t], song.mute[t] ? ", MUTED in sequencer" : "", song.sol[t]);
      xSemaphoreTake(midiLock, portMAX_DELAY); trigger(t, 2, esp_timer_get_time(), true); xSemaphoreGive(midiLock);
      delay(300);
    }
    return;
  }
  else if (l == "solmap") { for (int k = 0; k < TRACKS; k++) song.sol[k] = k; version++; Serial.println("solenoid map: row 1..8 -> ch 0..7 (save to keep)"); return; }
  else if (l.startsWith("sol ")) {                // sol <ch> [ms]  -> one pulse with register readback
    int c = -1, ms = song.solMs;
    sscanf(l.c_str() + 4, "%d %d", &c, &ms);
    if (c < 0 || c > 31) { Serial.println("sol <0-31> [ms]"); return; }
    SolEv e = {(int8_t)c, (uint8_t)constrain(ms, 1, SOL_MAX_MS), 1};
    xQueueSend(solQ, &e, 0);
    return;
  }
  else if (l == "status") {}
  else if (l.length()) { Serial.printf("? %s\n", l.c_str()); return; }
  else return;
  Serial.printf("%s  hotspot %s  wifi %s\n", posJson().c_str(), WiFi.softAPIP().toString().c_str(),
                WiFi.isConnected() ? WiFi.localIP().toString().c_str() : "not connected");
}

void loop() {
  ragaOtaLoop();
  if (captive) dns.processNextRequest();
  if (Serial.available()) serialCmd(Serial.readStringUntil('\n'));
  delay(1);
}
