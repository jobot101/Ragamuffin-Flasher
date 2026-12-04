// audio.cpp: the ESP32-S3-BOX's own audio (core 0). The ES8311 speaker runs the PC music stream (stream.cpp), whose
// sample clock times the stream's strikes; the ES7210 mics feed the calibration sweep and, on request, /mic: a UDP
// stream of the mics to the PC (note tests). This file never touches a coil.
// ES8311 codec (I2C 0x18 on the BOX's internal bus 8/18, I2S MCLK 2, BCLK 17, LRCK 47, DOUT 15), speaker amp enable 46.
// The internal I2C bus is LovyanGFX's (the touch controller shares it), so the codecs are set up from uiTask through
// lgfx's own I2C calls; this file only ever writes I2S.
#include "chimes.h"
#include <ESP_I2S.h>
#include <AsyncUDP.h>
#include <LovyanGFX.hpp>

static const int PIN_MCLK = 2, PIN_BCLK = 17, PIN_LRCK = 47, PIN_DOUT = 15, PIN_PA = 46;
static const int PIN_DIN = 16;              // ES7210 (the BOX's two mics) SDOUT
static const uint8_t ES8311 = 0x18;
static const uint8_t ES7210 = 0x40;
static const uint8_t MIC_GAIN = 2;          // ES7210 PGA 0..14 in 3 dB steps: 6 dB, headroom for a drum close by

static volatile bool micOk = false;
static volatile uint16_t micPk = 0;         // largest |sample| since micPeakReset()
static volatile uint16_t micLive = 0;       // a decaying level, for /status
static volatile uint32_t micClips = 0;      // samples at full scale since boot
static const int I2C_PORT_INT = 1;          // I2C_NUM_1: the same port LGFX_Box gives the touch controller

static I2SClass i2s;
static volatile bool codecOk = false;

// /mic: the mics to the PC. Packet = "RMIC", u32 first frame (counted from the stream start), u32 the music stream's
// play position at that read (0xFFFFFFFF = no music stream), u32 micros(), then MIC_PKT int16 mono samples at 16 kHz
// (mic 1 + mic 2, averaged). Ends by itself after secs.
static const int MIC_PKT = 256;
static AsyncUDP micUdp;
static volatile uint32_t micIp = 0, micUntil = 0, micSent = 0;
static volatile uint16_t micPort = 0;
static uint32_t micFrame = 0;
static int16_t  micAcc[MIC_PKT];
static int      micAccN = 0;
static uint32_t micAccPos = 0xFFFFFFFF, micAccUs = 0;

void micStreamStart(uint32_t ip, uint16_t port, uint32_t secs) {
  micUntil = 0;
  micIp = ip; micPort = port;
  micUntil = (millis() + secs * 1000) | 1;
  evlog("mic stream to %s:%u for %lu s", IPAddress(ip).toString().c_str(), (unsigned)port, (unsigned long)secs);
}
void micStreamStop() { if (micUntil) evlog("mic stream stopped"); micUntil = 0; }
String micStreamJson() {
  uint32_t u = micUntil, now = millis();
  long left = u ? (long)(int32_t)(u - now) / 1000 : 0;
  char b[200];
  snprintf(b, sizeof b, "{\"on\":%d,\"ip\":\"%s\",\"port\":%u,\"left\":%ld,\"sent\":%lu,\"lv\":%u,\"clips\":%lu,\"ok\":%d}",
           u ? 1 : 0, IPAddress(micIp).toString().c_str(), (unsigned)micPort, left < 0 ? 0 : left, (unsigned long)micSent,
           (unsigned)micLive, (unsigned long)micClips, micOk ? 1 : 0);
  return String(b);
}

