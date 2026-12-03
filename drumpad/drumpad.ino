// padprobe - find which XIAO ESP32-S3 pins the drum pad's 4 piezos and the knob use.
// Inputs only: nothing is driven.
//  - pins idling HIGH at boot (external pull-ups) are read digitally: every edge is printed (knob A/B/push)
//  - the other pins are read as analog: once a second, any pin whose peak rose above rest is printed (piezos)
//  serial: "pullup" = switch the quiet analog pins to digital with internal pull-ups (knob without its own pull-ups)
#define RAGA_JOIN_SSID "Raga-drumseq"
#define RAGA_JOIN_PASS "ragamuffin"
#include "ragamuffin_ota.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
Adafruit_SSD1306 oled(128, 64, &Wire, -1);
bool haveOled = false;
void show(const char *a, const char *b, const char *c) {
  if (!haveOled) return;
  oled.clearDisplay(); oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(2); oled.setCursor(0, 0); oled.print(a);
  oled.setTextSize(1); oled.setCursor(0, 24); oled.print(b); oled.setCursor(0, 40); oled.print(c);
  oled.display();
}

struct P { const char *name; int gpio; bool adc; };
static P pins[] = {
  {"D0", 1, true}, {"D1", 2, true}, {"D2", 3, true}, {"D3", 4, true},     // D4/D5 = the OLED's I2C bus
  {"D6", 43, false}, {"D7", 44, false}, {"D8", 7, true}, {"D9", 8, true}, {"D10", 9, true},
};
const int N = sizeof pins / sizeof pins[0];
bool dig[N];                 // read digitally (edges) instead of analog
int rest[N], peak[N], last[N];
uint32_t secStart = 0;

void setup() {
  Serial.begin(115200);
  delay(1500);
  analogReadResolution(12);
  for (int i = 0; i < N; i++) {
    pinMode(pins[i].gpio, pins[i].adc ? INPUT : INPUT_PULLUP);
    int v = pins[i].adc ? analogRead(pins[i].gpio) : 4095;
    dig[i] = !pins[i].adc || v > 3300 || pins[i].gpio == 9;   // D10 floats: likely the knob push, give it a pull-up
    if (pins[i].gpio == 9) pinMode(9, INPUT_PULLUP);
    if (dig[i]) { pinMode(pins[i].gpio, (pins[i].adc && pins[i].gpio != 9) ? INPUT : INPUT_PULLUP); last[i] = digitalRead(pins[i].gpio); }
    rest[i] = v; peak[i] = 0;
  }
  // I2C scan on the XIAO I2C pins (D4 = SDA GPIO5, D5 = SCL GPIO6), then hand them back as inputs
  Wire.begin(5, 6); Wire.setClock(100000);
  String scan = "i2c scan D4/D5:";
  for (uint8_t a = 1; a < 127; a++) { Wire.beginTransmission(a); if (Wire.endTransmission() == 0) { char b[8]; snprintf(b, sizeof b, " 0x%02X", a); scan += b; } }
  if (scan.endsWith(":")) scan += " nothing";
  haveOled = oled.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  show("PAD TEST", "hit pads 1-4, then", "turn + push the knob");
  ragaOtaBegin("drumpad");
  Serial.println(scan);
  Serial.print("padprobe ready. digital (edges):");
  for (int i = 0; i < N; i++) if (dig[i]) Serial.printf(" %s", pins[i].name);
  Serial.print("   analog (spikes):");
  for (int i = 0; i < N; i++) if (!dig[i]) Serial.printf(" %s(rest %d)", pins[i].name, rest[i]);
  Serial.println();
}

void loop() {
  ragaOtaLoop();
  for (int i = 0; i < N; i++) {
    if (dig[i]) {
      int d = digitalRead(pins[i].gpio);
      if (d != last[i]) { Serial.printf("%7lu ms  EDGE  %s (GPIO%d) -> %s\n", millis(), pins[i].name, pins[i].gpio, d ? "HIGH" : "LOW"); last[i] = d;
        char b[24]; snprintf(b, sizeof b, "%s %s", pins[i].name, d ? "HIGH" : "LOW"); show("KNOB?", b, "hit pads, turn knob"); }
    } else {
      int v = analogRead(pins[i].gpio);
      if (v > peak[i]) peak[i] = v;
    }
  }
  if (millis() - secStart >= 1000) {
    String s;
    for (int i = 0; i < N; i++) if (!dig[i]) {
      if (peak[i] > rest[i] + 150) { char b[32]; snprintf(b, sizeof b, " %s=%d", pins[i].name, peak[i]); s += b; }
      peak[i] = 0;
    }
    if (s.length()) { Serial.printf("%7lu ms  PEAKS%s\n", millis(), s.c_str()); show("PAD HIT", s.c_str(), "hit pads, turn knob"); }
    secStart = millis();
  }
  if (Serial.available()) {
    String c = Serial.readStringUntil('\n'); c.trim();
    if (c == "pullup") {
      Serial.print("pull-ups on quiet analog pins:");
      for (int i = 0; i < N; i++) if (!dig[i]) {
        pinMode(pins[i].gpio, INPUT_PULLUP); dig[i] = true; delay(2); last[i] = digitalRead(pins[i].gpio);
        Serial.printf(" %s=%d", pins[i].name, last[i]);
      }
      Serial.println();
    }
  }
}
