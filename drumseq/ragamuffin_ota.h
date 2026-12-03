#pragma once
// ============================================================
//  ragamuffin_ota.h  -  include in EVERY Ragamuffin ESP32 sketch
//  so the board can always be fully reflashed over WiFi.
//
//    #include "ragamuffin_ota.h"
//    setup(): ragaOtaBegin("hostname");
//    loop():  ragaOtaLoop();
//
//  WiFi:   uses creds saved on the board (from portal or old firmware).
//          If none / can't connect -> hotspot "Raga-<host>" pw "ragamuffin"
//          -> browse http://192.168.4.1/wifi and pick the network.
//  Update: Arduino IDE network port "<host>"   (ArduinoOTA)
//          or browser  http://<host>.local/update  -> upload .bin
//  Rule:   any firmware you push must include this file too.
// ============================================================

#include <WiFi.h>
#include <ESPmDNS.h>
#include <ArduinoOTA.h>
#include <WebServer.h>
#include <Update.h>
#include <Preferences.h>

#ifndef RAGA_DEFAULT_SSID
#define RAGA_DEFAULT_SSID "ClarkShop"
#endif
#ifndef RAGA_OTA_PASS
#define RAGA_OTA_PASS ""          // set a password here to lock OTA
#endif
#define RAGA_AP_PASS "ragamuffin"
#ifndef RAGA_TX_POWER
#define RAGA_TX_POWER WIFI_POWER_8_5dBm   // low TX power: gentler on weak USB-powered boards
#endif
// ESP32-S3 N16R8 boards (e.g. hexapod S3): build with Tools > PSRAM > "OPI PSRAM".
// With PSRAM disabled those boards crash at random (flash read bit-flips).

WebServer ragaWeb(80);
static bool   ragaApMode = false;
static String ragaHost;
void (*ragaOtaStartHook)() = nullptr;   // sketch can set this (e.g. servos off)
static bool ragaApUsed = false;          // drumseq: a phone joined the hotspot this boot

