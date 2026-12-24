// Legacy Companion: interface and logic. No hardware calls in here, only the hal* functions below.
#pragma once
#include <stdint.h>
#include <time.h>
#define SW 368
#define SH 448

struct Settings {            // saved to flash as one block
  uint32_t magic;
  int32_t  tally[3];
  char     tallyName[3][14];
  uint16_t timerMin[4];
  char     timerName[4][14];
  uint8_t  dayHours;
  uint8_t  sound, night;
  int64_t  dayStart, dayEnd; // UTC seconds, 0 = not running
};
extern Settings cfg;
struct Memo { char file[24]; uint32_t secs; };

// Provided by the board (LegacyCompanion.ino) or the desktop test
void     halFlush(const uint16_t *fb);
void     halSave();                       // store cfg
int      halBattery(bool *usb);           // percent, or -1 with no battery
bool     halTimeValid();
void     halChime(int kind);              // 0 tap, 1 five-minute warning, 2 finished
bool     halSdReady();
int      halMemoList(Memo *out, int max); // newest first
bool     halRecStart();
void     halRecStop();
bool     halRecording();
void     halPlay(const char *file);
void     halPlayStop();
bool     halPlaying();
void     halMemoDelete(const char *file);
void     halWifi(bool on);
void     halWifiText(bool *on, char *l1, char *l2, int n); // status lines

void uiDefaults();
void uiInit(uint16_t *fb);
void uiSplash();
void uiTick(uint32_t ms, bool touch, int x, int y);  // call often
void uiRedraw();
bool uiNeedsWake(uint32_t ms);   // a timer is due while the screen is off
bool uiBusy();                   // recording, playing or alerting: do not sleep
void uiMessage(const char *a, const char *b); // full-screen notice (updates)
