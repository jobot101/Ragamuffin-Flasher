// Legacy Companion for Waveshare ESP32-S3-Touch-AMOLED-1.8 V1 (SH8601 / FT3168)
// Display driver: GFX Library for Arduino 1.6.4 subset, in src/gfx. Core: esp32 by Espressif 3.3.x
// Board: ESP32S3 Dev Module, 16MB flash, 16M Flash (3MB APP/9.9MB FATFS), OPI PSRAM, USB CDC On Boot enabled
#include <Arduino.h>
#include <Wire.h>
#include "src/gfx/databus/Arduino_ESP32QSPI.h"
#include "src/gfx/display/Arduino_SH8601.h"
#include <Preferences.h>
#include <SD_MMC.h>
#include <ESP_I2S.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <Update.h>
#include <esp_sleep.h>
#include <esp_sntp.h>
#include <driver/gpio.h>
#include <sys/time.h>
#include <math.h>
#include "ui.h"
#include "es8311.h"
#if __has_include("version.h")
#include "version.h"
#endif
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

// Pins from Waveshare's V1 board definition
#define PIN_SDA 15
#define PIN_SCL 14
#define PIN_TP_INT 21
#define PIN_PA 46
#define PIN_BOOT 0
#define A_TOUCH 0x38
#define A_EXP 0x20
#define A_PMU 0x34
#define A_RTC 0x51
#define A_IMU 0x6B
#define RATE 16000
#define SLEEP_AFTER 10000UL
#define WIFI_WINDOW 600000UL   // WiFi turns itself off after 10 minutes

Arduino_DataBus *bus = new Arduino_ESP32QSPI(12, 11, 4, 5, 6, 7);
Arduino_SH8601 *gfx = new Arduino_SH8601(bus, GFX_NOT_DEFINED, 0, SW, SH);
Preferences prefs;
I2SClass i2s;
WebServer web(80);
static uint16_t *frame;
static char pin[9];
static bool timeOk, sdOk, audioOk;
static uint32_t lastUse;

// ---------- I2C helpers ----------
static bool wr(uint8_t a, uint8_t r, uint8_t v) { Wire.beginTransmission(a); Wire.write(r); Wire.write(v); return Wire.endTransmission() == 0; }
static bool rd(uint8_t a, uint8_t r, uint8_t *b, uint8_t n) {
  Wire.beginTransmission(a); Wire.write(r); if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(a, n) != n) return false;
  for (uint8_t i = 0; i < n; i++) b[i] = Wire.read();
  return true;
}

// ---------- clock chip (stores UTC) ----------
static uint8_t bcd(int v) { return (uint8_t)((v / 10 << 4) | (v % 10)); }
static int dec(uint8_t v) { return (v >> 4) * 10 + (v & 15); }
static int64_t toEpoch(int y, int m, int d, int H, int M, int S) {
  y -= m <= 2; int64_t era = y / 400; int yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  return (era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468) * 86400 + H * 3600 + M * 60 + S;
}
static void setSys(int64_t t) { struct timeval tv = {(time_t)t, 0}; settimeofday(&tv, NULL); timeOk = true; }
static void rtcRead() {
  uint8_t b[7]; if (!rd(A_RTC, 0x04, b, 7) || (b[0] & 0x80)) return;
  int y = 2000 + dec(b[6]); if (y < 2026) return;
  setSys(toEpoch(y, dec(b[5] & 0x1F), dec(b[3] & 0x3F), dec(b[2] & 0x3F), dec(b[1] & 0x7F), dec(b[0] & 0x7F)));
}
static void rtcWrite() {
  time_t t = time(NULL); struct tm g; gmtime_r(&t, &g);
  uint8_t v[7] = {bcd(g.tm_sec), bcd(g.tm_min), bcd(g.tm_hour), bcd(g.tm_mday), (uint8_t)g.tm_wday, bcd(g.tm_mon + 1), bcd(g.tm_year % 100)};
  Wire.beginTransmission(A_RTC); Wire.write(0x04); Wire.write(v, 7); Wire.endTransmission();
}
bool halTimeValid() { return timeOk; }

