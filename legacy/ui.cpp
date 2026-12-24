#include "ui.h"
#include "assets.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

Settings cfg;
static uint16_t *fb;
static bool dirty = true;

// ---------- drawing ----------
struct C { uint8_t r, g, b; };
static const C BLACK{0,0,0}, CARD{16,46,35}, GREEN{23,76,56}, LIT{38,112,82}, CREAM{252,249,241}, SOFT{160,186,173}, GOLD{186,161,35}, FLAME{236,204,70}, RED{196,72,52};
static C tone(C c) {                       // night mode: everything becomes dim red
  if (!cfg.night) return c;
  int l = (c.r * 77 + c.g * 150 + c.b * 29) >> 8;
  return C{(uint8_t)(l * 200 / 255), (uint8_t)(l * 22 / 255), 0};
}
static inline void px(int x, int y, C c, int a) {  // a: 0..255, c already toned
  if ((unsigned)x >= SW || (unsigned)y >= SH || a <= 0) return;
  uint16_t &p = fb[y * SW + x];
  if (a < 255) {
    int r = (p >> 11) * 255 / 31, g = ((p >> 5) & 63) * 255 / 63, b = (p & 31) * 255 / 31;
    c.r = r + (c.r - r) * a / 255; c.g = g + (c.g - g) * a / 255; c.b = b + (c.b - b) * a / 255;
  }
  p = ((c.r & 0xF8) << 8) | ((c.g & 0xFC) << 3) | (c.b >> 3);
}
static void clear() { memset(fb, 0, SW * SH * 2); }
static float fsqrt(float v) { return __builtin_sqrtf(v); }
static void rrect(int x, int y, int w, int h, int r, C c0) {
  C c = tone(c0);
  for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
    int a = 255;
    int dx = i < r ? r - i : (i >= w - r ? i - (w - r - 1) : 0), dy = j < r ? r - j : (j >= h - r ? j - (h - r - 1) : 0);
    if (dx && dy) { float d = r + 0.5f - fsqrt(dx * dx + dy * dy); a = d <= 0 ? 0 : d >= 1 ? 255 : (int)(d * 255); }
    px(x + i, y + j, c, a);
  }
}
static void disc(int cx, int cy, int r, C c) { rrect(cx - r, cy - r, 2 * r, 2 * r, r, c); }
static void mask(const uint8_t *m, int w, int h, int x, int y, C c0) {
  C c = tone(c0);
  for (int j = 0, k = 0; j < h; j++) for (int i = 0; i < w; i++, k++) px(x + i, y + j, c, ((k & 1) ? m[k >> 1] & 15 : m[k >> 1] >> 4) * 17);
}
static int textW(const Font &f, const char *s) { int w = 0; for (; *s; s++) if (*s >= f.first && *s <= f.last) w += f.g[*s - f.first].adv; return w; }
static void text(const Font &f, const char *s, int x, int base, C c, int al = 0) { // al: 0 left, 1 center, 2 right
  if (al) x -= textW(f, s) / (al == 1 ? 2 : 1);
  for (; *s; s++) if (*s >= f.first && *s <= f.last) {
    const Glyph &g = f.g[*s - f.first];
    if (g.w) mask(f.bits + g.off, g.w, g.h, x + g.x, base + g.y, c);
    x += g.adv;
  }
}
static void rule(int y) { rrect(SW / 2 - 28, y, 56, 4, 2, GOLD); }

// ---------- state ----------
enum { P_CLOCK, P_TIMER, P_TALLY, P_MEMO, P_SET, PAGES };
static int page = P_CLOCK;
static uint32_t now;
enum { T_OFF, T_RUN, T_PAUSE };
static struct { uint8_t st; bool warned; uint32_t end, left; } tm_[4];
static int alertT = -1; static uint32_t alertAt, chimeAt;
static Memo memos[4]; static int nMemo; static bool sd;
static int pressed = -1;                // control under the finger
static uint32_t recAt, saveAt; static int64_t lastSec;
static bool wasRec, wasPlay; static char playing[24]; static int delAsk = -1; static uint32_t delAt;

struct R { int x, y, w, h; };
static bool in(const R &r, int x, int y) { return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h; }
static const R rSound{36, 26, 100, 36}, rDay{34, 318, 300, 82};
static R rTimer(int i) { return R{26 + (i % 2) * 162, 92 + (i / 2) * 158, 154, 148}; }
static R rTally(int i) { return R{26, 92 + i * 106, 316, 96}; }
static R rMemo(int i) { return R{26, 88 + i * 52, 316, 46}; }
static const R rRec{26, 304, 316, 98};
static R rSet(int i) { return R{26, 92 + i * 72, 316, 62}; }

