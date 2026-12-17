// pads.cpp: a USB MIDI drum pad on the BOX's own USB-C port (owner, 2026-12-17: "its eight pads drive the drum
// machine when it is plugged in via usb"). The pad is the shop's 8-pad XIAO M0 (USB MIDI, notes 38-45 on ch 10),
// plugged in through a powered hub (the BOX does not power its USB port).
//
// With pads on (NVS "usbh", default 1) the USB port is a USB host, so USB serial to the PC is gone; updates go over
// WiFi. /pads?on=0 gives the serial port back after a restart.
//
// This file never touches a coil: a kept hit is one sendMsg(M_EXACT) and core 1 applies cap, heat, budget and mute.
//
// Crosstalk filter (from a recording of all 8 pads, 2026-12-17: 93 raw notes for ~56 real hits):
//   - a pad that went off less than RETRIG_MS ago is ignored (and the time still counts, so a burst stays one hit);
//   - a full-scale hit (127) waits XTALK_MS: if a softer hit lands on another pad within XTALK_MS either side, it was
//     crosstalk (pad 2's piezo hits 127 whenever a neighbour is struck) and is dropped;
//   - a hit softer than XTALK_REL of a (non-full-scale) hit on another pad within XTALK_MS is crosstalk too.
#include "chimes.h"
#include "usb/usb_host.h"

uint8_t padOn = 1;
uint8_t padNote[PAD_N] = {36, 37, 38, 39, 40, 41, 42, 43};   // Akai LPD8 mk2 program 1 (the XIAO pad: 44 42 40 38 39 41 43 45)
uint8_t padOut[PAD_N]  = {25, 26, 27, 28, 29, 30, 31, 32};
float   padBoost = 3.0f;
uint8_t padKnobCC[PAD_N] = {70, 71, 72, 73, 74, 75, 76, 77};  // LPD8 mk2 K1..K8
// Knob Kn raises pad n's strike: fully left = the output's full pulse, fully right = the output's own cap.
// Positions live in RAM only (a knob says where it is when it's turned); after a restart every pad is at full.
volatile uint8_t padKnob[PAD_N] = {0};
static volatile int lastCC = -1, lastCCVal = -1;

static constexpr uint32_t RETRIG_MS = 60, XTALK_MS = 25;
static constexpr float    XTALK_REL = 0.6f;

struct RawHit { uint32_t t; uint8_t note, vel; };
static QueueHandle_t hitQ = nullptr;            // USB client task -> pad task

static volatile bool     devUp = false;
static volatile uint32_t nRaw = 0, nFired = 0, nRetrig = 0, nXtalk = 0, nUnmapped = 0, nRefused = 0;
static volatile int      lastPad = -1, lastVel = 0, lastNote = -1, lastUnmapped = -1;
static volatile uint32_t lastHitMs = 0;
static char     devName[40] = "";
static uint16_t devVid = 0, devPid = 0;

// ---------------- USB host ----------------
static usb_host_client_handle_t client = nullptr;
static usb_device_handle_t dev = nullptr;
static usb_transfer_t* xfer = nullptr;
static uint8_t devAddr = 0, midiIf = 0xFF, inEp = 0;
static volatile bool newDev = false, devGone = false;
static volatile uint8_t pendAddr = 0;             // a pad plugged in while another is open: the newest wins
volatile int padLearn = -1;
volatile bool padReplug = false;                 // /pads?replug=1: power the USB port off and on (a replug)
static volatile uint32_t enumFailMs = 0;         // a hub or pad failed to start (from the ESP error log)
static int autoReplugs = 0;                      // >= 0: learning, the next hit sets padNote[padLearn]

static void clientCb(const usb_host_client_event_msg_t* ev, void*) {
  if (ev->event == USB_HOST_CLIENT_EVENT_NEW_DEV) {
    if (!dev) { devAddr = ev->new_dev.address; newDev = true; }
    else pendAddr = ev->new_dev.address;
  }
  else if (ev->event == USB_HOST_CLIENT_EVENT_DEV_GONE) { if (dev && ev->dev_gone.dev_hdl == dev) devGone = true; }
}

