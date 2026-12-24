# Legacy Companion

Pocket visit companion for Legacy Osteopathic, on the Waveshare ESP32-S3-Touch-AMOLED-1.8 **V1** (SH8601 screen, FT3168 touch). The V2 board (CO5300 / CST820) needs a different screen driver.

- `legacy.ino`: the board (screen, touch, clock chip, power, motion, sound, SD, WiFi, updates).
- `ui.cpp` / `ui.h`: every page and all the logic, no hardware calls. It runs on a computer for testing.
- `assets.h`: generated fonts and lantern logo. `src/gfx/`: the part of GFX Library for Arduino 1.6.4 this board needs. `es8311*`: Espressif's codec driver.

Pages: clock and day countdown, four visit timers, tally, voice memos, settings.

**WiFi:** on for 10 minutes at every start, from Settings, or by holding BOOT for 2 seconds. With no known network it makes its own, "Legacy-Companion". The password is made on the board at first start and shown on Settings. Page login: user `legacy`, same password. ClarkShop is preset on the page; its password is typed there and kept in NVS (namespace `legacy`: `cfg pin ssid pass`).

**Updates:** Install latest on the board's page, a `.bin` upload there, or ArduinoOTA at `legacy-companion.local`.

**Pins:** screen QSPI CS 12, SCK 11, D 4/5/6/7. I2C 15/14, touch INT 21. Sound MCK 16, BCK 9, WS 45, DO 8, DI 10, amp 46. SD CLK 2, CMD 1, D0 3. Expander 0x20 (0-2 resets, 7 SD).

**Not yet checked on a real board:** all of it. Look hardest at sound, SD, pick up to wake, and battery sleep.

Memos are not encrypted. No patient information.
