// Hall BOX link — see hallbox.h.
#include "hallbox.h"
#if __has_include("version.h")
#include "version.h"
#endif
#include <WiFi.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>

#ifndef FW_VERSION
#define FW_VERSION "dev"
#endif

static WebServer* web = nullptr;

// ---- settings (NVS "hall") ----
static bool   on = true;
static String ssid, wpass;
static String boxHost = "hall-chimes.local";   // name, or an IP
static String boxIp   = "192.168.1.246";       // used when the name doesn't resolve
static String showA   = "Run Rudolph Run";
static String showB   = "Freak Out";

static void load() {
    Preferences p;
    p.begin("hall", true);
    on      = p.getBool("on", true);
    ssid    = p.getString("ssid", "");
    wpass   = p.getString("wpass", "");
    boxHost = p.getString("host", boxHost);
    boxIp   = p.getString("ip", boxIp);
    showA   = p.getString("a", showA);
    showB   = p.getString("b", showB);
    p.end();
}

static void save() {
    Preferences p;
    p.begin("hall", false);
    p.putBool("on", on);
    p.putString("ssid", ssid);
    p.putString("wpass", wpass);
    p.putString("host", boxHost);
    p.putString("ip", boxIp);
    p.putString("a", showA);
    p.putString("b", showB);
    p.end();
}

bool hall_enabled() { return on && ssid.length() > 0; }

// ---- status shown on the page and the LED ----
static volatile uint32_t ledUntil = 0;
static volatile uint8_t  ledR, ledG, ledB;
static String lastMsg = "no taps yet";

static void flash(uint8_t r, uint8_t g, uint8_t b, uint32_t ms = 1200) {
    ledR = r; ledG = g; ledB = b;
    ledUntil = millis() + ms;
}

bool hall_led(uint8_t& r, uint8_t& g, uint8_t& b) {
    if (!hall_enabled()) return false;
    if ((int32_t)(ledUntil - millis()) > 0) { r = ledR; g = ledG; b = ledB; return true; }
    return false;
}

// ---- BOX HTTP ----
static IPAddress boxAddr;
static uint32_t  boxAddrAt = 0;

static IPAddress resolveBox() {
    IPAddress a;
    if (a.fromString(boxHost)) return a;
    if (boxAddr != IPAddress() && millis() - boxAddrAt < 600000) return boxAddr;
    String h = boxHost;
    if (h.endsWith(".local")) h.remove(h.length() - 6);
    a = MDNS.queryHost(h.c_str(), 1500);
    if (a == IPAddress()) a.fromString(boxIp);
    else { boxAddr = a; boxAddrAt = millis(); }
    return a;
}

static int boxGet(const String& path, String* body = nullptr) {
    if (WiFi.status() != WL_CONNECTED) return -1;
    IPAddress a = resolveBox();
    HTTPClient http;
    http.setConnectTimeout(2000);
    http.setTimeout(4000);
    if (!http.begin("http://" + a.toString() + path)) return -1;
    int code = http.GET();
    if (code == 200 && body) *body = http.getString();
    http.end();
    if (code < 0) boxAddr = IPAddress();   // look the name up again next time
    return code;
}

