# Hexapod servo board: handoff

Servo tester for the Freenove Big Hexapod servo board. Started 2026-11-29 on the ESP32-S3 N16R8 that is now the drum (`drumseq/`), so flash it onto a spare S3 unless you mean to replace the drum.

## Hardware
- **Servo board:** Freenove Big Hexapod, 2x PCA9685: **0x41 = ch 0-15**, **0x40 = ch 16-31**. Legs (silkscreen): LEG4 = 22 23 27, LEG5 = 19 20 21, LEG6 = 16 17 18.
- **I2C:** board header SDA/SCL/GND to the S3 **SDA = GPIO 8, SCL = GPIO 9**, GND common. Leave VCC unconnected. 100 kHz (400 kHz locked the bus up).
- **Servo power:** 2S (7.4 V) high-drain into the board's battery input. Budget 0.5-1 A per moving servo, 2.5 A stall, 10-15 A peak for the full hexapod.
- **Check before moving servos:** SDA/SCL to GND should read about 3.3 V. At about 5 V add a level shifter (the S3 isn't 5 V tolerant).

## Firmware (`hexapod.ino`)
- Host `hexapod`. Servos stay limp until commanded, and go limp before any WiFi update.
- Commands (web page or serial 115200 on the CH343 port): `scan`, `init`, `<ch> <us>` (500-2500, 0 = off), `sweep <ch>`, `center`, `off`.
- WiFi: saved creds if any, otherwise hotspot **Raga-hexapod** / ragamuffin, page at 192.168.4.1 (`/wifi` for the shop WiFi, `/update` for a .bin). The flasher's full erase wipes saved WiFi.

## PC controller (`controller/servo_controller.py`)
- `python controller/servo_controller.py COM8` (default COM7), then http://127.0.0.1:8765. Needs pyserial.
- Sliders for channels 0-2 only, kept to 1300-1700 us and slewed about 10 us every 50 ms. The first command to a channel is 1500 us.