void uiDefaults() {
  memset(&cfg, 0, sizeof cfg);
  cfg.magic = 0x4C454731;
  const char *n[3] = {"Visits", "Calls", "Coffee"}, *t[4] = {"", "Discovery", "", ""};
  const uint16_t m[4] = {5, 15, 30, 60};
  for (int i = 0; i < 3; i++) strcpy(cfg.tallyName[i], n[i]);
  for (int i = 0; i < 4; i++) { strcpy(cfg.timerName[i], t[i]); cfg.timerMin[i] = m[i]; }
  cfg.dayHours = 8; cfg.sound = 1;
}
static void saveSoon() { saveAt = now + 1500; if (!saveAt) saveAt = 1; }
static void chime(int k) { if (cfg.sound) halChime(k); }
static void refreshMemos() { sd = halSdReady(); nMemo = sd ? halMemoList(memos, 4) : 0; }

// ---------- pages ----------
static void header(const char *t) { text(F_HEAD, t, SW / 2, 62, CREAM, 1); rule(74); }
static void dots() { for (int i = 0; i < PAGES; i++) disc(SW / 2 + (i - 2) * 20, 424, i == page ? 5 : 3, i == page ? GOLD : LIT); }
static void mmss(char *o, uint32_t ms) { uint32_t s = (ms + 999) / 1000; if (s >= 6000) sprintf(o, "%u:%02u", (unsigned)(s / 3600), (unsigned)(s / 60 % 60)); else sprintf(o, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); }