static String urlenc(const String& s) {
    String o;
    for (char c : s) {
        if (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') o += c;
        else { char b[4]; snprintf(b, sizeof b, "%%%02X", (uint8_t)c); o += b; }
    }
    return o;
}

// /songs -> {"on":-1,"pos":0,"max":..,"shows":[{"i":0,"n":..,"len":..,"name":"Slammin"},...]}
struct Show { int i; String name; };
static Show shows[16];
static int  nShows = 0;
static int  playing = -1;     // BOX slot playing, -1 = none
static long posMs = 0;

static bool readSongs() {
    String j;
    if (boxGet("/songs", &j) != 200) return false;
    int k = j.indexOf("\"on\":");
    playing = k >= 0 ? j.substring(k + 5).toInt() : -1;
    k = j.indexOf("\"pos\":");
    posMs = k >= 0 ? j.substring(k + 6).toInt() : 0;
    nShows = 0;
    int from = j.indexOf("\"shows\"");
    while (from >= 0 && nShows < 16) {
        int a = j.indexOf("{\"i\":", from);
        if (a < 0) break;
        int n = j.indexOf("\"name\":\"", a);
        if (n < 0) break;
        int e = j.indexOf('"', n + 8);
        if (e < 0) break;
        shows[nShows].i = j.substring(a + 5).toInt();
        shows[nShows].name = j.substring(n + 8, e);
        nShows++;
        from = e;
    }
    return true;
}

static int findShow(const String& name) {     // index into shows[], -1 = not on the BOX
    for (int k = 0; k < nShows; k++) if (shows[k].name.equalsIgnoreCase(name)) return k;
    return -1;
}

static int  sel = -1;                         // index into shows[] for "next"
static int  pausedSlot = -1;
static long pausedPos = 0;

static bool play(int k, long from = 0) {
    // from= resumes partway in; BOX firmware without it starts at the top
    String p = "/song/play?i=" + String(shows[k].i);
    if (from > 0) p += "&from=" + String(from);
    return boxGet(p) == 200;
}

static void playPause(const String& name) {
    int k = findShow(name);
    if (k < 0) { lastMsg = name + " is not on the BOX"; flash(255, 0, 0); return; }
    sel = k;
    if (playing >= 0 && playing != shows[k].i) {          // another show: switch to this one
        boxGet("/song/stop");
        pausedSlot = -1;
        if (play(k)) { lastMsg = "playing " + name; flash(0, 255, 0); }
        else { lastMsg = "BOX would not play " + name; flash(255, 0, 0); }
        return;
    }
    if (playing >= 0) {                                   // this show: pause it
        pausedSlot = playing; pausedPos = posMs;
        boxGet("/song/stop");
        lastMsg = "paused " + name; flash(255, 160, 0);
        return;
    }
    long from = (pausedSlot == shows[k].i) ? pausedPos : 0;
    pausedSlot = -1;
    if (play(k, from)) { lastMsg = "playing " + name; flash(0, 255, 0); }
    else { lastMsg = "BOX would not play " + name; flash(255, 0, 0); }
}

static void doButton(uint8_t b) {
    if (WiFi.status() != WL_CONNECTED) { lastMsg = "not on the hall Wi-Fi"; flash(255, 0, 0, 2000); return; }
    if (!readSongs()) { lastMsg = "BOX not answering"; flash(255, 0, 0, 2000); return; }
    if (nShows == 0) { lastMsg = "the BOX has no shows"; flash(255, 0, 0); return; }
    if (sel < 0 || sel >= nShows) sel = 0;
    for (int k = 0; k < nShows; k++) if (shows[k].i == playing) sel = k;
    switch (b) {
        case 0: playPause(showA); break;
        case 1: playPause(showB); break;
        case 2: {
            pausedSlot = -1;
            sel = (sel + 1) % nShows;
            if (playing >= 0) { boxGet("/song/stop"); play(sel); }
            else play(sel);
            lastMsg = "playing " + shows[sel].name; flash(0, 120, 255);
            break;
        }
        case 3:
            pausedSlot = -1;
            boxGet("/song/stop");
            boxGet("/seqstop");
            lastMsg = "stopped"; flash(255, 0, 0, 600);
            break;
    }
}

static QueueHandle_t q;

static void worker(void*) {
    uint8_t b;
    uint32_t lastTry = 0;
    for (;;) {
        if (xQueueReceive(q, &b, pdMS_TO_TICKS(1000)) == pdTRUE) doButton(b);
        // keep trying the hall Wi-Fi every 20 s while it's down
        if (hall_enabled() && WiFi.status() != WL_CONNECTED && millis() - lastTry > 20000) {
            lastTry = millis();
            WiFi.disconnect();
            WiFi.begin(ssid.c_str(), wpass.c_str());
        }
    }
}

void hall_press(uint8_t btn) {
    if (!hall_enabled() || btn > 3 || !q) return;
    xQueueSend(q, &btn, 0);
}

// ---- page ----
static String esc(const String& s) {
    String o;
    for (char c : s) {
        if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;"; else if (c == '"') o += "&quot;"; else o += c;
    }
    return o;
}

static void handlePage() {
    bool up = WiFi.status() == WL_CONNECTED;
    String h = F("<!DOCTYPE html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
                 "<title>Hall BOX</title><style>body{font-family:sans-serif;max-width:28em;margin:1em auto;padding:0 1em}"
                 "label{display:block;margin:.7em 0 .2em}input[type=text],input[type=password]{width:100%;padding:.5em;box-sizing:border-box}"
                 "button{margin-top:1em;padding:.7em 1.4em;font-size:1em}.s{background:#eee;padding:.6em;border-radius:6px}</style></head><body>"
                 "<h2>Hall BOX link</h2>");
    h += "<p class=s>Hall Wi-Fi: <b>" + String(up ? "connected, " + WiFi.localIP().toString() : (ssid.length() ? "not connected" : "not set")) +
         "</b><br>Last tap: " + esc(lastMsg) + "<br>Firmware " FW_VERSION "</p>";
    h += "<form method=post action='/hall/save'>";
    h += String("<label><input type=checkbox name=on value=1") + (on ? " checked" : "") + "> Pedal drives the BOX</label>";
    h += "<label>Hall Wi-Fi name</label><input type=text name=ssid value=\"" + esc(ssid) + "\">";
    h += "<label>Wi-Fi password (leave blank to keep)</label><input type=password name=wpass>";
    h += "<label>BOX address</label><input type=text name=host value=\"" + esc(boxHost) + "\">";
    h += "<label>BOX IP if the address isn't found</label><input type=text name=ip value=\"" + esc(boxIp) + "\">";
    h += "<label>Button 1 plays</label><input type=text name=a value=\"" + esc(showA) + "\">";
    h += "<label>Button 2 plays</label><input type=text name=b value=\"" + esc(showB) + "\">";
    h += F("<p>Button 3 = next show, button 4 = stop everything.</p><button>Save</button></form>"
           "<p><a href='/'>Pedal settings</a></p></body></html>");
    web->send(200, "text/html", h);
}

static void handleSave() {
    on = web->hasArg("on");
    if (web->hasArg("ssid")) ssid = web->arg("ssid");
    if (web->hasArg("wpass") && web->arg("wpass").length()) wpass = web->arg("wpass");
    if (web->hasArg("host") && web->arg("host").length()) boxHost = web->arg("host");
    if (web->hasArg("ip")) boxIp = web->arg("ip");
    if (web->hasArg("a")) showA = web->arg("a");
    if (web->hasArg("b")) showB = web->arg("b");
    ssid.trim(); boxHost.trim(); boxIp.trim(); showA.trim(); showB.trim();
    save();
    boxAddr = IPAddress();
    WiFi.disconnect();
    if (hall_enabled()) WiFi.begin(ssid.c_str(), wpass.c_str());
    web->sendHeader("Location", "/hall", true);
    web->send(303, "text/plain", "");
}

void hall_init(WebServer& w) {
    web = &w;
    load();
    WiFi.persistent(false);
    WiFi.setAutoReconnect(true);
    if (hall_enabled()) WiFi.begin(ssid.c_str(), wpass.c_str());
    q = xQueueCreate(8, 1);
    xTaskCreatePinnedToCore(worker, "hall", 8192, nullptr, 1, nullptr, 0);
    web->on("/hall", handlePage);
    web->on("/hall/save", HTTP_POST, handleSave);
}