// One block of stereo frames from the mics: level, clip count, and (while /mic is on) the UDP stream.
static void micBlock(const int16_t* st, int frames) {
  int pk = 0;
  uint32_t clips = 0;
  for (int k = 0; k < 2 * frames; k++) {
    int v = st[k] < 0 ? -(int)st[k] : st[k];
    if (v >= 32767) clips++;
    if (v > pk) pk = v;
  }
  if (pk > 32767) pk = 32767;
  if (pk > micPk) micPk = (uint16_t)pk;
  int lv = micLive * 7 / 8;
  micLive = (uint16_t)(pk > lv ? pk : lv);
  if (clips) micClips = micClips + clips;

  uint32_t until = micUntil;
  if (!until) { micAccN = 0; micFrame = 0; return; }
  if ((int32_t)(millis() - until) >= 0) { micUntil = 0; micAccN = 0; micFrame = 0; evlog("mic stream ended"); return; }
  for (int k = 0; k < frames; k++) {
    if (micAccN == 0) { micAccPos = streamPlayPos(); micAccUs = micros(); }
    micAcc[micAccN++] = (int16_t)(((int)st[2 * k] + (int)st[2 * k + 1]) / 2);
    if (micAccN == MIC_PKT) {
      static uint8_t pkt[16 + 2 * MIC_PKT];
      uint32_t f0 = micFrame;
      memcpy(pkt, "RMIC", 4); memcpy(pkt + 4, &f0, 4); memcpy(pkt + 8, &micAccPos, 4); memcpy(pkt + 12, &micAccUs, 4);
      memcpy(pkt + 16, micAcc, 2 * MIC_PKT);
      if (micUdp.writeTo(pkt, sizeof pkt, IPAddress(micIp), micPort)) micSent = micSent + 1;
      micFrame += MIC_PKT;
      micAccN = 0;
    }
  }
}

static bool cw(uint8_t reg, uint8_t val) {
  return (bool)lgfx::i2c::writeRegister8(I2C_PORT_INT, ES8311, reg, val, 0, 100000);
}

// Called once from uiTask after lcd.init() (the touch driver has the internal I2C port up by then).
// ES8311 as I2S slave, MCLK 4.096 MHz from the ESP32 (256 x 16 kHz), 16-bit I2S, DAC on, ADC unused.
void audioInitCodec() {
  pinMode(PIN_PA, OUTPUT); digitalWrite(PIN_PA, LOW);   // amp off until something plays
  bool ok = cw(0x00, 0x1F);                             // reset
  delay(20);
  ok = ok && cw(0x00, 0x00) && cw(0x00, 0x80);          // power-on, slave mode
  ok = ok && cw(0x01, 0x3F);                            // all clocks on, MCLK from the MCLK pin
  ok = ok && cw(0x02, 0x00) && cw(0x05, 0x00);          // pre-div 1, x1; ADC/DAC div 1
  ok = ok && cw(0x03, 0x10) && cw(0x04, 0x10);          // single-speed, OSR 16
  ok = ok && cw(0x07, 0x00) && cw(0x08, 0xFF) && cw(0x06, 0x03);   // LRCK = MCLK/256, BCLK div 4
  ok = ok && cw(0x09, 0x0C) && cw(0x0A, 0x0C);          // serial port in/out: I2S, 16-bit
  ok = ok && cw(0x0D, 0x01) && cw(0x0E, 0x02);          // analog power up
  ok = ok && cw(0x12, 0x00) && cw(0x13, 0x10);          // DAC on, output driver on
  ok = ok && cw(0x1C, 0x6A) && cw(0x37, 0x08);          // EQs bypassed
  ok = ok && cw(0x32, 0xBF) && cw(0x31, 0x00);          // DAC volume 0 dB, unmuted (level set in software)
  codecOk = ok;
  evlog(ok ? "speaker ready (music stream clock)" : "speaker: codec did not answer, no music stream");
  micInit();
}

