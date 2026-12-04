// show.cpp: whole songs ("shows") kept on the FAT partition, so the full show plays from the BOX with no PC.
// Core 0 only. Files /show0.bin .. /show15.bin: a ShowHdr, then ShowEv[n] sorted by time.
// Upload format (POST /song?name=..., text/plain body), one hit per line, '#' starts a comment:
//     <time ms> <output 1-64> <velocity 1-127> [<exact pulse ms>]
// Outputs 65-96 are servo channels 0-31 on the servo board (servo.cpp); their pulse is ignored.
// With a pulse the hit is that exact length (bell articulations); without, the output's velocity curve.
// Flash is never touched while anything plays: uploads and deletes are refused then, and a show is read into
// showBuf (PSRAM) under the flash-write hold before core 1 is told to play it.
#include "chimes.h"
#include <FFat.h>
#include <algorithm>

namespace {
struct Info { bool used; char name[32]; uint32_t n, lenMs; };
Info idx[SHOW_SLOTS];
int  loaded = -1;                  // the slot whose events are in showBuf
SemaphoreHandle_t mux = nullptr;
bool fat = false;

void path(char* p, size_t n, int slot) { snprintf(p, n, "/show%d.bin", slot); }
void lock()   { if (mux) xSemaphoreTake(mux, portMAX_DELAY); }
void unlock() { if (mux) xSemaphoreGive(mux); }
bool busyPlaying() { return showOn >= 0 || seqSlot >= 0 || demoSong != 0; }

// core 1 lets go of showBuf: showReady false stops a playing show within one pass
bool releaseBuf() {
  showReady = false;
  if (showOn >= 0) sendMsg(M_SHOW, 255, 0, 0);
  for (int k = 0; k < 60 && showOn >= 0; k++) vTaskDelay(pdMS_TO_TICKS(5));
  return showOn < 0;
}

bool readHdr(File& f, ShowHdr& h) {
  if (f.read((uint8_t*)&h, sizeof h) != sizeof h) return false;
  if (memcmp(h.magic, "RSH1", 4) || h.n == 0 || h.n > SHOW_MAX_EV) return false;
  if (f.size() != sizeof h + (size_t)h.n * sizeof(ShowEv)) return false;
  h.name[31] = 0;
  return true;
}

void cleanName(char* dst, size_t n, const char* src) {   // printable, no quotes or slashes, trimmed
  size_t k = 0;
  for (; *src && k + 1 < n; src++) {
    char c = *src;
    if (c < 0x20 || c > 0x7E || c == '"' || c == '\\' || c == '/' || c == '<' || c == '>') continue;
    if (c == ' ' && k == 0) continue;
    dst[k++] = c;
  }
  while (k && dst[k - 1] == ' ') k--;
  dst[k] = 0;
}
}  // namespace

void showsInit() {
  mux = xSemaphoreCreateMutex();
  showBuf = (ShowEv*)ps_malloc(SHOW_MAX_EV * sizeof(ShowEv));
  if (!showBuf) evlog("show: no PSRAM for the show buffer");
  fat = FFat.begin(false);           // config.cpp mounted it already (this only checks)
  if (!fat) { evlog("show: FAT not mounted, no shows"); return; }
  int found = 0;
  for (int s = 0; s < SHOW_SLOTS; s++) {
    idx[s].used = false;
    char p[16]; path(p, sizeof p, s);
    if (!FFat.exists(p)) continue;
    File f = FFat.open(p, "r");
    if (!f) continue;
    ShowHdr h;
    if (readHdr(f, h)) {
      idx[s].used = true; idx[s].n = h.n; idx[s].lenMs = h.lenMs;
      strlcpy(idx[s].name, h.name, sizeof idx[s].name);
      found++;
    } else evlog("show: %s is not a show file, ignored", p);
    f.close();
  }
  evlog("shows: %d on the BOX", found);
}

const char* showName(int s) { return (s >= 0 && s < SHOW_SLOTS && idx[s].used) ? idx[s].name : ""; }
uint32_t    showLen(int s)  { return (s >= 0 && s < SHOW_SLOTS && idx[s].used) ? idx[s].lenMs : 0; }

