# Drum sequencer: handoff

A phone-controlled MIDI drum sequencer that also fires solenoids. Started 2026-12-03 on the old hexapod servo-driver S3.

## Hardware
- **Board:** ESP32-S3 N16R8 (WROOM, CH343 "COM" port + native USB). PSRAM must be on (opi).
- **Solenoids:** Adafruit I2C 8-channel solenoid driver (MCP23017 @ 0x20) on **SDA 8 / SCL 9**. Outputs 0-7 = channels 0-7, 12 V coil supply into the driver's terminal. A PCA9685 at 0x41/0x40 on the same bus is supported as a fallback.
- **MIDI out:** USB MIDI on the native USB port (device "DrumSeq"), and DIN/TRS on **GPIO 17** (10 Ω to pin 5, 33 Ω from 3V3 to pin 4). GPIO 18 is reserved for MIDI in.

## Behaviour
- 8 voices x 16 steps x 8 patterns, GM drum notes on ch 10. BPM, swing, tap tempo, mutes, per-pattern length, live pads with Rec (quantized), MIDI clock out.
- **Voice N fires solenoid channel N-1** (changeable per voice). The strike is 25 ms by default (soft 0.6x, accent 1.4x), hard cap 100 ms. Everything goes off at boot, on stop and before OTA. The driver is re-initialized if it loses power.
- Timing runs on the board (esp_timer, 96 PPQN). The page only edits and displays.

## Network
- Hotspot **Raga-drumseq** / ragamuffin, always on, with a captive portal so the drum page pops up. Plus the shop WiFi when creds are saved (`/wifi` page or serial `wifi <ssid> <pass>`), at `drumseq.local`.
- Page API: `/state`, `/pos`, `/do?a=...` (play, stop, step, bpm, swing, hit, pat, mute, note, sol, sms, solmap, save, ...). Updates over WiFi at `/update` or the Arduino network port `drumseq`.
- The same API answers over serial as `@<id> /path` lines (115200, UART0), which a PC bridge uses.

## Serial (CH343 port, 115200)
`play | stop | bpm <n> | pat <0-7> | save | status | scan | sol <ch> [ms] | voices | solmap | wifi <ssid> <pass>`
`voices` fires voices 1-8 through the sequencer and reads back each driver pin.

## Status (2026-12-03)
- Verified on the bench: all 8 voices -> channels 0-7 with readback, solenoids on 0, 1 and 7 fire, 0 I2C errors.
- Not verified: USB MIDI and DIN MIDI out with real gear; the hotel-mode pop-up on a phone.
- A full erase (the flasher does one) wipes saved patterns. Use `/update` to keep them.