static void inDone(usb_transfer_t* t) {          // runs in the client task (usb_host_client_handle_events)
  if (t->status == USB_TRANSFER_STATUS_COMPLETED) {
    uint32_t now = millis();
    for (int i = 0; i + 3 < t->actual_num_bytes; i += 4) {     // USB-MIDI event packets: CIN, status, d1, d2
      const uint8_t* p = t->data_buffer + i;
      if ((p[0] & 0x0F) == 0x9 && (p[1] & 0xF0) == 0x90 && p[3] > 0) {
        RawHit h = {now, (uint8_t)(p[2] & 0x7F), (uint8_t)(p[3] & 0x7F)};
        nRaw++;
        xQueueSend(hitQ, &h, 0);
      } else if ((p[0] & 0x0F) == 0xB && (p[1] & 0xF0) == 0xB0) {
        lastCC = p[2] & 0x7F; lastCCVal = p[3] & 0x7F;
        for (int k = 0; k < PAD_N; k++) if (padKnobCC[k] == lastCC) padKnob[k] = (uint8_t)lastCCVal;
      }
    }
  }
  if (t->status == USB_TRANSFER_STATUS_NO_DEVICE) devGone = true;   // the pad went away (the DEV_GONE event can lag or not come)
  if (devUp && !devGone && t->status != USB_TRANSFER_STATUS_NO_DEVICE && t->status != USB_TRANSFER_STATUS_CANCELED)
    usb_host_transfer_submit(t);
}

static void closeDev() {
  devUp = false;
  if (dev) {
    if (midiIf != 0xFF) usb_host_interface_release(client, dev, midiIf);
    usb_host_device_close(client, dev);
  }
  if (xfer) { usb_host_transfer_free(xfer); xfer = nullptr; }
  dev = nullptr; midiIf = 0xFF; inEp = 0;
}

static void strDesc(const usb_str_desc_t* s, char* out, size_t n) {
  out[0] = 0;
  if (!s) return;
  size_t k = 0;
  for (int i = 0; i < (s->bLength - 2) / 2 && k + 1 < n; i++) {
    uint16_t c = s->wData[i];
    out[k++] = (c >= 32 && c < 127 && c != '"' && c != '\\') ? (char)c : '?';
  }
  out[k] = 0;
}

// Find the MIDI streaming interface (class 1 audio, subclass 3) and its IN endpoint (bulk or interrupt).
static bool openDev() {
  if (usb_host_device_open(client, devAddr, &dev) != ESP_OK) { dev = nullptr; return false; }
  const usb_device_desc_t* dd = nullptr;
  usb_host_get_device_descriptor(dev, &dd);
  devVid = dd ? dd->idVendor : 0; devPid = dd ? dd->idProduct : 0;
  usb_device_info_t info;
  if (usb_host_device_info(dev, &info) == ESP_OK) strDesc(info.str_desc_product, devName, sizeof devName);
  const usb_config_desc_t* cd = nullptr;
  if (usb_host_get_active_config_descriptor(dev, &cd) != ESP_OK || !cd) { closeDev(); return false; }
  const uint8_t* b = (const uint8_t*)cd;
  int len = cd->wTotalLength, ifn = -1, alt = 0;
  uint16_t mps = 0;
  bool inMidi = false;
  for (int i = 0; i + 1 < len && b[i] >= 2; i += b[i]) {
    if (b[i + 1] == 0x04 && b[i] >= 9) {                       // interface
      inMidi = (b[i + 5] == 0x01 && b[i + 6] == 0x03);
      if (inMidi && ifn < 0) { ifn = b[i + 2]; alt = b[i + 3]; }
      else if (inMidi && b[i + 2] != ifn) inMidi = false;
    } else if (b[i + 1] == 0x05 && b[i] >= 7 && inMidi && !inEp) {   // endpoint
      uint8_t addr = b[i + 2], type = b[i + 3] & 0x03;
      if ((addr & 0x80) && (type == 2 || type == 3)) { inEp = addr; mps = b[i + 4] | (b[i + 5] << 8); }
    }
  }
  if (ifn < 0 || !inEp) { evlog("pads: USB device %04x:%04x \"%s\" has no MIDI input", devVid, devPid, devName); closeDev(); return false; }
  if (usb_host_interface_claim(client, dev, (uint8_t)ifn, (uint8_t)alt) != ESP_OK) { evlog("pads: MIDI interface claim failed"); closeDev(); return false; }
  midiIf = (uint8_t)ifn;
  if (!mps || mps > 512) mps = 64;
  if (usb_host_transfer_alloc(mps, 0, &xfer) != ESP_OK) { closeDev(); return false; }
  xfer->device_handle = dev; xfer->bEndpointAddress = inEp; xfer->callback = inDone; xfer->context = nullptr;
  xfer->num_bytes = mps;
  devUp = true;
  if (usb_host_transfer_submit(xfer) != ESP_OK) { evlog("pads: MIDI read failed to start"); closeDev(); return false; }
  evlog("pads: \"%s\" (%04x:%04x) connected", devName, devVid, devPid);
  autoReplugs = 0; enumFailMs = 0;
  return true;
}

