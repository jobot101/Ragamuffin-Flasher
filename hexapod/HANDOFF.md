# Hexapod servo board: handoff

Servo tester for the Freenove Big Hexapod servo board. Started 2026-11-29 on the ESP32-S3 N16R8 that is now the drum (`drumseq/`), so flash it onto a spare S3 unless you mean to replace the drum.

## Hardware
- **Servo board:** Freenove Big Hexapod, 2x PCA9685: **0x41 = ch 0-15**, **0x40 = ch 16-31**. Legs (silkscreen): LEG4 = 22 23 27, LEG5 = 19 20 21, LEG6 = 16 17 18.
- **I2C:** board header SDA/SCL/GND to the S3 **SDA = GPIO 8, SCL = GPIO 9**, GND common. Leave VCC unconnected. 100 kHz (400 kHz locked the bus up).
- **Servo power:** 2S (7.4 V) high-drain into the board's battery input. Budget 0.5-1 A per moving servo, 2.5 A stall, 10-15 A peak for the full hexapod.
- **Check before moving servos:** SDA/SCL to GND should read about 3.3 V. At about 5 V add a level shifter (the S3 isn't 5 V tolerant).

## Firmware (`hexapod.ino`)
- Host `hexapod`. Servos stay limp until commanded, and go limp before any WiFi update.
- Commands (web page, serial 115200 on the CH343 port, or the S3's native USB port since 2026-12-04): `scan`, `init`, `<ch> <us>` (500-2500, 0 = off), `sweep <ch>`, `center`, `off`.
- WiFi: saved creds if any, otherwise hotspot **Raga-hexapod** / ragamuffin, page at 192.168.4.1 (`/wifi` for the shop WiFi, `/update` for a .bin). The flasher's full erase wipes saved WiFi.

## PC controller (`controller/servo_controller.py`)
- `python controller/servo_controller.py COM8` (default COM7), then http://127.0.0.1:8765. Needs pyserial.
- Sliders for channels 0-2 only, kept to 1300-1700 us and slewed about 10 us every 50 ms. The first command to a channel is 1500 us.

## Shakers for the beat box (added 2026-12-04)
- The hall chimes BOX plays shaker servos in its stored shows. Show outputs **65-96 = servo channels 0-31**. At each hit the BOX sends one UDP datagram, `hit <ch> <vel>`, to this board on **port 47720** (`chime_box/servo.cpp`; the BOX finds it as `hexapod` by mDNS, set on the BOX with `/servo?host=`).
- This board picks the motion per channel, saved in NVS `shk`/`cfg`. Set it on the page (Shaker box) or with `shaker <ch> <mode> <center> <width> <return ms>`:
  - `0` **flip**: each hit swings to the other side, center ± width.
  - `1` **shake**: out to center + width, back to center after the return time.
  - `2` **velocity**: flip with the swing scaled by velocity (at least a third of the width).
  - `3` **shake down**: out to center - width, back to center after the return time. The hall stick (ch 0) strikes the metal on the low side: `shaker 0 3 1500 600 300` (out to 900 us).
  - `4` **rattle**: 4 quick swings center ± width (the return time is each swing), then back to center; velocity scales the width (at least half). The hall shaker (ch 1): `shaker 1 4 1500 180 60`.
  - `5` **throw**: wind back to center + width, after the return time whip to center - width, hold there 5 s (`THROW_HOLD_MS`), then back to center. Width up to 1000 (the servo's full 500-2500 us). The hall cup of balls (ch 2): `shaker 2 5 1500 1000 500`; the song puts the hit 0.5 s before the last beat so the whip lands on it.
- Defaults: flip, center 1500, width 250, return 120 ms. A shaker goes limp 4 s after its last hit. `shakers` lists the settings and the hit count; `hit <ch> <vel>` tests one.
- WiFi power save is off (`WiFi.setSleep(false)`): with it on, hits from the BOX arrived 20-140 ms late and unevenly.
- It must be on the same WiFi as the BOX (the hall WiFi): set it at `/wifi`, or over serial/USB with `wifi <ssid><TAB><password>` (saved, then it restarts). It is never wired onto the BOX's driver bus.