int showFind(const char* name) {
  char c[32]; cleanName(c, sizeof c, name);
  for (int s = 0; s < SHOW_SLOTS; s++) if (idx[s].used && !strcasecmp(idx[s].name, c)) return s;
  return -1;
}

void showStop() { sendMsg(M_SHOW, 255, 0, 0); }

bool showPlay(int slot, char* why, size_t wn) {
  if (slot < 0 || slot >= SHOW_SLOTS || !idx[slot].used) { snprintf(why, wn, "no such show"); return false; }
  if (!showBuf || !fat) { snprintf(why, wn, "no show storage"); return false; }
  if (muted || updating) { snprintf(why, wn, "muted: unmute first"); return false; }
  lock();
  if (seqSlot >= 0) sendMsg(M_SEQ, SEQ_NONE, 0, 0);
  if (demoSong) sendMsg(M_DEMO, 0, 0, 0);
  bool ok = releaseBuf();
  if (ok && loaded != slot) {
    loaded = -1;
    for (int k = 0; k < 40 && (seqSlot >= 0 || demoSong); k++) vTaskDelay(pdMS_TO_TICKS(5));
    if (!holdCoils(HOLD_WAIT_MS)) { ok = false; snprintf(why, wn, "coils not quiet, try again"); }
    else {
      char p[16]; path(p, sizeof p, slot);
      File f = FFat.open(p, "r");
      ShowHdr h;
      ok = f && readHdr(f, h) &&
           f.read((uint8_t*)showBuf, h.n * sizeof(ShowEv)) == h.n * sizeof(ShowEv);
      if (f) f.close();
      releaseCoils();
      if (ok) { showN = h.n; loaded = slot; }
      else snprintf(why, wn, "show file unreadable");
    }
  } else if (!ok) snprintf(why, wn, "the playing show didn't stop");
  if (ok) {
    showReady = true;
    sendMsg(M_SHOW, (uint8_t)slot, 0, 0);
  }
  unlock();
  return ok;
}

