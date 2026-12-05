// Hall BOX link — see hallbox.h.
#include "hallbox.h"
#if __has_include("version.h")
#include "version.h"
#endif
#include <WiFi.h>
#include <ESPmDNS.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <Update.h>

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
static String showC   = "Hard Swells";
static int    ledPin  = 13;                    // WS2812 data pin (found with "find the lights")
static int    ledCount = 4;
static int8_t plainPin[4] = {-1, -1, -1, -1};  // plain LEDs, one pin per light (-1 = WS2812 mode)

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
    showC   = p.getString("c", showC);
    ledPin  = p.getInt("lpin", 13);
    ledCount = p.getInt("lcnt", 4);
    for (int i = 0; i < 4; i++) plainPin[i] = p.getChar(("pp" + String(i)).c_str(), -1);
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
    p.putString("c", showC);
    p.putInt("lpin", ledPin);
    p.putInt("lcnt", ledCount);
    for (int i = 0; i < 4; i++) p.putChar(("pp" + String(i)).c_str(), plainPin[i]);
    p.end();
}

bool hall_enabled() { return on && ssid.length() > 0; }

// ---- status shown on the page ----
static volatile bool updating = false;         // a firmware install is running (lights purple)
static char lastBuf[64] = "no taps yet";
struct LastMsg {   // plain buffer: read by the page/serial while the worker writes it
    LastMsg& operator=(const String& v) { strlcpy(lastBuf, v.c_str(), sizeof lastBuf); return *this; }
    LastMsg& operator=(const char* v) { strlcpy(lastBuf, v, sizeof lastBuf); return *this; }
} lastMsg;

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
static volatile uint32_t tapAt[4] = {};       // white flash on the tapped light
static volatile uint32_t errAt[4] = {};       // red on the tapped light after a failure
static volatile int playingNow = -1;          // BOX slot, kept fresh by the worker
static volatile bool boxOk = false;
static volatile int litLight = -1;            // which light shows "playing" (0..2), -1 = none

static void refreshLit() {                    // worker only: shows[] belongs to this task
    int lit = -1;
    for (int j = 0; j < nShows; j++) if (shows[j].i == playingNow) {
        lit = shows[j].name.equalsIgnoreCase(showA) ? 0 : shows[j].name.equalsIgnoreCase(showB) ? 1 :
              -1;
    }
    litLight = lit;
}

static bool play(int k) { return boxGet("/song/play?i=" + String(shows[k].i)) == 200; }

static void startStop(const String& name, uint8_t btn) {
    int k = findShow(name);
    if (k < 0) { lastMsg = name + " is not on the BOX"; errAt[btn] = millis(); return; }
    sel = k;
    if (playing == shows[k].i) { boxGet("/song/stop"); lastMsg = "stopped " + name; return; }
    if (playing >= 0) boxGet("/song/stop");               // another show: switch to this one
    if (play(k)) lastMsg = "playing " + name;
    else { lastMsg = "BOX would not play " + name; errAt[btn] = millis(); }
}

// Yes / no cues: single strikes on the BOX (/play?o=&v=, outputs 1-based) and servo shakers (/servo/hit?ch=),
// sent straight away so they work over a running show. ms = time from the tap.
struct Cue { uint16_t ms; int8_t out; int8_t servo; uint8_t vel; };
// YES: high ticks (hi-hat 61, rim 59, wood block 64) rising, maracas (servo 1) + fast shaker (servo 3) rattling under
static const Cue YES[] = {
    {0, 61, -1, 110}, {0, -1, 1, 110}, {0, -1, 3, 100},
    {90, 59, -1, 110}, {180, 61, -1, 115}, {180, -1, 3, 110},
    {270, 64, -1, 120}, {360, 61, -1, 120}, {360, -1, 1, 120}, {360, -1, 3, 120},
    {450, 59, -1, 125}, {540, 64, -1, 127}, {540, 61, -1, 127}, {540, -1, 3, 127},
};
// NO: low kick (25) + deep tom (26), then again softer
static const Cue NO[] = {
    {0, 25, -1, 127}, {10, 26, -1, 127},
    {380, 25, -1, 105}, {390, 26, -1, 100},
};
static void playCue(const Cue* c, size_t n) {
    uint32_t t0 = millis();
    for (size_t k = 0; k < n; k++) {
        int32_t wait = (int32_t)(t0 + c[k].ms - millis());
        if (wait > 0) vTaskDelay(pdMS_TO_TICKS(wait));
        if (c[k].out > 0) boxGet("/play?o=" + String(c[k].out) + "&v=" + String(c[k].vel));
        else boxGet("/servo/hit?ch=" + String(c[k].servo) + "&v=" + String(c[k].vel));
    }
}

