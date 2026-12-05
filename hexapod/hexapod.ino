// Freenove hexapod servo board test - ESP32-S3
// WiFi + OTA via ragamuffin_ota.h  ->  host "hexapod"
//   control page: http://hexapod.local      (or the IP printed on boot)
//   reflash:      Arduino IDE port "hexapod" or http://hexapod.local/update
// Serial Monitor @ 115200 (Newline) works too.
//
// Commands:
//   scan          - I2C scan
//   init          - init both PCA9685s at 50 Hz (outputs stay off)
//   <ch> <us>     - set one channel, e.g. "15 1500"  (us 500-2500, 0 = off)
//   sweep <ch>    - slow sweep 1000 -> 2000 -> 1500 us
//   center        - all 32 channels to 1500 us
//   off           - all channels off (limp)
//   hit <ch> <vel>                          - one shaker hit (what the beat box sends)
//   shaker <ch> <mode> <center> <width> <return ms>  - set + save a shaker (mode 0 flip, 1 shake, 2 velocity, 3 shake down, 4 rattle, 5 throw)
//   shakers       - list the shakers' settings
//   wifi <ssid><TAB><password>  - save the WiFi and restart (serial / USB only)
// Servos stay limp until commanded, and go limp again 4 s after a shaker's last hit.
//
// Beat box link: the hall chimes BOX (chime_box/servo.cpp) sends one UDP datagram per shaker hit,
// "hit <ch> <vel>\n", to port 47720. Shows on the BOX use outputs 65-96 for servo channels 0-31.
// The motion is chosen here, per channel:
//   0 flip      each hit swings to the other side: center +/- width
//   1 shake     out to center + width on the hit, back to center after <return ms>
//   2 velocity  like flip, but the swing is width * velocity / 127 (at least a third of it)
//   3 shake down  like shake, but out to center - width (a stick that strikes on the low side)
//   5 throw     wind back to center + width, after <return ms> whip to center - width, hold there THROW_HOLD_MS,
//               then back to center (full speed; width up to 1000 = the servo's whole 500-2500 us)
//   4 rattle    RATTLE_SWINGS quick swings center +/- width, <return ms> each, then center; width scales with velocity (min half)

#include <Wire.h>
#include <WiFiUdp.h>
#include "ragamuffin_ota.h"
#if __has_include("version.h")
#include "version.h"
#endif
#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

#define HOSTNAME "hexapod"
#define SDA_PIN 8
#define SCL_PIN 9
#define ADDR_A  0x41   // channels 0-15  (Freenove mapping)
#define ADDR_B  0x40   // channels 16-31

#define HIT_PORT 47720 // the beat box's shaker hits (chime_box/servo.cpp)
#define IDLE_MS  4000  // a shaker goes limp this long after its last hit

bool ready = false;
String out;            // reply buffer for web commands

struct Shaker { uint8_t mode; uint16_t center, width, retMs; };   // saved as one blob, NVS "shk"/"cfg"
Shaker shk[32];
bool     side[32];                 // flip: which side it's on
uint8_t  rattleLeft[32];           // rattle: swings still to do
uint16_t rattleW[32];              // rattle: this hit's width (scaled by velocity)
const int RATTLE_SWINGS = 4;
const uint32_t THROW_HOLD_MS = 5000;   // throw: stay out this long after the whip, then back to center
uint32_t backAt[32], lastHit[32];  // shake: when to return to center; any: last hit (millis, 0 = none)
uint32_t hits = 0, badPkts = 0;
WiFiUDP  udp;

// Commands also come in on the S3's native USB port (USB Serial/JTAG), so a computer on that port can drive the
// servos with no WiFi. Serial stays on UART0 (the CH343 "COM" port), as before.
#if SOC_USB_SERIAL_JTAG_SUPPORTED && ARDUINO_USB_MODE && !ARDUINO_USB_CDC_ON_BOOT
#define USB_CMDS 1
HWCDC UsbCmd;                           // the core only makes HWCDCSerial when it is Serial, so make our own
#endif

void say(const char *fmt, ...) {
  char b[160];
  va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
  Serial.print(b);
#ifdef USB_CMDS
  if (UsbCmd) UsbCmd.print(b);          // only while a computer has the port open; never waits (tx timeout 0)
#endif
  out += b;
}