static void usbLibTask(void*) {
  for (;;) {
    uint32_t flags = 0;
    usb_host_lib_handle_events(portMAX_DELAY, &flags);
    if (flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) usb_host_device_free_all();
  }
}

static void usbClientTask(void*) {
  usb_host_client_config_t cc = {};
  cc.is_synchronous = false;
  cc.max_num_event_msg = 5;
  cc.async.client_event_callback = clientCb;
  cc.async.callback_arg = nullptr;
  if (usb_host_client_register(&cc, &client) != ESP_OK) { evlog("pads: USB client register failed"); vTaskDelete(nullptr); }
  vTaskDelay(pdMS_TO_TICKS(1500));          // the port comes on once the BOX has settled (a hub there at boot failed)
  usb_host_lib_set_root_port_power(true);
  for (;;) {
    usb_host_client_handle_events(client, pdMS_TO_TICKS(50));
    bool autoGo = !dev && enumFailMs && millis() - enumFailMs > 1500 && autoReplugs < 3;
    if (padReplug || autoGo) {                       // a replug in software: port off, wait, port on
      if (padReplug) autoReplugs = 0; else autoReplugs++;
      padReplug = false; enumFailMs = 0;
      evlog("pads: USB replug%s", autoGo ? " (a device failed to start)" : "");
      if (dev) closeDev();
      usb_host_lib_set_root_port_power(false);
      vTaskDelay(pdMS_TO_TICKS(500));
      usb_host_lib_set_root_port_power(true);
    }
    if (devGone) {
      devGone = false;
      evlog("pads: \"%s\" unplugged", devName);
      closeDev();
    }
    if (pendAddr) {                                  // a new pad while one is open: drop the old one, open the new one
      uint8_t a = pendAddr; pendAddr = 0;
      if (dev) { evlog("pads: new USB device, leaving \"%s\"", devName); closeDev(); }
      devAddr = a; newDev = true;
    }
    if (newDev) { newDev = false; if (!dev) openDev(); }
  }
}

// ---------------- hits -> strikes ----------------
static int padOf(uint8_t note) {
  for (int p = 0; p < PAD_N; p++) if (padNote[p] && padNote[p] == note) return p;
  return -1;
}

static void strike(int p, uint8_t vel) {
  int o = padOut[p];
  lastPad = p; lastVel = vel; lastHitMs = millis();
  if (o < 1 || o > MAX_OUT || outs[o - 1].kind == K_OFF) { nRefused++; return; }
  const OutCfg& c = outs[o - 1];
  float s = vel * padBoost / 127.0f;
  if (s > 1.0f) s = 1.0f;
  uint32_t mn = c.minUs, fu = c.fullUs < c.minUs ? c.minUs : c.fullUs;
  uint32_t cap = c.capUs < fu ? fu : c.capUs;
  uint32_t top = fu + (uint32_t)((cap - fu) * (padKnob[p] / 127.0f) + 0.5f);   // knob Kp: full .. the output's cap
  uint32_t us = mn + (uint32_t)((top - mn) * s + 0.5f);
  sendMsg(M_EXACT, (uint8_t)(o - 1), vel, us);   // core 1 clamps to the output's cap and applies every limit
  nFired++;
}

static constexpr int RECENT = 24;
static RawHit recent[RECENT];                    // last raw hits on mapped pads (crosstalk window)
static int recentN = 0;
static RawHit held[PAD_N]; static bool isHeld[PAD_N];
static uint32_t lastRawMs[PAD_N];

static bool softerOtherNear(int p, uint32_t t, uint8_t vel, bool full) {
  for (int i = 0; i < recentN; i++) {
    const RawHit& r = recent[i];
    int q = padOf(r.note);
    if (q < 0 || q == p || r.vel >= 127) continue;
    uint32_t d = r.t > t ? r.t - t : t - r.t;
    if (d > XTALK_MS) continue;
    if (full) return true;                                     // a 127 next to a real (softer) hit = crosstalk
    if (vel < XTALK_REL * r.vel) return true;                  // much softer than a neighbour = crosstalk
  }
  return false;
}