static const char RAGA_WIFI_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head>
<meta name=viewport content="width=device-width,initial-scale=1"><title>WiFi</title>
<style>body{background:#111;color:#eee;font-family:sans-serif;max-width:420px;margin:30px auto;padding:0 14px}
input,button{width:100%;padding:12px;margin:6px 0;border-radius:8px;border:1px solid #444;background:#222;color:#eee;font-size:16px}
button{background:#c8102e;border:0;font-weight:bold}</style></head><body>
<h2>WiFi setup</h2><form method=post action=/wifi>
<input name=ssid placeholder=SSID value="%SSID%"><input name=pass type=password placeholder=Password>
<button>Save &amp; reboot</button></form><p><a style=color:#aaa href=/update>firmware update</a></p></body></html>)HTML";

static const char RAGA_UPDATE_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head>
<meta name=viewport content="width=device-width,initial-scale=1"><title>Update</title>
<style>body{background:#111;color:#eee;font-family:sans-serif;max-width:420px;margin:30px auto;padding:0 14px}
input,button{width:100%;padding:12px;margin:6px 0;border-radius:8px;border:1px solid #444;background:#222;color:#eee;font-size:16px}
button{background:#c8102e;border:0;font-weight:bold}</style></head><body>
<h2>Firmware update</h2><form method=post action=/update enctype=multipart/form-data>
<input type=file name=fw accept=.bin><button>Upload &amp; flash</button></form>
<p style=color:#aaa>Arduino IDE: Sketch &gt; Export Compiled Binary, upload the .ino.bin</p></body></html>)HTML";

static void ragaRoutes() {
  ragaWeb.on("/wifi", HTTP_GET, []() {
    String p = RAGA_WIFI_PAGE;
    p.replace("%SSID%", RAGA_DEFAULT_SSID);
    ragaWeb.send(200, "text/html", p);
  });
  ragaWeb.on("/wifi", HTTP_POST, []() {
    Preferences pr; pr.begin("raga", false);
    pr.putString("ssid", ragaWeb.arg("ssid"));
    pr.putString("pass", ragaWeb.arg("pass"));
    pr.end();
    ragaWeb.send(200, "text/plain", "saved - rebooting");
    delay(800); ESP.restart();
  });
  ragaWeb.on("/update", HTTP_GET, []() { ragaWeb.send(200, "text/html", RAGA_UPDATE_PAGE); });
  ragaWeb.on("/update", HTTP_POST, []() {
    ragaWeb.sendHeader("Connection", "close");
    ragaWeb.send(200, "text/plain", Update.hasError() ? "FAILED" : "OK - rebooting");
    delay(800); ESP.restart();
  }, []() {
    HTTPUpload &up = ragaWeb.upload();
    if (up.status == UPLOAD_FILE_START) {
      if (ragaOtaStartHook) ragaOtaStartHook();
      Serial.printf("web update: %s\n", up.filename.c_str());
      Update.begin(UPDATE_SIZE_UNKNOWN);
    } else if (up.status == UPLOAD_FILE_WRITE) {
      Update.write(up.buf, up.currentSize);
    } else if (up.status == UPLOAD_FILE_END) {
      Serial.printf("web update: %u bytes %s\n", up.totalSize, Update.end(true) ? "OK" : "FAILED");
    }
  });
}

void ragaOtaBegin(const char *host) {
  ragaHost = host;
  // drumseq change: hotspot is ALWAYS on (AP+STA), also when the board is on the real network
  WiFi.mode(WIFI_AP_STA);
  WiFi.setHostname(host);
  WiFi.softAP((String("Raga-") + host).c_str(), RAGA_AP_PASS);
  WiFi.setAutoReconnect(true);

  Preferences pr; pr.begin("raga", true);
  String s = pr.getString("ssid", ""), pw = pr.getString("pass", "");
  pr.end();
  if (s.length()) WiFi.begin(s.c_str(), pw.c_str());
  else            WiFi.begin();                 // creds already stored on the board
  WiFi.setTxPower(RAGA_TX_POWER);

  Serial.print("wifi: connecting");
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < 15000) { delay(250); Serial.print("."); }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\nwifi: %s  ip %s  http://%s.local  + hotspot 'Raga-%s' pw '%s' -> http://192.168.4.1\n",
                  WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), host, host, RAGA_AP_PASS);
  } else {
    ragaApMode = true;
    WiFi.setAutoReconnect(false);           // stop STA scanning: it hops channels and drops hotspot clients
    WiFi.disconnect(false);                 // STA off, hotspot stays up
    String ap = String("Raga-") + host;
    WiFi.setTxPower(RAGA_TX_POWER);
    Serial.printf("\nwifi: no network -> hotspot '%s' pw '%s' -> http://192.168.4.1/wifi\n",
                  ap.c_str(), RAGA_AP_PASS);
  }

  ArduinoOTA.setHostname(host);
  if (strlen(RAGA_OTA_PASS)) ArduinoOTA.setPassword(RAGA_OTA_PASS);
  ArduinoOTA.onStart([]() { if (ragaOtaStartHook) ragaOtaStartHook(); Serial.println("ota: start"); });
  ArduinoOTA.onEnd([]() { Serial.println("ota: done"); });
  ArduinoOTA.onError([](ota_error_t e) { Serial.printf("ota: error %u\n", e); });
  ArduinoOTA.begin();                       // also starts mDNS <host>.local
  MDNS.addService("http", "tcp", 80);

  ragaRoutes();
  ragaWeb.begin();
}

void ragaOtaLoop() {
  ArduinoOTA.handle();
  ragaWeb.handleClient();
  // stuck in hotspot with nobody on it for 5 min -> reboot and retry the real network
  // drumseq change: once a phone has joined the hotspot, never auto-reboot
  // (phones drop off no-internet hotspots when the screen sleeps; a reboot would lose the jam)
  if (ragaApMode && WiFi.softAPgetStationNum() > 0) ragaApUsed = true;
  if (ragaApMode && !ragaApUsed && WiFi.softAPgetStationNum() == 0 && millis() > 300000UL) ESP.restart();
}