void wr(uint8_t addr, uint8_t reg, uint8_t val) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(val);
  Wire.endTransmission();
}

bool present(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

void scan() {
  say("scanning...\n");
  int n = 0;
  for (uint8_t a = 1; a < 127; a++)
    if (present(a)) { say("  found 0x%02X\n", a); n++; }
  if (!n) say("  nothing - servo board powered? SDA/SCL/GND wired?\n");
}

void pcaInit(uint8_t addr) {
  wr(addr, 0x00, 0x10);   // MODE1: sleep
  wr(addr, 0xFE, 121);    // prescale -> 50 Hz (25 MHz internal osc)
  wr(addr, 0x00, 0x20);   // wake + auto-increment
  delay(1);
  wr(addr, 0x00, 0xA0);   // restart
  wr(addr, 0x01, 0x04);   // MODE2: totem-pole outputs
  wr(addr, 0xFD, 0x10);   // ALL_LED_OFF: everything limp
}

void initAll() {
  bool a = present(ADDR_A), b = present(ADDR_B);
  say("0x%02X %s, 0x%02X %s\n", ADDR_A, a ? "OK" : "MISSING", ADDR_B, b ? "OK" : "MISSING");
  if (a) pcaInit(ADDR_A);
  if (b) pcaInit(ADDR_B);
  ready = a || b;
  if (ready) say("init done, outputs off\n");
}

void setPulse(int ch, int us) {
  if (ch < 0 || ch > 31) { say("ch must be 0-31\n"); return; }
  uint8_t addr = ch < 16 ? ADDR_A : ADDR_B;
  uint8_t reg = 0x06 + 4 * (ch % 16);
  uint16_t off; uint8_t offH;
  if (us <= 0) { off = 0; offH = 0x10; }          // full off
  else {
    us = constrain(us, 500, 2500);
    off = (uint32_t)us * 4096 / 20000;
    offH = off >> 8;
  }
  Wire.beginTransmission(addr);
  Wire.write(reg);
  Wire.write(0); Wire.write(0);                   // ON = 0
  Wire.write(off & 0xFF); Wire.write(offH);
  Wire.endTransmission();
}

void allOff() {
  if (present(ADDR_A)) wr(ADDR_A, 0xFD, 0x10);
  if (present(ADDR_B)) wr(ADDR_B, 0xFD, 0x10);
}

void shakerDefaults() {
  for (int c = 0; c < 32; c++) shk[c] = {0, 1500, 250, 120};
}

void loadShakers() {
  shakerDefaults();
  Preferences p;
  if (p.begin("shk", true)) {
    if (p.getBytesLength("cfg") == sizeof shk) p.getBytes("cfg", shk, sizeof shk);
    p.end();
  }
}

void saveShakers() {
  Preferences p;
  if (p.begin("shk", false)) { p.putBytes("cfg", shk, sizeof shk); p.end(); }
}

// one hit from the beat box (or the page). Never blocks: shake's return is done later by serviceShakers().
void hit(int ch, int vel) {
  if (ch < 0 || ch > 31 || !ready) { badPkts++; return; }
  vel = constrain(vel, 1, 127);
  const Shaker& s = shk[ch];
  int w = s.width;
  if (s.mode == 2) w = max(w / 3, w * vel / 127);
  if (s.mode == 4) w = max(w / 2, w * vel / 127);
  rattleLeft[ch] = 0;
  if (s.mode == 4 || s.mode == 5) {   // first swing now, the rest from serviceShakers()
    rattleLeft[ch] = s.mode == 5 ? 1 : RATTLE_SWINGS - 1;
    rattleW[ch] = w;
    side[ch] = true;
    setPulse(ch, s.center + w);
    backAt[ch] = (millis() + s.retMs) | 1;
    lastHit[ch] = millis() | 1;
    hits++;
    return;
  }
  side[ch] = !side[ch];
  int us = s.mode == 1 ? s.center + w : s.mode == 3 ? s.center - w : (side[ch] ? s.center + w : s.center - w);
  setPulse(ch, us);
  backAt[ch] = (s.mode == 1 || s.mode == 3) ? (millis() + s.retMs) | 1 : 0;
  lastHit[ch] = millis() | 1;
  hits++;
}

void serviceShakers() {
  uint32_t now = millis();
  for (int c = 0; c < 32; c++) {
    if (backAt[c] && (int32_t)(now - backAt[c]) >= 0) {
      const Shaker& s = shk[c];
      if ((s.mode == 4 || s.mode == 5) && rattleLeft[c]) {   // next rattle swing, the other way
        rattleLeft[c]--;
        side[c] = !side[c];
        setPulse(c, side[c] ? s.center + rattleW[c] : s.center - rattleW[c]);
        backAt[c] = (now + (s.mode == 5 ? THROW_HOLD_MS : s.retMs)) | 1;
        lastHit[c] = now | 1;   // a throw's hold is longer than IDLE_MS: don't go limp while it's out
      } else { backAt[c] = 0; setPulse(c, s.center); if (s.mode == 5) lastHit[c] = now | 1; }   // a throw gets home before limp
    }
    if (lastHit[c] && !backAt[c] && now - lastHit[c] > IDLE_MS) { lastHit[c] = 0; backAt[c] = 0; setPulse(c, 0); }   // limp
  }
}

void readHits() {
  for (int k = 0; k < 16; k++) {               // a burst at most per loop pass
    int n = udp.parsePacket();
    if (n <= 0) return;
    char b[32];
    int l = udp.read(b, sizeof b - 1);
    b[l > 0 ? l : 0] = 0;
    int ch, vel;
    if (sscanf(b, "hit %d %d", &ch, &vel) == 2) hit(ch, vel);
    else badPkts++;
  }
}

void listShakers() {
  static const char* M[] = {"flip", "shake", "velocity", "shake down", "rattle", "throw"};
  for (int c = 0; c < 32; c++) {
    const Shaker& s = shk[c];
    if (c > 2 && s.mode == 0 && s.center == 1500 && s.width == 250 && s.retMs == 120) continue;   // defaults past 2
    say("ch %d: %s, center %u, width %u, return %u ms\n", c, M[s.mode % 6], s.center, s.width, s.retMs);
  }
  say("hits %lu, bad %lu, listening on UDP %d\n", (unsigned long)hits, (unsigned long)badPkts, HIT_PORT);
}

void sweep(int ch) {
  for (int us = 1500; us >= 1000; us -= 10) { setPulse(ch, us); delay(15); }
  for (int us = 1000; us <= 2000; us += 10) { setPulse(ch, us); delay(15); }
  for (int us = 2000; us >= 1500; us -= 10) { setPulse(ch, us); delay(15); }
  say("swept ch %d, holding 1500\n", ch);
}

void runCmd(String line) {
  line.trim();
  if (!line.length()) return;
  if (line == "scan") { scan(); return; }
  if (line == "init") { initAll(); return; }
  if (line == "off")  { allOff(); say("all off\n"); return; }
  // "wifi <ssid><TAB><password>": save the network (NVS "raga", like the /wifi page) and restart. Serial/USB only:
  // a password never goes in the repo or on a web page.
  if (line.startsWith("wifi ")) {
    int tab = line.indexOf('\t');
    if (tab < 6) { say("wifi <ssid><TAB><password>\n"); return; }
    Preferences pr; pr.begin("raga", false);
    pr.putString("ssid", line.substring(5, tab));
    pr.putString("pass", line.substring(tab + 1));
    pr.end();
    say("wifi saved: %s, restarting\n", line.substring(5, tab).c_str());
    allOff(); delay(500); ESP.restart();
  }
  // shaker settings work without servo power (saved; used once the board is up)
  if (line == "shakers") { listShakers(); return; }
  int sc, mode, center, width, ret;
  if (sscanf(line.c_str(), "shaker %d %d %d %d %d", &sc, &mode, &center, &width, &ret) == 5) {
    if (sc < 0 || sc > 31 || mode < 0 || mode > 5) { say("shaker: ch 0-31, mode 0-5\n"); return; }
    center = constrain(center, 700, 2300);
    width  = constrain(width, 20, mode == 5 ? 1000 : 800);
    shk[sc] = {(uint8_t)mode, (uint16_t)center, (uint16_t)width, (uint16_t)constrain(ret, 30, 1000)};
    saveShakers();
    listShakers();
    return;
  }
  if (!ready) { say("not initialized - power the board, then: init\n"); return; }
  if (sscanf(line.c_str(), "hit %d %d", &sc, &mode) == 2) { hit(sc, mode); say("hit ch %d vel %d\n", sc, mode); return; }
  if (line == "center") {
    for (int ch = 0; ch < 32; ch++) { setPulse(ch, 1500); delay(40); }  // staggered for inrush
    say("all at 1500\n");
    return;
  }
  if (line.startsWith("sweep")) { sweep(line.substring(5).toInt()); return; }
  int ch, us;
  if (sscanf(line.c_str(), "%d %d", &ch, &us) == 2) { setPulse(ch, us); say("ch %d -> %d us\n", ch, us); }
  else say("? %s\n", line.c_str());
}

static const char PAGE[] PROGMEM = R"HTML(<!doctype html><html><head>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Hexapod</title>
<style>body{background:#111;color:#eee;font-family:sans-serif;max-width:520px;margin:20px auto;padding:0 14px}
button,input{padding:12px;margin:4px 0;border-radius:8px;border:1px solid #444;background:#222;color:#eee;font-size:16px}
.row{display:grid;grid-template-columns:repeat(4,1fr);gap:6px}.row button{width:100%}
.go{background:#c8102e;border:0;font-weight:bold}#c{width:100%;box-sizing:border-box}
.row input,.row select{width:100%;box-sizing:border-box;padding:12px;border-radius:8px;border:1px solid #444;background:#222;color:#eee}
pre{background:#000;padding:10px;border-radius:8px;min-height:160px;white-space:pre-wrap;font-size:13px}
a{color:#888}</style></head><body>
<h2>Hexapod servo board</h2>
<div class=row><button onclick=s('scan')>scan</button><button onclick=s('init')>init</button>
<button onclick=s('center')>center</button><button class=go onclick=s('off')>off</button></div>
<input id=c placeholder='15 1500  |  sweep 15' onkeydown="if(event.key=='Enter')s(this.value)">
<h3>Shaker (beat box hits)</h3>
<div class=row><input id=sc type=number value=0 title=channel><select id=sm><option value=0>flip</option>
<option value=1>shake</option><option value=2>velocity</option><option value=3>shake down</option><option value=4>rattle</option><option value=5>throw</option></select>
<input id=sct type=number value=1500 title=center><input id=sw type=number value=250 title=width></div>
<div class=row><input id=sr type=number value=120 title="return ms"><button onclick=save()>save</button>
<button onclick="s('hit '+sc.value+' 100')">test hit</button><button onclick="s('shakers')">list</button></div>
<pre id=o></pre><a href=/update>firmware update</a> &middot; <a href=/wifi>wifi</a>
<script>function s(c){fetch('/cmd?c='+encodeURIComponent(c)).then(r=>r.text()).then(t=>{o.textContent=t+o.textContent})}
function save(){s(['shaker',sc.value,sm.value,sct.value,sw.value,sr.value].join(' '))}</script>
</body></html>)HTML";

void setup() {
  Serial.begin(115200);
#ifdef USB_CMDS
  UsbCmd.setTxTimeoutMs(0);
  UsbCmd.begin();
#endif
  delay(1000);
  Serial.println("\nhexapod servo board test " FW_VERSION);
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);                   // 400 kHz locked the bus up on this board

  ragaOtaStartHook = allOff;               // go limp before any reflash
  ragaOtaBegin(HOSTNAME);
  WiFi.setSleep(false);   // no WiFi power save: beat-box hits arrive in a few ms, not 20-140 ms late
  ragaWeb.on("/", []() { ragaWeb.send(200, "text/html", PAGE); });
  ragaWeb.on("/cmd", []() { out = ""; runCmd(ragaWeb.arg("c")); ragaWeb.send(200, "text/plain", out); });

  loadShakers();
  udp.begin(HIT_PORT);                     // the beat box's shaker hits
  out = ""; initAll();                     // no full scan at boot (use "scan" command if needed)
  Serial.println("cmds: scan | init | <ch> <us> | sweep <ch> | center | off | hit <ch> <vel> | shaker ... | shakers");
}

void loop() {
  ragaOtaLoop();
  readHits();
  serviceShakers();
  if (Serial.available()) {
    out = "";
    runCmd(Serial.readStringUntil('\n'));
  }
#ifdef USB_CMDS
  if (UsbCmd.available()) {
    out = "";
    runCmd(UsbCmd.readStringUntil('\n'));
  }
#endif
}
