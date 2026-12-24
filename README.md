# Ragamuffin Flasher

One-tap firmware installs for Ragamuffin Hall's ESP32-S3 boards, from a phone over USB-C.

**https://jobot101.github.io/Ragamuffin-Flasher/**

| Button | Board | Built in |
|---|---|---|
| 🦾 Arm brain | Muffin, Waveshare ESP32-S3-AUDIO-Board | [jobot101/xarm](https://github.com/jobot101/xarm) |
| 👁️ Camera | Hiwonder ESP32-S3 vision module | [jobot101/xarm](https://github.com/jobot101/xarm) |
| 🔔 Solenoid | solenoid tester: any ESP32-S3 + one MOSFET module | `solenoid/` here |
| 🎐 Hall chimes | the bell machine: any ESP32-S3 + DIN MIDI + 4 MCP23017 solenoid drivers | `chime/` here |
| 🎐 Chimes BOX | the same bell machine on the ESP32-S3-BOX: its screen is the front panel (25 tubes, Mute, TAP) | `chime_box/` here |
| 💡 Hall window | the LED ring around the hall's rose window: any ESP32-S3, data on GPIO 4 (+ GPIO 5), colour + brightness | `window/` here |

## Using it

- **Android:** open the page in Chrome, pick the board, plug it in, tap Flash.
- **Computer:** Chrome or Edge.
- **iPhone / iPad:** no USB in any browser. Do the first install from Android or a computer, then update over WiFi.

If Flash can't find the board: hold BOOT, tap RESET, release BOOT, then try again.

After the first install, each board updates itself from its own page with **Install latest**:

| Board | Own WiFi (password `ragamuffin`) | On the hall WiFi |
|---|---|---|
| Solenoid | "Solenoid" → 192.168.4.1 | solenoid.local |
| Hall chimes / Chimes BOX | "Chimes" → 192.168.4.1 | hall-chimes.local |
| Hall window | "Window" (no password) → 192.168.4.1 | hall-window.local |

Keep mobile data on, and open the page in Chrome (not the WiFi sign-in pop-up).

## How it builds

Every push to `main` builds only what changed. Each workflow publishes to its own folder of the `gh-pages` branch:

- `solenoid/**` → `.github/workflows/solenoid.yml` → `sol/`
- `chime/**` → `.github/workflows/chime.yml` → `chime/`
- `chime_box/**` → `.github/workflows/chimebox.yml` → `chimebox/`
- `window/**` → `.github/workflows/window.yml` → `window/` (and a copy in `stairs/` for boards from its stair-lights days)
- `drumseq/**` → `.github/workflows/drumseq.yml` → `drum/` (drum sequencer)
- `drumpad/**` → `.github/workflows/drumpad.yml` → `pad/` (drum pad, pin finder for now)
- `hexapod/**` → `.github/workflows/hexapod.yml` → `servo/` (hexapod servo tester)
- `legacy/**` → `.github/workflows/legacy.yml` → `legacy/` (Legacy Companion, Waveshare 1.8 AMOLED)
- `flasher/**` → `.github/workflows/flasher.yml` → the page itself

Firmware is compiled with arduino-cli and esp32 core 3.2.0 into a 4 MB image that runs on any S3. The page reads the arm and camera files from `https://jobot101.github.io/xarm/`.

**Nothing secret goes in this repo:** it and its Pages site are public. WiFi passwords and MQTT logins are typed on each board's page and kept in its flash.