static void pClock() {
  char b[48]; time_t t = time(NULL); struct tm l; localtime_r(&t, &l);
  bool usb = false; int bat = halBattery(&usb);
  rrect(rSound.x, rSound.y, rSound.w, rSound.h, 18, cfg.sound ? GREEN : CARD);
  text(F_SMALL, cfg.sound ? "Sound" : "Muted", rSound.x + rSound.w / 2, rSound.y + 25, cfg.sound ? CREAM : SOFT, 1);
  if (bat >= 0) sprintf(b, "%d%%", bat); else strcpy(b, "USB");
  text(F_SMALL, b, 326, 51, bat >= 0 && bat < 15 && !usb ? RED : usb ? GOLD : SOFT, 2);
  mask(LAN_SM, LAN_SM_w, LAN_SM_h, SW / 2 - LAN_SM_w / 2, 20, CREAM);
  mask(GLOW_SM, GLOW_SM_w, GLOW_SM_h, SW / 2 - LAN_SM_w / 2, 20, FLAME);
  if (halTimeValid()) {
    int h = l.tm_hour % 12; if (!h) h = 12;
    sprintf(b, "%d:%02d", h, l.tm_min); text(F_CLOCK, b, SW / 2, 206, CREAM, 1);
    rule(228);
    strftime(b, sizeof b, "%A, %B ", &l); sprintf(b + strlen(b), "%d", l.tm_mday);
    text(F_BODY, b, SW / 2, 268, SOFT, 1);
  } else {
    text(F_HEAD, "Set the time", SW / 2, 170, CREAM, 1); rule(190);
    text(F_SMALL, "Settings, then WiFi", SW / 2, 230, SOFT, 1);
  }
  const R &d = rDay; bool on = cfg.dayEnd > 0;
  rrect(d.x, d.y, d.w, d.h, 18, pressed == 1 ? LIT : on ? CARD : GREEN);
  if (!on) {
    sprintf(b, "Start %d-hour day", cfg.dayHours); text(F_BODY, b, SW / 2, d.y + 38, CREAM, 1);
    text(F_SMALL, "Hold to change length", SW / 2, d.y + 65, SOFT, 1);
  } else {
    int64_t left = cfg.dayEnd - (int64_t)t, len = cfg.dayEnd - cfg.dayStart;
    if (left > 0) { int m = (int)((left + 59) / 60); sprintf(b, "%dh %02dm left", m / 60, m % 60); } else strcpy(b, "Day done");
    text(F_BODY, b, SW / 2, d.y + 38, CREAM, 1);
    int w = d.w - 48, f = left <= 0 ? w : left >= len ? 0 : (int)((len - left) * w / len);
    rrect(d.x + 24, d.y + 56, w, 8, 4, GREEN); if (f > 8) rrect(d.x + 24, d.y + 56, f, 8, 4, GOLD);
  }
}
static uint32_t leftOf(int i) { if (tm_[i].st == T_PAUSE) return tm_[i].left; int32_t d = (int32_t)(tm_[i].end - now); return d > 0 ? d : 0; }
static void pTimer() {
  header("Visit timers"); char b[24];
  for (int i = 0; i < 4; i++) {
    R r = rTimer(i); int cx = r.x + r.w / 2; bool on = tm_[i].st != T_OFF;
    rrect(r.x, r.y, r.w, r.h, 20, pressed == i ? LIT : on ? GREEN : CARD);
    if (on) {
      uint32_t lf = leftOf(i); mmss(b, lf); text(F_HEAD, b, cx, r.y + 68, tm_[i].st == T_PAUSE ? SOFT : CREAM, 1);
      if (tm_[i].st == T_PAUSE) strcpy(b, "Paused"); else if (cfg.timerName[i][0]) strcpy(b, cfg.timerName[i]); else sprintf(b, "of %d min", cfg.timerMin[i]);
      text(F_SMALL, b, cx, r.y + 98, SOFT, 1);
      int w = r.w - 40, f = w - (int)((uint64_t)lf * w / (cfg.timerMin[i] * 60000u));
      rrect(r.x + 20, r.y + 118, w, 8, 4, BLACK); if (f > 8) rrect(r.x + 20, r.y + 118, f, 8, 4, GOLD);
    } else {
      sprintf(b, "%d", cfg.timerMin[i]); text(F_NUM, b, cx, r.y + 78, CREAM, 1);
      text(F_SMALL, cfg.timerName[i][0] ? cfg.timerName[i] : "minutes", cx, r.y + 114, SOFT, 1);
    }
  }
}
static void pTally() {
  header("Tally"); char b[16];
  for (int i = 0; i < 3; i++) {
    R r = rTally(i); rrect(r.x, r.y, r.w, r.h, 20, pressed == i ? LIT : CARD);
    text(F_BODY, cfg.tallyName[i], r.x + 24, r.y + 57, CREAM);
    sprintf(b, "%d", (int)cfg.tally[i]); text(F_NUM, b, r.x + r.w - 24, r.y + 68, FLAME, 2);
  }
}
static void pMemo() {
  header("Voice memos"); char b[40];
  if (!sd) { text(F_BODY, "No SD card", SW / 2, 180, CREAM, 1); text(F_SMALL, "Insert one and restart", SW / 2, 212, SOFT, 1); }
  else if (!nMemo) text(F_BODY, "No memos yet", SW / 2, 190, SOFT, 1);
  for (int i = 0; i < nMemo; i++) {
    R r = rMemo(i); bool pl = halPlaying() && !strcmp(playing, memos[i].file);
    rrect(r.x, r.y, r.w, r.h, 14, delAsk == i ? RED : pl || pressed == i ? LIT : CARD);
    int mo = 0, dd = 0, hh = 0, mi = 0; sscanf(memos[i].file, "%*4d%2d%2d-%2d%2d", &mo, &dd, &hh, &mi);
    if (delAsk == i) strcpy(b, "Tap to delete"); else sprintf(b, "%d/%d  %d:%02d %s", mo, dd, hh % 12 ? hh % 12 : 12, mi, hh < 12 ? "am" : "pm");
    text(F_SMALL, b, r.x + 18, r.y + 30, CREAM);
    sprintf(b, "%u:%02u", (unsigned)(memos[i].secs / 60), (unsigned)(memos[i].secs % 60)); text(F_SMALL, b, r.x + r.w - 18, r.y + 30, pl ? FLAME : SOFT, 2);
  }
  bool rec = halRecording(); const R &r = rRec;
  rrect(r.x, r.y, r.w, r.h, 22, rec ? RED : sd ? GREEN : CARD);
  if (rec) { uint32_t s = (now - recAt) / 1000; sprintf(b, "Recording  %u:%02u", (unsigned)(s / 60), (unsigned)(s % 60)); } else strcpy(b, "Hold to record");
  text(F_BODY, b, SW / 2, r.y + 45, sd ? CREAM : SOFT, 1);
  text(F_SMALL, rec ? "Let go to save" : "No patient information", SW / 2, r.y + 74, rec ? CREAM : SOFT, 1);
}
static void pSet() {
  header("Settings"); bool won; char l1[40] = "", l2[40] = ""; halWifiText(&won, l1, l2, 40);
  const char *n[3] = {"Sound", "Night mode", "WiFi and updates"}; bool v[3] = {(bool)cfg.sound, (bool)cfg.night, won};
  for (int i = 0; i < 3; i++) {
    R r = rSet(i); rrect(r.x, r.y, r.w, r.h, 18, pressed == i ? LIT : CARD);
    text(F_BODY, n[i], r.x + 20, r.y + 40, CREAM);
    int tx = r.x + r.w - 72, ty = r.y + 16; rrect(tx, ty, 54, 30, 15, v[i] ? GOLD : GREEN); disc(tx + (v[i] ? 39 : 15), ty + 15, 11, CREAM);
  }
  text(F_SMALL, l1, SW / 2, 342, won ? CREAM : SOFT, 1); text(F_SMALL, l2, SW / 2, 372, won ? FLAME : SOFT, 1);
}
static void pAlert() {
  clear(); bool f = ((now - alertAt) / 500) & 1; char b[32];
  mask(LAN_BIG, LAN_BIG_w, LAN_BIG_h, SW / 2 - LAN_BIG_w / 2, 40, CREAM);
  mask(GLOW_BIG, GLOW_BIG_w, GLOW_BIG_h, SW / 2 - LAN_BIG_w / 2, 40, f ? FLAME : GREEN);
  text(F_HEAD, "Time is up", SW / 2, 298, CREAM, 1); rule(314);
  if (cfg.timerName[alertT][0]) sprintf(b, "%s, %d min", cfg.timerName[alertT], cfg.timerMin[alertT]); else sprintf(b, "%d minutes", cfg.timerMin[alertT]);
  text(F_BODY, b, SW / 2, 354, SOFT, 1); text(F_SMALL, "Tap to dismiss", SW / 2, 398, GOLD, 1);
}
static void draw() {
  if (alertT >= 0) pAlert();
  else { clear(); switch (page) { case P_CLOCK: pClock(); break; case P_TIMER: pTimer(); break; case P_TALLY: pTally(); break; case P_MEMO: pMemo(); break; default: pSet(); } dots(); }
  halFlush(fb); dirty = false;
}
void uiSplash() {
  clear();
  mask(LAN_BIG, LAN_BIG_w, LAN_BIG_h, SW / 2 - LAN_BIG_w / 2, 60, CREAM); mask(GLOW_BIG, GLOW_BIG_w, GLOW_BIG_h, SW / 2 - LAN_BIG_w / 2, 60, FLAME);
  mask(WORD, WORD_w, WORD_h, SW / 2 - WORD_w / 2, 288, CREAM); halFlush(fb);
}
void uiMessage(const char *a, const char *b) {
  clear(); mask(LAN_BIG, LAN_BIG_w, LAN_BIG_h, SW / 2 - LAN_BIG_w / 2, 50, CREAM); mask(GLOW_BIG, GLOW_BIG_w, GLOW_BIG_h, SW / 2 - LAN_BIG_w / 2, 50, FLAME);
  text(F_HEAD, a, SW / 2, 316, CREAM, 1); rule(332); text(F_BODY, b, SW / 2, 372, SOFT, 1); halFlush(fb);
}
void uiInit(uint16_t *f) { fb = f; refreshMemos(); }
void uiRedraw() { dirty = true; }