static uint32_t learnLastMs = 0;
static void handleRaw(const RawHit& h) {
  lastNote = h.note;
  if (padLearn >= 0 && padLearn < PAD_N) {          // learning: each new note (one per hit) is the next pad's note
    if (h.t - learnLastMs < 150) return;            // the rest of the same hit (crosstalk)
    for (int q = 0; q < padLearn; q++) if (padNote[q] == h.note) return;   // a pad already learned
    learnLastMs = h.t;
    padNote[padLearn] = h.note;
    lastPad = padLearn; lastVel = h.vel; lastHitMs = millis();
    evlog("pads: pad %d = note %d", padLearn + 1, h.note);
    if (++padLearn >= PAD_N) { padLearn = -1; memset(lastRawMs, 0, sizeof lastRawMs); evlog(savePads() ? "pads: learned, saved" : "pads: learned, NOT saved"); }
    return;
  }
  int p = padOf(h.note);
  if (p < 0) { nUnmapped++; lastUnmapped = h.note; return; }
  if (recentN == RECENT) { memmove(recent, recent + 1, sizeof(RawHit) * (RECENT - 1)); recentN--; }
  recent[recentN++] = h;
  if (lastRawMs[p] && h.t - lastRawMs[p] < RETRIG_MS) { lastRawMs[p] = h.t; nRetrig++; return; }
  lastRawMs[p] = h.t;
  if (h.vel >= 127) { held[p] = h; isHeld[p] = true; return; }  // decided after XTALK_MS
  if (softerOtherNear(p, h.t, h.vel, false)) { nXtalk++; return; }
  strike(p, h.vel);
}

static void padTask(void*) {
  RawHit batch[16];
  for (;;) {
    int n = 0;
    if (xQueueReceive(hitQ, &batch[0], pdMS_TO_TICKS(5)) == pdTRUE) {
      n = 1;
      while (n < 16 && xQueueReceive(hitQ, &batch[n], 0) == pdTRUE) n++;
      // one USB packet can carry a real hit and its crosstalk: louder (but not full-scale) hits first
      for (int i = 1; i < n; i++) for (int j = i; j > 0; j--) {
        int a = batch[j - 1].vel >= 127 ? -1 : batch[j - 1].vel, b = batch[j].vel >= 127 ? -1 : batch[j].vel;
        if (b > a) { RawHit t = batch[j]; batch[j] = batch[j - 1]; batch[j - 1] = t; } else break;
      }
      for (int i = 0; i < n; i++) handleRaw(batch[i]);
    }
    uint32_t now = millis();
    for (int p = 0; p < PAD_N; p++) {
      if (!isHeld[p] || now - held[p].t < XTALK_MS) continue;
      isHeld[p] = false;
      if (softerOtherNear(p, held[p].t, 127, true)) nXtalk++;
      else strike(p, 127);
    }
  }
}

// The USB host library reports a device it can't take (bad descriptor, too big, no power...) only as an ESP_LOGE
// line on the console, which isn't there with pads on: copy error lines into the BOX log (/status log).
static vprintf_like_t oldLog = nullptr;
static int logHook(const char* fmt, va_list ap) {
  char b[120];
  va_list ap2; va_copy(ap2, ap);
  int n = vsnprintf(b, sizeof b, fmt, ap2);
  va_end(ap2);
  if (n > 0 && b[0] == 'E' && (strstr(b, "ENUM") || strstr(b, "EXT_HUB") || strstr(b, "HUB"))) enumFailMs = millis();
  if (n > 0 && b[0] == 'E') {
    static uint32_t lastMs = 0, burst = 0;
    uint32_t now = millis();
    if (now - lastMs > 2000) burst = 0;
    lastMs = now;
    if (++burst <= 8) {
      char* e = b + strlen(b);
      while (e > b && (e[-1] == '\n' || e[-1] == '\r')) *--e = 0;
      char* m = strstr(b, ") ");
      evlog("esp: %s", m ? m + 2 : b);
    }
  }
  return oldLog ? oldLog(fmt, ap) : 0;
}