// ES7210 as I2S slave on the same clocks (MCLK 4.096 MHz = 256 x 16 kHz), 16-bit I2S, MIC1 left / MIC2 right.
// Sequence after Espressif's es7210 driver (esp-adf / esp_codec_dev).
static bool mw(uint8_t reg, uint8_t val, uint8_t keep = 0) {
  return (bool)lgfx::i2c::writeRegister8(I2C_PORT_INT, ES7210, reg, val, keep, 100000);
}
void micInit() {
  bool ok = mw(0x00, 0xFF);                             // reset
  delay(10);
  ok = ok && mw(0x00, 0x41);
  ok = ok && mw(0x01, 0x3F);                            // clocks off while setting up
  ok = ok && mw(0x09, 0x30) && mw(0x0A, 0x30);          // chip state / power-on cycles
  ok = ok && mw(0x23, 0x2A) && mw(0x22, 0x0A);          // ADC1/2 high-pass (removes DC)
  ok = ok && mw(0x20, 0x0A) && mw(0x21, 0x2A);          // ADC3/4 high-pass
  ok = ok && mw(0x08, 0x00, (uint8_t)~0x01);            // slave
  ok = ok && mw(0x40, 0x43);                            // analog: VDDA 3.3 V
  ok = ok && mw(0x41, 0x70) && mw(0x42, 0x70);          // mic bias 2.87 V
  ok = ok && mw(0x07, 0x20);                            // OSR 32
  ok = ok && mw(0x02, 0xC1);                            // ADC div 1, DLL on, doubler on (4.096 MHz / 16 kHz; off = 8 kHz, every sample twice)
  ok = ok && mw(0x04, 0x01) && mw(0x05, 0x00);          // LRCK = MCLK / 256
  ok = ok && mw(0x11, 0x60) && mw(0x12, 0x00);          // 16-bit I2S, no TDM
  ok = ok && mw(0x43, 0x00) && mw(0x44, 0x00) && mw(0x45, 0x00) && mw(0x46, 0x00);
  ok = ok && mw(0x4B, 0xFF) && mw(0x4C, 0xFF);          // all mics down, then 1 and 2 up
  ok = ok && mw(0x01, 0x34);                            // clocks on for ADC1/2
  ok = ok && mw(0x4B, 0x00);
  ok = ok && mw(0x43, 0x10 | MIC_GAIN) && mw(0x44, 0x10 | MIC_GAIN);
  ok = ok && mw(0x06, 0x00);                            // power on
  ok = ok && mw(0x47, 0x08) && mw(0x48, 0x08) && mw(0x49, 0x08) && mw(0x4A, 0x08);
  ok = ok && mw(0x14, 0x00, (uint8_t)~0x03) && mw(0x15, 0x00, (uint8_t)~0x03);   // unmuted
  micOk = ok;
  evlog(ok ? "mic ready (sweep and /mic listen on it)" : "mic: ES7210 did not answer");
}

bool micReady() { return micOk; }
void micPeakReset() { micPk = 0; }
uint16_t micPeak() { return micPk; }
uint16_t micLevel() { return micLive; }
uint32_t micClipCount() { return micClips; }


void audioTask(void*) {
  i2s.setPins(PIN_BCLK, PIN_LRCK, PIN_DOUT, PIN_DIN, PIN_MCLK);
  i2s.setTimeout(50);
  bool i2sOk = i2s.begin(I2S_MODE_STD, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  if (!i2sOk) evlog("speaker: I2S did not start, no music stream");
  static int16_t buf[512];                  // 256 stereo frames
  static int16_t mb[320];                   // 160 stereo frames (~10 ms) from the mics
  uint32_t quietSince = millis();
  bool paOn = false;
  bool streamed = false;
  for (;;) {
    int st = streamPoll(i2sOk && codecOk);
    if (st) {
      if (st == 1) { vTaskDelay(pdMS_TO_TICKS(2)); continue; }
      if (!paOn) { digitalWrite(PIN_PA, HIGH); paOn = true; delay(30); }
      static int16_t mono[64];
      streamRead(mono, 64);
      for (int k = 0; k < 64; k++) { buf[2 * k] = mono[k]; buf[2 * k + 1] = mono[k]; }
      i2s.write((uint8_t*)buf, 64 * 4);
      streamWrote(micros());
      if (micOk && micUntil) {                  // the mics run on the speaker's clock: 64 frames out, 64 frames in
        size_t got = i2s.readBytes((char*)mb, 64 * 4);
        if (got) micBlock(mb, (int)(got / 4));
      }
      streamed = true;
      quietSince = millis();
      continue;
    }
    if (streamed) {                             // the music ended: a little silence, no click
      streamed = false;
      memset(buf, 0, sizeof buf);
      for (int k = 0; k < 4; k++) i2s.write((uint8_t*)buf, sizeof buf);
      quietSince = millis();
    }
    if (i2sOk && micOk) {                       // the read is the ~10 ms wait
      size_t got = i2s.readBytes((char*)mb, sizeof mb);
      if (got) micBlock(mb, (int)(got / 4));
    } else {
      vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (paOn && millis() - quietSince > 400) { digitalWrite(PIN_PA, LOW); paOn = false; }
  }
}