// ---------- power and motion ----------
static bool onUsb() { uint8_t s; return rd(A_PMU, 0x00, &s, 1) ? (s & 0x20) : true; }
int halBattery(bool *usb) {
  static uint32_t at; static int pct = -1; static bool u = true;
  if (!at || millis() - at > 5000) { at = millis() | 1; uint8_t s = 0, p = 0; if (rd(A_PMU, 0x00, &s, 1)) { u = s & 0x20; pct = (s & 0x08) && rd(A_PMU, 0xA4, &p, 1) && p <= 100 ? p : -1; } }
  *usb = u; return pct;
}
static bool pickedUp() {   // direction changed since it was put down, and it is now being held steady
  static float ref[3], prev[3]; static bool init;
  uint8_t b[6]; if (!rd(A_IMU, 0x35, b, 6)) return false;
  float v[3], d = 0, dot = 0, nv = 0, nr = 0;
  for (int i = 0; i < 3; i++) { v[i] = (int16_t)(b[2 * i] | b[2 * i + 1] << 8) / 8192.0f; if (!init) ref[i] = prev[i] = v[i]; d += fabsf(v[i] - prev[i]); prev[i] = v[i]; dot += v[i] * ref[i]; nv += v[i] * v[i]; nr += ref[i] * ref[i]; }
  init = true; float c = dot / (sqrtf(nv * nr) + 1e-6f);
  if (d > 0.2f) return false;                       // still moving
  bool hit = c < 0.82f;                             // turned more than about 35 degrees
  for (int i = 0; i < 3; i++) ref[i] = hit ? v[i] : ref[i] * 0.9f + v[i] * 0.1f;
  return hit;
}
static bool readTouch(int &x, int &y) {
  uint8_t b[5]; if (!rd(A_TOUCH, 0x02, b, 5) || !(b[0] & 0x0F) || (b[0] & 0x0F) > 5) return false;
  x = (b[1] & 0x0F) << 8 | b[2]; y = (b[3] & 0x0F) << 8 | b[4]; return true;
}

// ---------- storage ----------
void halSave() { prefs.putBytes("cfg", &cfg, sizeof cfg); }
bool halSdReady() { return sdOk; }
static String memoPath(const char *f) { return String("/memos/") + f; }
int halMemoList(Memo *o, int max) {
  int n = 0; File d = SD_MMC.open("/memos"); if (!d) return 0;
  for (File f = d.openNextFile(); f; f = d.openNextFile()) {
    const char *nm = f.name(); const char *s = strrchr(nm, '/'); if (s) nm = s + 1;
    if (strlen(nm) != 19 || strcmp(nm + 15, ".wav")) continue;
    Memo m; strlcpy(m.file, nm, sizeof m.file); m.secs = f.size() > 44 ? (f.size() - 44) / (RATE * 2) : 0;
    int i = n < max ? n++ : (strcmp(m.file, o[max - 1].file) > 0 ? max - 1 : -1); if (i < 0) continue;
    for (; i > 0 && strcmp(m.file, o[i - 1].file) > 0; i--) o[i] = o[i - 1];
    o[i] = m;
  }
  return n;
}
void halMemoDelete(const char *f) { SD_MMC.remove(memoPath(f)); }