static void doButton(uint8_t b) {
    tapAt[b] = millis();
    if (WiFi.status() != WL_CONNECTED) { lastMsg = "not on the hall Wi-Fi"; errAt[b] = millis(); return; }
    if (b == 2) { playCue(YES, sizeof YES / sizeof YES[0]); lastMsg = "yes"; return; }
    if (b == 3) { playCue(NO, sizeof NO / sizeof NO[0]); lastMsg = "no"; return; }
    if (!readSongs()) { lastMsg = "BOX not answering"; errAt[b] = millis(); boxOk = false; return; }
    if (nShows == 0) { lastMsg = "the BOX has no shows"; errAt[b] = millis(); return; }
    if (sel < 0 || sel >= nShows) sel = 0;
    for (int k = 0; k < nShows; k++) if (shows[k].i == playing) sel = k;
    switch (b) {
        case 0: startStop(showA, 0); break;
        case 1: startStop(showB, 1); break;
    }
    if (readSongs()) { playingNow = playing; boxOk = true; }
    refreshLit();
}

static QueueHandle_t q;

static void worker(void*) {
    uint8_t b;
    uint32_t lastTry = 0;
    for (;;) {
        if (xQueueReceive(q, &b, pdMS_TO_TICKS(2000)) == pdTRUE) doButton(b);
        else if (hall_enabled() && WiFi.status() == WL_CONNECTED) {
            boxOk = readSongs();
            playingNow = boxOk ? playing : -1;
            refreshLit();
        }
        // keep trying the hall Wi-Fi every 20 s while it's down
        if (hall_enabled() && WiFi.status() != WL_CONNECTED && millis() - lastTry > 20000) {
            lastTry = millis();
            WiFi.disconnect();
            WiFi.begin(ssid.c_str(), wpass.c_str());
        }
    }
}

// Four lights, one over each button.
//   no hall Wi-Fi: all red  |  BOX not answering: all amber  |  ready: 1-2 blue, 3 green (yes), 4 red (no)
//   light 1/2 green = Run Rudolph Run / Freak Out playing
//   a tap flashes that light white; a failed tap turns it red for 1.5 s
bool hall_lights(uint32_t c[4]) {
    if (updating) { for (int i = 0; i < 4; i++) c[i] = 0x8000ff; return true; }   // purple = installing
    if (!hall_enabled()) return false;
    uint32_t now = millis();
    bool up = WiFi.status() == WL_CONNECTED;
    uint32_t base = !up ? 0xff0000 : !boxOk ? 0xff6000 : 0x0000ff;
    for (int i = 0; i < 4; i++) c[i] = base;
    if (up && boxOk) {
        c[2] = 0x00ff00;                      // yes
        c[3] = 0xff0000;                      // no
        if (litLight >= 0) c[litLight] = 0x00ff00;
    }
    for (int i = 0; i < 4; i++) {
        if (errAt[i] && now - errAt[i] < 1500) c[i] = 0xff0000;
        else if (tapAt[i] && now - tapAt[i] < 150) c[i] = 0xffffff;
    }
    return true;
}

int  hall_led_pin()   { return ledPin; }
int  hall_led_count() { return ledCount; }
int  hall_plain_pin(int i) { return (i >= 0 && i < 4) ? plainPin[i] : -1; }
static volatile bool scanReq = false;
static char scanBuf[160] = "";
bool hall_take_scan() { bool r = scanReq; scanReq = false; return r; }
void hall_scan_result(int neoPin, const int8_t plain[4], const char* text) {
    strlcpy(scanBuf, text, sizeof scanBuf);
    if (neoPin >= 0) { ledPin = neoPin; for (int i = 0; i < 4; i++) plainPin[i] = -1; }
    else {
        bool any = false;
        for (int i = 0; i < 4; i++) any |= plain[i] >= 0;
        if (any) for (int i = 0; i < 4; i++) plainPin[i] = plain[i];
    }
    save();
}