// ---------- input ----------
static int hit(int x, int y) {
  switch (page) {
    case P_CLOCK: return in(rSound, x, y) ? 0 : in(rDay, x, y) ? 1 : -1;
    case P_TIMER: for (int i = 0; i < 4; i++) if (in(rTimer(i), x, y)) return i; break;
    case P_TALLY: for (int i = 0; i < 3; i++) if (in(rTally(i), x, y)) return i; break;
    case P_MEMO: if (in(rRec, x, y)) return 9; for (int i = 0; i < nMemo; i++) if (in(rMemo(i), x, y)) return i; break;
    case P_SET: for (int i = 0; i < 3; i++) if (in(rSet(i), x, y)) return i; break;
  }
  return -1;
}
static void tap(int c) {
  if (page == P_CLOCK) {
    if (c == 0) { cfg.sound ^= 1; chime(0); saveSoon(); }
    if (c == 1 && halTimeValid()) {
      int64_t t = time(NULL);
      if (!cfg.dayEnd) { cfg.dayStart = t; cfg.dayEnd = t + cfg.dayHours * 3600; chime(0); saveSoon(); }
      else if (t >= cfg.dayEnd) { cfg.dayEnd = 0; saveSoon(); }
    }
  } else if (page == P_TIMER && c >= 0) {
    auto &t = tm_[c];
    if (t.st == T_OFF) { t.st = T_RUN; t.end = now + cfg.timerMin[c] * 60000u; t.warned = cfg.timerMin[c] < 15; }
    else if (t.st == T_RUN) { t.left = leftOf(c); t.st = T_PAUSE; }
    else { t.end = now + t.left; t.st = T_RUN; }
    chime(0);
  } else if (page == P_TALLY && c >= 0) { cfg.tally[c]++; chime(0); saveSoon(); }
  else if (page == P_MEMO && c >= 0 && c < nMemo) {
    if (delAsk == c) { halPlayStop(); halMemoDelete(memos[c].file); delAsk = -1; refreshMemos(); }
    else if (halPlaying()) halPlayStop();
    else { strcpy(playing, memos[c].file); halPlay(playing); }
  } else if (page == P_SET) {
    if (c == 0) { cfg.sound ^= 1; chime(0); saveSoon(); }
    if (c == 1) { cfg.night ^= 1; saveSoon(); }
    if (c == 2) { bool on; char a[40], b[40]; halWifiText(&on, a, b, 40); halWifi(!on); }
  }
}
static void hold(int c) {
  if (page == P_CLOCK && c == 1) {
    if (cfg.dayEnd) cfg.dayEnd = 0; else cfg.dayHours = cfg.dayHours == 4 ? 8 : cfg.dayHours == 8 ? 10 : cfg.dayHours == 10 ? 12 : 4;
    chime(0); saveSoon();
  } else if (page == P_TIMER && c >= 0) { tm_[c].st = T_OFF; chime(0); }
  else if (page == P_TALLY && c >= 0) { cfg.tally[c] = 0; chime(0); saveSoon(); }
  else if (page == P_MEMO && c >= 0 && c < nMemo) { delAsk = c; delAt = now; }
}
static int dueTimer() { for (int i = 0; i < 4; i++) if (tm_[i].st == T_RUN && !leftOf(i)) return i; return -1; }
bool uiNeedsWake(uint32_t ms) {
  now = ms; if (dueTimer() >= 0) return true;
  for (int i = 0; i < 4; i++) if (tm_[i].st == T_RUN && !tm_[i].warned && leftOf(i) <= 300000) return true;
  return false;
}
bool uiBusy() { return alertT >= 0 || halRecording() || halPlaying(); }