// ---------- audio (own task) ----------
enum { A_IDLE, A_CHIME, A_REC, A_PLAY };
static volatile int aMode = A_IDLE; static volatile bool aStop; static volatile int aKind; static char aFile[24];
static void tone(float f, int ms, float vol) {
  static int16_t b[256]; int total = RATE * ms / 1000, n = 0;
  while (n < total && !aStop) { int k = 0; for (; k < 128; k++, n++) { float e = n < 80 ? n / 80.0f : expf(-4.0f * n / total); int16_t s = n < total ? (int16_t)(sinf(6.2831853f * f * n / RATE) * e * vol * 30000) : 0; b[2 * k] = b[2 * k + 1] = s; } i2s.write((uint8_t *)b, sizeof b); }
}
static void quiet(int ms) { static int16_t z[256]; for (int n = RATE * ms / 1000; n > 0; n -= 128) i2s.write((uint8_t *)z, sizeof z); }
static void wavHead(uint8_t *h, uint32_t n) {
  auto p4 = [&](int o, uint32_t v) { for (int i = 0; i < 4; i++) h[o + i] = v >> (8 * i); };
  memcpy(h, "RIFF", 4); p4(4, n + 36); memcpy(h + 8, "WAVEfmt ", 8); p4(16, 16); h[20] = 1; h[21] = 0; h[22] = 1; h[23] = 0;
  p4(24, RATE); p4(28, RATE * 2); h[32] = 2; h[33] = 0; h[34] = 16; h[35] = 0; memcpy(h + 36, "data", 4); p4(40, n);
}
static void audioTask(void *) {
  static int16_t st[1024], mo[512];
  for (;;) {
    int m = aMode;
    if (m == A_IDLE) { delay(10); continue; }
    if (m == A_REC) {
      File f = SD_MMC.open(memoPath(aFile), FILE_WRITE); uint8_t h[44]; wavHead(h, 0); uint32_t n = 0;
      if (f) {
        f.write(h, 44); for (int i = 0; i < 4; i++) i2s.readBytes((char *)st, sizeof st);  // drop stale audio
        while (!aStop) { size_t g = i2s.readBytes((char *)st, sizeof st) / 4; for (size_t i = 0; i < g; i++) mo[i] = st[2 * i]; if (g && f.write((uint8_t *)mo, g * 2) != g * 2) break; n += g * 2; }
        wavHead(h, n); f.seek(0); f.write(h, 44); f.close();
        if (n < RATE) SD_MMC.remove(memoPath(aFile));   // under half a second: a slip, not a memo
      }
    } else {
      digitalWrite(PIN_PA, HIGH); quiet(20);
      if (m == A_CHIME) {
        if (aKind == 0) tone(1320, 45, 0.25f);
        else if (aKind == 1) tone(660, 700, 0.5f);
        else { tone(523, 260, 0.8f); tone(659, 260, 0.8f); tone(784, 700, 0.8f); }
      } else {
        File f = SD_MMC.open(memoPath(aFile)); if (f) { f.seek(44); int g; while (!aStop && (g = f.read((uint8_t *)mo, sizeof mo)) > 0) { for (int i = 0; i < g / 2; i++) st[2 * i] = st[2 * i + 1] = mo[i]; i2s.write((uint8_t *)st, g * 2); } f.close(); }
      }
      quiet(80); digitalWrite(PIN_PA, LOW);
    }
    aStop = false; aMode = A_IDLE;
  }
}
static void aWait() { if (aMode != A_IDLE) { aStop = true; for (int i = 0; i < 300 && aMode != A_IDLE; i++) delay(5); } }
void halChime(int k) { if (!audioOk || aMode == A_REC || aMode == A_PLAY || (k == 0 && aMode != A_IDLE)) return; aWait(); aKind = k; aStop = false; aMode = A_CHIME; }
bool halRecStart() {
  if (!audioOk || !sdOk) return false; aWait(); if (aMode != A_IDLE) return false;
  time_t t = time(NULL); struct tm l; localtime_r(&t, &l); strftime(aFile, sizeof aFile, "%Y%m%d-%H%M%S.wav", &l);
  aStop = false; aMode = A_REC; return true;
}
void halRecStop() { if (aMode == A_REC) aWait(); }
bool halRecording() { return aMode == A_REC; }
void halPlay(const char *f) { if (!audioOk) return; aWait(); strlcpy(aFile, f, sizeof aFile); aStop = false; aMode = A_PLAY; }
void halPlayStop() { if (aMode == A_PLAY) aWait(); }
bool halPlaying() { return aMode == A_PLAY; }
static bool i2sOn() { i2s.setPins(9, 45, 8, 10, 16); return i2s.begin(I2S_MODE_STD, RATE, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO, I2S_STD_SLOT_BOTH); }
static bool codecOn() {
  es8311_handle_t h = es8311_create(0, ES8311_ADDRRES_0); if (!h) return false;
  const es8311_clock_config_t c = {.mclk_inverted = false, .sclk_inverted = false, .mclk_from_mclk_pin = true, .mclk_frequency = RATE * 256, .sample_frequency = RATE};
  return es8311_init(h, &c, ES8311_RESOLUTION_16, ES8311_RESOLUTION_16) == ESP_OK && es8311_microphone_config(h, false) == ESP_OK
      && es8311_voice_volume_set(h, 85, NULL) == ESP_OK && es8311_microphone_gain_set(h, ES8311_MIC_GAIN_18DB) == ESP_OK;
}