// USB serial: "wifi<TAB>ssid<TAB>password", "status", "findlights", "lights"
void hall_command(String line, Print& out) {
    line.trim();
    if (line.startsWith("wifi\t")) {
        int t = line.indexOf('\t', 5);
        if (t < 0) { out.println("usage: wifi<TAB>name<TAB>password"); return; }
        ssid = line.substring(5, t); wpass = line.substring(t + 1);
        ssid.trim();
        on = true;
        save();
        WiFi.disconnect();
        WiFi.begin(ssid.c_str(), wpass.c_str());
        out.printf("saved hall Wi-Fi \"%s\", joining\n", ssid.c_str());
    } else if (line == "status") {
        bool up = WiFi.status() == WL_CONNECTED;
        out.printf("{\"fw\":\"%s\",\"on\":%d,\"ssid\":\"%s\",\"wifi\":%d,\"ip\":\"%s\",\"box\":%d,\"playing\":%d,\"last\":\"%s\"}\n",
                   FW_VERSION, on, ssid.c_str(), up, up ? WiFi.localIP().toString().c_str() : "",
                   (int)boxOk, (int)playingNow, lastBuf);
    } else if (line == "findlights") {
        scanReq = true;
        out.println("finding the lights: tap any button when they come on");
    } else if (line == "lights") {
        out.printf("light pin %d, count %d, plain %d %d %d %d, last search: %s\n", ledPin, ledCount,
                   plainPin[0], plainPin[1], plainPin[2], plainPin[3], scanBuf);
    } else if (line.length()) {
        out.println("commands: wifi<TAB>name<TAB>password | status | findlights | lights");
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
         "</b><br>Last tap: " + esc(String(lastBuf)) + "<br>Lights: pin " + String(ledPin) +
         (plainPin[0] >= 0 ? " (plain LEDs)" : "") + (scanBuf[0] ? String("<br>Last light search: ") + esc(String(scanBuf)) : String("")) +
         "</p><form method=post action='/hall/findlights'><button>Find the lights</button></form>"
         "<p>Find the lights tries every pin for about a minute. Tap any pedal button when the lights come on.</p>";
    h += F("<h3>Firmware</h3><p>This pedal: <b>" FW_VERSION "</b> &middot; newest: <b id=nv>checking...</b></p>"
           "<button id=il disabled onclick='inst()'>Install latest</button> "
           "<label>or upload a file <input type=file id=ff accept='.bin' onchange='send(this.files[0])'></label>"
           "<p id=us></p><script>"
           "const U='https://jobot101.github.io/Ragamuffin-Flasher/pedal/';"
           "fetch(U+'manifest.json?'+Date.now()).then(r=>r.json()).then(m=>{nv.textContent=m.version;il.disabled=false;"
           "if(m.version=='" FW_VERSION "')il.textContent='Install latest (already up to date)'}).catch(()=>nv.textContent='not reachable');"
           "function inst(){us.textContent='Downloading...';fetch(U+'pedal.bin?'+Date.now()).then(r=>r.blob()).then(send)"
           ".catch(()=>us.textContent='Download failed (is this phone on the internet?)')}"
           "function send(b){us.textContent='Installing... the lights turn purple; do not unplug';const f=new FormData();f.append('f',b,'pedal.bin');"
           "fetch('/update',{method:'POST',body:f}).then(r=>r.text()).then(t=>{us.textContent=t+' The pedal restarts; reload in 15 s.'})"
           ".catch(()=>us.textContent='Install failed')}"
           "</script>");
    h += "<form method=post action='/hall/save'>";
    h += String("<label><input type=checkbox name=on value=1") + (on ? " checked" : "") + "> Pedal drives the BOX</label>";
    h += "<label>Hall Wi-Fi name</label><input type=text name=ssid value=\"" + esc(ssid) + "\">";
    h += "<label>Wi-Fi password (leave blank to keep)</label><input type=password name=wpass>";
    h += "<label>BOX address</label><input type=text name=host value=\"" + esc(boxHost) + "\">";
    h += "<label>BOX IP if the address isn't found</label><input type=text name=ip value=\"" + esc(boxIp) + "\">";
    h += "<label>Button 1 plays</label><input type=text name=a value=\"" + esc(showA) + "\">";
    h += "<label>Button 2 plays</label><input type=text name=b value=\"" + esc(showB) + "\">";
    h += F("<p>Buttons 1 and 2: tap to start the show, tap again to stop. Button 3 = yes (high ticks and shakes), button 4 = no (low kick).</p><button>Save</button></form>"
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
    if (web->hasArg("c")) showC = web->arg("c");
    ssid.trim(); boxHost.trim(); boxIp.trim(); showA.trim(); showB.trim(); showC.trim();
    save();
    boxAddr = IPAddress();
    WiFi.disconnect();
    if (hall_enabled()) WiFi.begin(ssid.c_str(), wpass.c_str());
    web->sendHeader("Location", "/hall", true);
    web->send(303, "text/plain", "");
}

static void handleFind() {
    scanReq = true;
    web->sendHeader("Location", "/hall", true);
    web->send(303, "text/plain", "");
}

// Firmware over Wi-Fi, like the other hall boards:
//   page -> Install latest (the phone fetches pedal.bin from Pages and posts it here), or upload a file,
//   or from a computer:  curl -F "f=@pedal.bin" http://tribepedal.local/update
// Settings are kept (NVS isn't touched).
static void handleUpdateDone() {
    bool ok = !Update.hasError();
    String msg = ok ? String("Installed.") : String("Install failed: ") + Update.errorString();
    web->send(ok ? 200 : 500, "text/plain", msg);
    if (ok) { delay(500); ESP.restart(); }
    updating = false;
}
static void handleUpdateUpload() {
    HTTPUpload& u = web->upload();
    if (u.status == UPLOAD_FILE_START) { updating = true; Update.begin(UPDATE_SIZE_UNKNOWN); }
    else if (u.status == UPLOAD_FILE_WRITE) Update.write(u.buf, u.currentSize);
    else if (u.status == UPLOAD_FILE_END) Update.end(true);
    else if (u.status == UPLOAD_FILE_ABORTED) { Update.abort(); updating = false; }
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
    web->on("/hall/findlights", HTTP_POST, handleFind);
    web->on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
}