void uiTick(uint32_t ms, bool touch, int x, int y) {
  static bool down, moved, held, swallow; static int x0, y0, lx; static uint32_t t0;
  now = ms;
  // timers
  for (int i = 0; i < 4; i++) if (tm_[i].st == T_RUN && !tm_[i].warned && leftOf(i) <= 300000) { tm_[i].warned = true; chime(1); }
  if (alertT < 0) { int i = dueTimer(); if (i >= 0) { tm_[i].st = T_OFF; alertT = i; alertAt = chimeAt = now; chime(2); if (halRecording()) halRecStop(); dirty = true; } }
  else {
    static uint32_t fl; if ((now - alertAt) / 500 != fl) { fl = (now - alertAt) / 500; dirty = true; }
    if (now - chimeAt >= 3000 && now - alertAt < 60000) { chimeAt = now; chime(2); }
    if (now - alertAt > 120000) { alertT = -1; dirty = true; }
  }
  // touch
  if (touch && !down) {
    down = true; moved = held = false; x0 = lx = x; y0 = y; t0 = now; swallow = alertT >= 0;
    if (alertT >= 0) { alertT = -1; dirty = true; } else { pressed = hit(x, y); dirty = true; }
  } else if (touch) {
    lx = x; if (!moved && !halRecording() && (abs(x - x0) > 22 || abs(y - y0) > 22)) { moved = true; if (pressed >= 0) { pressed = -1; dirty = true; } }
    if (!swallow && !moved && !held) {
      if (page == P_MEMO && pressed == 9) { if (now - t0 > 250) { held = true; halPlayStop(); if (sd && halRecStart()) recAt = now; dirty = true; } }
      else if (now - t0 > 750) { held = true; hold(pressed); pressed = -1; dirty = true; }
    }
  } else if (down) {
    down = false; dirty = true;
    if (halRecording()) halRecStop();
    else if (swallow) {}
    else if (moved) { int d = lx - x0; if (abs(d) > 50) { page = (page + (d < 0 ? 1 : PAGES - 1)) % PAGES; delAsk = -1; if (page == P_MEMO) refreshMemos(); } }
    else if (!held) tap(pressed);
    pressed = -1;
  }
  // housekeeping
  if (halRecording() && now - recAt > 120000) halRecStop();
  bool r = halRecording(), p = halPlaying();
  if (r != wasRec || p != wasPlay) { if (wasRec && !r) refreshMemos(); wasRec = r; wasPlay = p; dirty = true; }
  if (delAsk >= 0 && now - delAt > 4000) { delAsk = -1; dirty = true; }
  if (saveAt && (int32_t)(now - saveAt) >= 0) { saveAt = 0; halSave(); }
  int64_t s = now / 1000; if (s != lastSec) { lastSec = s; if (page != P_TALLY) dirty = true; }
  if (dirty) draw();
}