// ---------- WiFi, setup page and updates (own task) ----------
static volatile bool netWant, netOn, netAp, updating, netRestart; static volatile int updPct; static volatile uint32_t netAt; static char netName[34];
void halWifi(bool on) { netWant = on; netAt = millis(); }
void halWifiText(bool *on, char *a, char *b, int n) {
  *on = netWant;
  if (!netWant) { snprintf(a, n, "Off to save battery"); snprintf(b, n, "Turn on to set up or update"); }
  else if (!netOn) { snprintf(a, n, "Connecting..."); b[0] = 0; }
  else if (netAp) { snprintf(a, n, "Join Legacy-Companion"); snprintf(b, n, "Password %s", pin); }
  else { snprintf(a, n, "%.16s %s", netName, WiFi.localIP().toString().c_str()); snprintf(b, n, "legacy / PIN %s", pin); }
}
static bool auth() { if (web.authenticate("legacy", pin)) return true; web.requestAuthentication(); return false; }
static String esc(const char *s) { String o; for (; *s; s++) switch (*s) { case '<': o += "&lt;"; break; case '&': o += "&amp;"; break; case '"': o += "&quot;"; break; default: o += *s; } return o; }
static void page() {
  if (!auth()) return;
  String h = F("<!doctype html><meta charset=utf-8><meta name=viewport content='width=device-width'><title>Legacy Companion</title><style>body{font:17px 'DM Sans',sans-serif;background:#fcf9f1;color:#1b2b24;max-width:30em;margin:auto;padding:1em}h1,h2{font-family:'Cormorant Garamond',Georgia,serif;color:#174c38}h2{border-top:3px solid #baa123;padding-top:.5em}input{font:inherit;padding:.5em;margin:.2em 0;width:100%;box-sizing:border-box;border:1px solid #174c38;border-radius:6px}button{font:inherit;background:#174c38;color:#fff;border:0;border-radius:6px;padding:.7em 1.2em;margin:.4em 0}.r{display:flex;gap:.5em}</style><h1>Legacy Companion</h1><h2>Time</h2><button onclick=\"fetch('/time?t='+Math.floor(Date.now()/1000),{method:'POST'}).then(r=>this.textContent=r.ok?'Time set':'Try again')\">Set from this phone</button><h2>WiFi</h2><form method=post action=/wifi><input name=s maxlength=32 required placeholder='Network name' value=ClarkShop><input name=p type=password maxlength=63 placeholder=Password><button>Save network</button></form><h2>Timers and tally</h2><form method=post action=/names>");
  for (int i = 0; i < 4; i++) h += "<div class=r><input name=m" + String(i) + " type=number min=1 max=240 aria-label='Minutes' value=" + String(cfg.timerMin[i]) + "><input name=t" + String(i) + " maxlength=13 placeholder='Label (optional)' value=\"" + esc(cfg.timerName[i]) + "\"></div>";
  for (int i = 0; i < 3; i++) h += "<input name=c" + String(i) + " maxlength=13 aria-label='Counter name' value=\"" + esc(cfg.tallyName[i]) + "\">";
  h += F("<button>Save</button></form><h2>Update</h2><p>Running build " FW_VERSION "</p><button onclick=latest(this)>Install latest</button><script>async function latest(b){const U='https://jobot101.github.io/Ragamuffin-Flasher/legacy/',o={cache:'no-store'};try{b.textContent='Checking';const m=await(await fetch(U+'manifest.json',o)).json();if(m.version=='" FW_VERSION "'){b.textContent='Already up to date';return}b.textContent='Downloading';const r=await fetch(U+'legacy.bin',o);if(!r.ok)throw 0;const f=new FormData();f.append('f',await r.blob(),'legacy.bin');b.textContent='Installing';const u=await fetch('/update',{method:'POST',body:f});b.textContent=u.ok?'Installed, restarting':'Failed, old build kept'}catch(e){b.textContent='No internet. Try again'}}</script><form method=post action=/update enctype=multipart/form-data><input type=file name=f accept=.bin required><button>Install firmware</button></form>");
  web.send(200, "text/html", h);
}
static void back() { web.sendHeader("Location", "/"); web.send(303); }
static void ascii(char *d, const String &s) { int n = 0; for (unsigned i = 0; i < s.length() && n < 13; i++) if (s[i] >= 32 && s[i] < 127) d[n++] = s[i]; d[n] = 0; }
static void routes() {
  web.on("/", HTTP_GET, page);
  web.on("/time", HTTP_POST, [] { if (!auth()) return; long long t = atoll(web.arg("t").c_str()); if (t < 1767225600LL) { web.send(400); return; } setSys(t); rtcWrite(); web.send(200, "text/plain", "ok"); });
  web.on("/wifi", HTTP_POST, [] { if (!auth()) return; prefs.putString("ssid", web.arg("s")); prefs.putString("pass", web.arg("p")); web.send(200, "text/html", "<p>Saved. The companion is joining that network now. Its new address is on the Settings screen."); delay(500); netRestart = true; });
  web.on("/names", HTTP_POST, [] {
    if (!auth()) return;
    for (int i = 0; i < 4; i++) { int m = web.arg("m" + String(i)).toInt(); if (m >= 1 && m <= 240) cfg.timerMin[i] = m; ascii(cfg.timerName[i], web.arg("t" + String(i))); }
    for (int i = 0; i < 3; i++) ascii(cfg.tallyName[i], web.arg("c" + String(i)));
    halSave(); back(); });
  web.on("/update", HTTP_POST, [] { if (!auth()) return; bool ok = updating && !Update.hasError(); web.send(ok ? 200 : 500, "text/html", ok ? "<p>Updated. Restarting." : "<p>Update failed. The old version is still installed."); delay(800); if (ok) ESP.restart(); updating = false; },
    [] {
      HTTPUpload &u = web.upload();
      if (u.status == UPLOAD_FILE_START) { if (!web.authenticate("legacy", pin)) return; updPct = 0; updating = Update.begin(UPDATE_SIZE_UNKNOWN); }
      else if (!updating) return;
      else if (u.status == UPLOAD_FILE_WRITE) Update.write(u.buf, u.currentSize);
      else if (u.status == UPLOAD_FILE_END) Update.end(true);
      else if (u.status == UPLOAD_FILE_ABORTED) { Update.abort(); updating = false; }
    });
}
static bool join(const String &s, const String &p) {
  if (!s.length()) return false;
  WiFi.begin(s.c_str(), p.c_str());
  for (int i = 0; i < 100 && netWant; i++) { if (WiFi.status() == WL_CONNECTED) { strlcpy(netName, s.c_str(), sizeof netName); return true; } delay(100); }
  WiFi.disconnect(); delay(200); return false;
}
static void netTask(void *) {
  bool synced = false;
  for (;;) {
    if (netOn && (!netWant || netRestart)) { ArduinoOTA.end(); web.stop(); WiFi.softAPdisconnect(true); WiFi.disconnect(true); WiFi.mode(WIFI_OFF); netOn = netRestart = false; netAt = millis(); }
    if (!netWant) { delay(50); continue; }
    if (!netOn) {
      WiFi.mode(WIFI_STA); WiFi.setHostname("legacy-companion");
      netAp = !join(prefs.getString("ssid", ""), prefs.getString("pass", ""));
      if (!netWant) { WiFi.mode(WIFI_OFF); continue; }
      if (netAp) { WiFi.mode(WIFI_AP); WiFi.softAP("Legacy-Companion", pin); delay(100); }
      else { configTzTime(getenv("TZ"), "pool.ntp.org", "time.nist.gov"); synced = false; }
      ArduinoOTA.setHostname("legacy-companion"); ArduinoOTA.setPassword(pin); ArduinoOTA.begin(); web.begin();
      netAt = millis(); netOn = true;
    }
    if (!netAp && !synced) { struct tm t; if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED && getLocalTime(&t, 0)) { synced = timeOk = true; rtcWrite(); } }
    web.handleClient(); ArduinoOTA.handle();
    if (!updating && millis() - netAt > WIFI_WINDOW) netWant = false;
    delay(4);
  }
}