int showSave(const char* rawName, const char* text, size_t len, char* why, size_t wn) {
  char name[32]; cleanName(name, sizeof name, rawName);
  if (!name[0]) { snprintf(why, wn, "give the show a name"); return -1; }
  if (!showBuf || !fat) { snprintf(why, wn, "no show storage"); return -1; }
  if (busyPlaying()) { snprintf(why, wn, "stop playing first"); return -1; }
  lock();
  int slot = showFind(name);
  if (slot < 0) for (int s = 0; s < SHOW_SLOTS; s++) if (!idx[s].used) { slot = s; break; }
  if (slot < 0) { unlock(); snprintf(why, wn, "all %d show slots are full: delete one", SHOW_SLOTS); return -1; }
  if (!releaseBuf()) { unlock(); snprintf(why, wn, "the playing show didn't stop"); return -1; }
  loaded = -1;
  // parse straight into showBuf
  uint32_t n = 0, line = 0;
  size_t i = 0;
  bool bad = false;
  while (i < len && !bad) {
    size_t e = i;
    while (e < len && text[e] != '\n') e++;
    line++;
    char b[64];
    size_t l = e - i < sizeof b - 1 ? e - i : sizeof b - 1;
    memcpy(b, text + i, l); b[l] = 0;
    i = e + 1;
    char* h = strchr(b, '#'); if (h) *h = 0;
    for (char* c = b; *c; c++) if (*c == ',' || *c == ';' || *c == '\t' || *c == '\r') *c = ' ';
    double t, o, v, ms = 0;
    int got = sscanf(b, "%lf %lf %lf %lf", &t, &o, &v, &ms);
    if (got <= 0) continue;                    // blank or comment
    if (got < 3 || !(t >= 0) || t > SHOW_MAX_MS || o < 1 || o > MAX_OUT + SERVO_CH || v < 0 || v > 127 || !(ms >= 0) || ms > 1000) {
      snprintf(why, wn, "line %lu: want <ms> <output 1-64, servo 65-96> <velocity 0-127> [pulse ms]", (unsigned long)line);
      bad = true; break;
    }
    if (n >= SHOW_MAX_EV) { snprintf(why, wn, "too many hits (max %lu)", (unsigned long)SHOW_MAX_EV); bad = true; break; }
    uint32_t us = 0;
    if (ms > 0 && o <= MAX_OUT) {              // servo hits (65-96) have no pulse: the servo board moves them
      double u = ms * 1000.0;
      us = u < MIN_PULSE_US ? MIN_PULSE_US : (u > HARD_CAP_US ? HARD_CAP_US : (uint32_t)(u + 0.5));
    }
    if (!us && v < 1) continue;                // velocity 0 and no pulse: a rest
    showBuf[n++] = {(uint32_t)(t + 0.5), (uint8_t)(o - 1), (uint8_t)(v < 1 ? 100 : v), (uint16_t)us};
  }
  if (!bad && !n) { snprintf(why, wn, "no hits in it"); bad = true; }
  if (bad) { unlock(); return -1; }
  std::stable_sort(showBuf, showBuf + n, [](const ShowEv& a, const ShowEv& b) { return a.tMs < b.tMs; });
  ShowHdr hd;
  memcpy(hd.magic, "RSH1", 4);
  hd.n = n;
  hd.lenMs = showBuf[n - 1].tMs + 500;
  memset(hd.name, 0, sizeof hd.name);
  strlcpy(hd.name, name, sizeof hd.name);
  bool ok = false;
  if (!holdCoils(HOLD_WAIT_MS)) snprintf(why, wn, "coils not quiet, try again");
  else {
    char p[16], tp[16]; path(p, sizeof p, slot); snprintf(tp, sizeof tp, "/show%d.new", slot);
    File f = FFat.open(tp, "w");
    if (f) {
      size_t evb = (size_t)n * sizeof(ShowEv);
      ok = f.write((const uint8_t*)&hd, sizeof hd) == sizeof hd && f.write((const uint8_t*)showBuf, evb) == evb;
      f.close();
      if (ok) { if (FFat.exists(p)) FFat.remove(p); ok = FFat.rename(tp, p); }
      else FFat.remove(tp);
    }
    releaseCoils();
    if (!ok) snprintf(why, wn, "FAT write failed (full?)");
  }
  if (ok) {
    idx[slot].used = true; idx[slot].n = n; idx[slot].lenMs = hd.lenMs;
    strlcpy(idx[slot].name, name, sizeof idx[slot].name);
    showN = n; loaded = slot; showReady = true;
    evlog("show saved: %d \"%s\", %lu hits, %lu s", slot + 1, name, (unsigned long)n, (unsigned long)(hd.lenMs / 1000));
  }
  unlock();
  return ok ? slot : -1;
}

bool showDelete(int slot, char* why, size_t wn) {
  if (slot < 0 || slot >= SHOW_SLOTS || !idx[slot].used) { snprintf(why, wn, "no such show"); return false; }
  if (busyPlaying()) { snprintf(why, wn, "stop playing first"); return false; }
  lock();
  bool ok = false;
  if (!holdCoils(HOLD_WAIT_MS)) snprintf(why, wn, "coils not quiet, try again");
  else {
    char p[16]; path(p, sizeof p, slot);
    ok = !FFat.exists(p) || FFat.remove(p);
    releaseCoils();
    if (!ok) snprintf(why, wn, "FAT remove failed");
  }
  if (ok) {
    evlog("show deleted: %d \"%s\"", slot + 1, idx[slot].name);
    idx[slot].used = false;
    if (loaded == slot) { showReady = false; loaded = -1; }
  }
  unlock();
  return ok;
}

String showsJson() {
  String s;
  s.reserve(1200);
  char b[96];
  snprintf(b, sizeof b, "{\"on\":%d,\"pos\":%lu,\"max\":%lu,\"shows\":[", (int)showOn, (unsigned long)showPosMs,
           (unsigned long)SHOW_MAX_EV);
  s += b;
  bool first = true;
  for (int k = 0; k < SHOW_SLOTS; k++) {
    if (!idx[k].used) continue;
    snprintf(b, sizeof b, "%s{\"i\":%d,\"n\":%lu,\"len\":%lu,\"name\":\"", first ? "" : ",", k, (unsigned long)idx[k].n,
             (unsigned long)idx[k].lenMs);
    s += b;
    s += idx[k].name;                          // cleanName() keeps quotes and backslashes out
    s += "\"}";
    first = false;
  }
  s += "]}";
  return s;
}
