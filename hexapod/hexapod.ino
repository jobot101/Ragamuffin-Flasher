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
// Servos stay limp until commanded.

#include <Wire.h>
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

bool ready = false;
String out;            // reply buffer for web commands

void say(const char *fmt, ...) {
  char b[160];
  va_list a; va_start(a, fmt); vsnprintf(b, sizeof b, fmt, a); va_end(a);
  Serial.print(b);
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
  if (!ready) { say("not initialized - power the board, then: init\n"); return; }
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
pre{background:#000;padding:10px;border-radius:8px;min-height:160px;white-space:pre-wrap;font-size:13px}
a{color:#888}</style></head><body>
<h2>Hexapod servo board</h2>
<div class=row><button onclick=s('scan')>scan</button><button onclick=s('init')>init</button>
<button onclick=s('center')>center</button><button class=go onclick=s('off')>off</button></div>
<input id=c placeholder='15 1500  |  sweep 15' onkeydown="if(event.key=='Enter')s(this.value)">
<pre id=o></pre><a href=/update>firmware update</a> &middot; <a href=/wifi>wifi</a>
<script>function s(c){fetch('/cmd?c='+encodeURIComponent(c)).then(r=>r.text()).then(t=>{o.textContent=t+o.textContent})}</script>
</body></html>)HTML";

void setup() {
  Serial.begin(115200);
  delay(1000);
  Serial.println("\nhexapod servo board test " FW_VERSION);
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(100000);                   // 400 kHz locked the bus up on this board

  ragaOtaStartHook = allOff;               // go limp before any reflash
  ragaOtaBegin(HOSTNAME);
  ragaWeb.on("/", []() { ragaWeb.send(200, "text/html", PAGE); });
  ragaWeb.on("/cmd", []() { out = ""; runCmd(ragaWeb.arg("c")); ragaWeb.send(200, "text/plain", out); });

  out = ""; initAll();                     // no full scan at boot (use "scan" command if needed)
  Serial.println("cmds: scan | init | <ch> <us> | sweep <ch> | center | off");
}

void loop() {
  ragaOtaLoop();
  if (Serial.available()) {
    out = "";
    runCmd(Serial.readStringUntil('\n'));
  }
}