// ---------- screen ----------
void halFlush(const uint16_t *f) { gfx->draw16bitRGBBitmap(0, 0, (uint16_t *)f, SW, SH); }
static void light() { gfx->setBrightness(cfg.night ? 70 : 200); }
static void sleepUntilNeeded() {
  aWait(); gfx->displayOff();
  uint32_t n = 0; bool usb = onUsb();
  if (!usb) { i2s.end(); wr(A_TOUCH, 0xA5, 1); }
  bool light_ = !usb;
  for (;;) {
    if (usb) delay(80);
    else {
      gpio_wakeup_enable((gpio_num_t)PIN_TP_INT, GPIO_INTR_LOW_LEVEL); esp_sleep_enable_gpio_wakeup();
      esp_sleep_enable_timer_wakeup(150000); esp_light_sleep_start();
    }
    int x, y; if (readTouch(x, y) || pickedUp() || digitalRead(PIN_BOOT) == LOW || uiNeedsWake(millis()) || netWant) break;
    if (++n % 20 == 0 && onUsb() != usb) break;       // plugged in or unplugged
  }
  if (light_) { gpio_wakeup_disable((gpio_num_t)PIN_TP_INT); wr(A_TOUCH, 0xA5, 0); audioOk = audioOk && i2sOn(); }
  gfx->displayOn(); light(); uiRedraw(); lastUse = millis();
  int x, y; uint32_t t = millis(); while (readTouch(x, y) && millis() - t < 1500) delay(15);  // the waking tap does nothing else
}