void padsInit() {
  if (!padOn) { evlog("pads: off (USB is serial)"); return; }
  hitQ = xQueueCreate(64, sizeof(RawHit));
  oldLog = esp_log_set_vprintf(logHook);
  Serial.setTxTimeoutMs(0);          // the port is the pads' now: never wait on a USB serial that isn't there
  usb_host_config_t hc = {};
  hc.skip_phy_setup = false;
  hc.root_port_unpowered = true;                    // powered by the client task 1.5 s later
  hc.intr_flags = ESP_INTR_FLAG_LEVEL1;
  esp_err_t e = usb_host_install(&hc);
  if (e != ESP_OK) { evlog("pads: USB host start failed (%d)", (int)e); return; }
  xTaskCreatePinnedToCore(usbLibTask, "usbh", 4096, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(usbClientTask, "usbc", 4096, nullptr, 2, nullptr, 0);
  xTaskCreatePinnedToCore(padTask, "pads", 4096, nullptr, 2, nullptr, 0);
  evlog("pads: USB host on, waiting for a MIDI pad");
}

String padsJson() {
  char b[900];
  int k = snprintf(b, sizeof b,
    "{\"on\":%d,\"connected\":%d,\"device\":\"%s\",\"vid\":%u,\"pid\":%u,\"boost\":%.2f,"
    "\"learn\":%d,\"raw\":%lu,\"fired\":%lu,\"retrig\":%lu,\"xtalk\":%lu,\"unmapped\":%lu,\"refused\":%lu,"
    "\"cc\":%d,\"ccval\":%d,\"last\":{\"pad\":%d,\"vel\":%d,\"note\":%d,\"ago\":%ld,\"unmappedNote\":%d},\"notes\":[",
    (int)padOn, (int)devUp, devName, devVid, devPid, (double)padBoost, padLearn >= 0 ? padLearn + 1 : 0,
    (unsigned long)nRaw, (unsigned long)nFired, (unsigned long)nRetrig, (unsigned long)nXtalk,
    (unsigned long)nUnmapped, (unsigned long)nRefused, (int)lastCC, (int)lastCCVal,
    lastPad >= 0 ? lastPad + 1 : 0, (int)lastVel, (int)lastNote, lastHitMs ? (long)(millis() - lastHitMs) : -1L,
    (int)lastUnmapped);
  for (int p = 0; p < PAD_N; p++) k += snprintf(b + k, sizeof b - k, "%s%u", p ? "," : "", padNote[p]);
  k += snprintf(b + k, sizeof b - k, "],\"knobs\":[");
  for (int p = 0; p < PAD_N; p++) k += snprintf(b + k, sizeof b - k, "%s%u", p ? "," : "", padKnob[p]);
  k += snprintf(b + k, sizeof b - k, "],\"kcc\":[");
  for (int p = 0; p < PAD_N; p++) k += snprintf(b + k, sizeof b - k, "%s%u", p ? "," : "", padKnobCC[p]);
  k += snprintf(b + k, sizeof b - k, "],\"outs\":[");
  for (int p = 0; p < PAD_N; p++) k += snprintf(b + k, sizeof b - k, "%s%u", p ? "," : "", padOut[p]);
  snprintf(b + k, sizeof b - k, "]}");
  return String(b);
}

// ---------------- /padpage: the phone page for the pads ----------------
const char PADS_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,maximum-scale=1">
<title>Hall Drum Pads</title>
<style>
:root{--red:#c62b29;--yel:#fdcd09;--blue:#60b6e5;--grn:#8dad3e;--ink:#060709;--paper:#fff}
*{box-sizing:border-box;-webkit-tap-highlight-color:transparent}
body{margin:0;background:var(--paper);color:var(--ink);font:18px/1.3 system-ui,-apple-system,Segoe UI,Roboto,sans-serif}
main{max-width:520px;margin:0 auto;padding:14px 16px 28px}
h1{font-size:26px;margin:4px 0 2px}
#st{margin:0 0 14px;min-height:1.3em}
#st b{padding:2px 8px;border:2px solid var(--ink);border-radius:8px}
.ok{background:var(--grn)}.no{background:var(--yel)}
.pads{display:grid;grid-template-columns:1fr 1fr;gap:10px}
.pad{border:3px solid var(--ink);border-radius:14px;padding:10px 12px;transition:background .25s}
.pad.hit{background:var(--red);color:#fff;transition:none}
.pad b{font-size:20px}.pad small{display:block;font-size:14px;margin:2px 0 6px}
.pad select{width:100%;font:inherit;font-size:17px;padding:6px;border:2px solid var(--ink);border-radius:8px;background:#fff}
label{display:block;margin:18px 0 6px;font-weight:700}
input[type=range]{width:100%}
p.note{font-size:15px}
a{color:var(--ink);display:block;text-align:center;margin-top:22px;font-size:16px}
#learn{display:block;width:100%;margin:12px 0 0;border:3px solid var(--ink);border-radius:14px;background:var(--yel);font:inherit;font-weight:700;font-size:19px;padding:12px}
#learn.on{background:var(--red);color:#fff}
#replug{display:block;width:100%;margin:10px 0 0;border:3px solid var(--ink);border-radius:14px;background:var(--blue);font:inherit;font-weight:700;font-size:19px;padding:12px}
.pad .kn{display:block;font-size:14px;margin-top:6px}
</style></head><body><main>
<h1>Drum pads</h1>
<div id="st">…</div>
<div class="pads" id="pads"></div>
<button id="learn">Learn pads</button>
<button id="replug">Replug USB</button>
<p class="note">Plugged in a different pad? Tap Learn pads, then hit pads 1 to 8 once each, in order.</p>
<label>Pad strength <span id="bv"></span></label>
<input type="range" id="boost" min="1" max="8" step="0.5">
<p class="note">Knob K1–K8 sets how hard pad 1–8 strikes: fully left = the output's full pulse, fully right = its cap.
After a restart every pad is back at full until its knob is turned.</p>
<p class="note">Strength multiplies each hit before it becomes a strike: higher = harder strikes from soft hits. Every
strike still stops at the output's own cap.</p>
<p class="note" id="cnt"></p>
<a href="/">Back to the drums</a>
</main><script>
const $=i=>document.getElementById(i);let outs=[],S=null,built=false,nk='',lastAgo=-1,lastPad=0;
function opts(sel){let h='<option value="0">— nothing —</option>';outs.forEach((o,i)=>{if(o.k)h+=`<option value="${i+1}">${i+1}${o.n?' · '+o.n:''}</option>`});return h}
function build(){let h='';for(let p=0;p<8;p++)h+=`<div class="pad" id="p${p}"><b>Pad ${p+1}</b><small>note ${S.notes[p]}</small><select id="s${p}">${opts()}</select><span class="kn" id="k${p}"></span></div>`;
 $('pads').innerHTML=h;for(let p=0;p<8;p++){const s=$('s'+p);s.value=S.outs[p];
  if(s.value!=String(S.outs[p])){s.insertAdjacentHTML('beforeend',`<option value="${S.outs[p]}">${S.outs[p]} (off)</option>`);s.value=S.outs[p]}
  s.onchange=()=>fetch(`/pads?o${p+1}=${s.value}`)}
 $('boost').value=S.boost;$('bv').textContent='×'+S.boost.toFixed(1);built=true}
$('boost').oninput=e=>$('bv').textContent='×'+(+e.target.value).toFixed(1);
$('boost').onchange=e=>fetch('/pads?boost='+e.target.value);
$('replug').onclick=()=>fetch('/pads?replug=1');
$('learn').onclick=()=>fetch('/pads?learn='+(S&&S.learn?0:1));
async function tick(){try{S=await (await fetch('/pads')).json();
 if(S.notes.join()!=nk){nk=S.notes.join();built=false}
 if(!built){outs=(await (await fetch('/outs')).json()).outs;build()}
 $('st').innerHTML=!S.on?'<b class="no">Pads off</b> USB is a serial port':S.connected?`<b class="ok">Connected</b> ${S.device||'MIDI pad'}`:'<b class="no">No pad</b> plug the pad in through the powered hub';
 for(let p=0;p<8;p++){const o=outs[S.outs[p]-1],e=$('k'+p);if(!e)continue;if(!o||!o.k){e.textContent='';continue}
  const fu=o.fu/1000,c=Math.max(o.c/1000,fu),t=fu+(c-fu)*S.knobs[p]/127;e.textContent=`K${p+1}: ${t.toFixed(0)} ms (${fu.toFixed(0)}–${c.toFixed(0)})`}
 const L=$('learn');L.classList.toggle('on',!!S.learn);L.textContent=S.learn?`Hit pad ${S.learn} now (tap to stop)`:'Learn pads';
 $('cnt').textContent=`${S.fired} strikes · ${S.xtalk} crosstalk and ${S.retrig} double hits ignored${S.unmapped?` · ${S.unmapped} unknown notes (last ${S.last.unmappedNote})`:''}`;
 const a=S.last.ago;if(S.last.pad&&a>=0&&a<600&&(S.last.pad!=lastPad||a<lastAgo)){const d=$('p'+(S.last.pad-1));d.classList.add('hit');setTimeout(()=>d.classList.remove('hit'),120)}
 lastAgo=a;lastPad=S.last.pad}catch(e){$('st').textContent='BOX not answering'}setTimeout(tick,300)}
tick();
</script></body></html>)HTML";