void setup() {
  Serial.begin(115200); Serial.setTxTimeoutMs(0);
  pinMode(PIN_PA, OUTPUT); digitalWrite(PIN_PA, LOW); pinMode(PIN_BOOT, INPUT_PULLUP); pinMode(PIN_TP_INT, INPUT_PULLUP);
  Wire.begin(PIN_SDA, PIN_SCL, 400000);
  // Expander: 0-2 reset the screen and touch, 7 enables the SD slot
  wr(A_EXP, 0x01, 0x00); bool exp = wr(A_EXP, 0x03, 0x78); delay(20); wr(A_EXP, 0x01, 0x87); delay(150);
  prefs.begin("legacy");
  if (prefs.getBytesLength("cfg") != sizeof cfg || !prefs.getBytes("cfg", &cfg, sizeof cfg) || cfg.magic != 0x4C454731) { uiDefaults(); halSave(); }
  String p = prefs.getString("pin", ""); if (p.length() != 8) { char b[9]; snprintf(b, 9, "%08u", (unsigned)(esp_random() % 100000000u)); p = b; prefs.putString("pin", p); } strlcpy(pin, p.c_str(), sizeof pin);
  setenv("TZ", "EST5EDT,M3.2.0,M11.1.0", 1); tzset();
  frame = (uint16_t *)ps_malloc(SW * SH * 2);
  bool disp = gfx->begin();
  if (!frame) { Serial.println("No PSRAM: set PSRAM to OPI PSRAM and flash again"); gfx->fillScreen(RGB565_RED); for (;;) delay(1000); }
  rtcRead();
  bool imu = wr(A_IMU, 0x02, 0x40) && wr(A_IMU, 0x03, 0x1D) && wr(A_IMU, 0x08, 0x01);   // accelerometer only, 4g, low power
  bool tp = wr(A_TOUCH, 0xA5, 0);
  SD_MMC.setPins(2, 1, 3); sdOk = SD_MMC.begin("/sdcard", true) && SD_MMC.cardType() != CARD_NONE; if (sdOk) SD_MMC.mkdir("/memos");
  audioOk = i2sOn() && codecOn();
  uiInit(frame); uiSplash(); light();
  Serial.printf("Legacy Companion: screen %d expander %d touch %d motion %d clock %d sd %d audio %d\n", disp, exp, tp, imu, timeOk, sdOk, audioOk);
  xTaskCreatePinnedToCore(audioTask, "audio", 8192, NULL, 5, NULL, 0);
  ArduinoOTA.onStart([] { updPct = 0; updating = true; });
  ArduinoOTA.onProgress([](unsigned d, unsigned t) { updPct = t ? d * 100ULL / t : 0; });
  ArduinoOTA.onError([](ota_error_t) { updating = false; });
  routes(); halWifi(true);                        // every start opens a WiFi window, so an update never needs USB
  xTaskCreatePinnedToCore(netTask, "net", 10240, NULL, 2, NULL, 0);
  delay(1600); lastUse = millis();
}
void loop() {
  static uint32_t bootAt; static bool bootUsed, wasNight, wasUpd;
  if (updating) { static int shown = -1; if (!wasUpd || shown != updPct) { char b[24]; shown = updPct; if (shown) snprintf(b, sizeof b, "%d%%", shown); else strcpy(b, "Please wait"); uiMessage("Updating", b); } wasUpd = true; delay(100); return; }
  if (wasUpd) { wasUpd = false; uiRedraw(); lastUse = millis(); }
  int x = 0, y = 0; bool t = readTouch(x, y); uint32_t now = millis();
  if (t) lastUse = now;
  if (digitalRead(PIN_BOOT) == LOW) { lastUse = now; if (!bootAt) bootAt = now | 1; if (!bootUsed && now - bootAt > 2000) { bootUsed = true; halWifi(true); uiRedraw(); } } else { bootAt = 0; bootUsed = false; }  // hold BOOT 2 s: WiFi on
  uiTick(now, t, x, y);
  if (cfg.night != wasNight) { wasNight = cfg.night; light(); }
  if (uiBusy()) lastUse = millis();
  if (millis() - lastUse > SLEEP_AFTER && !netWant && !netOn) sleepUntilNeeded();
  delay(8);
}
