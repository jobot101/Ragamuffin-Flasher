# CLAUDE.md — ragamuffin-flasher

The phone flasher for Ragamuffin Hall's ESP32-S3 boards, plus the Hall bell-machine firmware. It was moved out of `jobot101/xarm` on Nov 2 2026. Muffin (the arm) and its camera are still built in xarm; this page only reads their files. README.md covers what the owner sees.

## The owner works from an Android phone

GitHub Actions is the build machine. Ship a change by pushing to `main`, then reading the Actions log. Don't expect a local Arduino toolchain.

## Layout

- **`flasher/`:** a Vite page using esptool-js. The transport depends on the browser:
  - Android Chrome → WebUSB, through `web-serial-polyfill` for 303A (native USB) or esptool-js's WebUSBSerialPort for CH340.
  - Desktop → Web Serial.
  - Keep baud at 115200.
  - `BOARDS` in `main.js`: `arm`/`cam` read from `https://jobot101.github.io/xarm/` (CORS `*`); `sol`/`chime`/`chimebox`/`window` read from `./sol/`, `./chime/`, `./chimebox/` and `./window/`.
  - Every board except `arm` gets a full erase and a write of all 4 parts.
- **`solenoid/`:** a one-MOSFET solenoid tester. See `solenoid/HANDOFF.md` (hardware, wiring, settings, what's still unverified).
- **`chime/`:** the bell machine (`chime.ino`).
  - **Inputs:** DIN MIDI on GPIO 18, plus contact-closure triggers.
  - **Outputs:** 4× Adafruit MCP23017 solenoid drivers at 0x20–0x23, on I2C SDA 8 / SCL 9. They drive 25 tubes from MIDI note 48. At most 4 coils are on at once (24 V supply limit).
  - **Core 1** runs MIDI and coil timing only. **Core 0** runs WiFi, the web page, MQTT and updates. Page and MQTT notes reach core 1 through `netToChimes`. Never drive a coil from core 0.
  - **Network**, the same as the solenoid:
    - its own AP "Chimes" / ragamuffin at 192.168.4.1, always on, with a captive DNS;
    - a paced join to the hall WiFi (ClarkShop preset), reachable at hall-chimes.local;
    - an MQTT broker set on the page (blank = off), under topics `ragamuffin/hall/chimes/{note,mute,status,played}`;
    - **Install latest** posts to `/update`, and the coils stay muted while it writes.
  - **NVS namespace `chime`:** `ssid wpass mhost mport muser mpass`.
- **`window/`:** the hall pixel lights — one firmware for the rose-window ring and the stairs (board name per board; `window.ino`, start with `window/HANDOFF.md`). Started Nov 24 2026 as the stair lights. One colour + one brightness for the whole ring, plus a Test mode.
  - FastLED on **GPIO 4** (+ **GPIO 5**, 0 px = off); pixel counts are NVS settings (a change restarts). Colour order is applied in software, so a new reel is a setting.
  - A supply limit in mA cuts brightness; LEDs run on core 1 (loop), WiFi/web/MQTT/updates on core 0 (`netTask`), LEDs hold still during an update.
  - Network like the solenoid: AP "Window" (open, no password — owner's call) named after the board, STARLINK (hall) + ClarkShop presets, `hall-<name>.local` (name is a page setting, NVS `name`, default `window`; the stairs board is `stairs`), MQTT `ragamuffin/hall/<name>/{set,state,status}`.
  - **Phone page = `window/app/`** (Vite + React, one file). `npm run build` there writes `window/page.h` as gzip bytes (served with `Content-Encoding: gzip`); CI runs it before compiling. Edit `window/app/src/App.jsx`, never `page.h`. `BOARD=http://<ip> npm run dev` runs it on a computer against a real board.
  - **NVS namespace `stairs`** (kept from the stair-lights start, so moved boards keep settings): `nA nB ord lim pma trim fade rings sync r g b bri test mode spd ssid wpass mhost mport muser mpass`. Rings: lengths on GPIO 4 in wiring order (`r` = reversed); Test draws one virtual ring (256) and lays it on every ring by angle when `sync` is on.
- **`stairs/`:** the hall stair lights — the window firmware cut down for the stairs (no rings, ring sync or logo modes; 11 modes). `stairs.ino` + `stairs/app/` (React page → gzipped `page.h`, same as window). Start with `stairs/HANDOFF.md`. Default name `stairs`, AP "Stairs", NVS namespace `stairs` (same keys minus `rings`/`sync`). Flasher button **Hall stairs** (blue). Updates from `.../Ragamuffin-Flasher/stairs/`.
- **`drumseq/`:** the drum sequencer: phone page, USB + DIN MIDI, solenoids through the Adafruit MCP23017 driver at 0x20 (SDA 8 / SCL 9). Start with `drumseq/HANDOFF.md`. Flasher button **Drum** (red), published to `drum/`.
- **`drumpad/`:** the 4-piezo drum pad on a XIAO ESP32-S3. It is the pin finder for now (results on the pad's OLED). Start with `drumpad/HANDOFF.md`. Flasher button **Drum pad** (green), published to `pad/`.
- **`pedal/`:** the Tribe of Abraham 4-button MIDI foot pedal (open firmware) plus a Hall BOX link: it joins the hall Wi-Fi and plays/pauses the BOX's shows. Start with `pedal/HANDOFF.md`. Published to `pedal/` (no flasher button yet).
- **`hexapod/`:** the hexapod servo tester (Freenove board, 2x PCA9685) on an ESP32-S3 N16R8, plus a PC slider controller in `hexapod/controller/`. Start with `hexapod/HANDOFF.md`. Flasher button **Servos** (blue), published to `servo/`.
- **`legacy/`:** the Legacy Companion, a pocket visit timer for Legacy Osteopathic on the Waveshare ESP32-S3-Touch-AMOLED-1.8 V1. Start with `legacy/HANDOFF.md`. Flasher button **Legacy** (green), published to `legacy/`.
- **`chime_box/`:** the hall chimes' control firmware on the original **ESP32-S3-BOX** (TT21100 touch, ILI9342C, ES8311 speaker) and its dock. Modular since 2026-11-08. **Solenoids only since 2026-11-20** (owner: "chimes driven by a sequencer machine and app"): Verna's voice, DIN MIDI in, pedals, arm, radar and CSI are gone; don't add them back. The one exception, by the owner's request on 2026-12-17: USB drum pads (`pads.cpp`). Published from the BOX's local builds on 2026-12-04:
  - **Read first:**
    - `chimes.h` is the shared contract.
    - `DESIGN.md` is the spec and the safety rules.
    - `ROUND2.md` covers power sense, wear, record and presets (its Verna/MIDI/pedal parts are history).
    - `BRAND-UI.md` is the Ragamuffin Workshop look.
  - **Modules:**
    - `core.cpp`: core 1, the only code that writes a coil.
    - `config.cpp`: NVS.
    - `net.cpp`: WiFi, web, MQTT and serial.
    - `page.cpp`: the phone page.
    - `testpage.cpp`: `/test`, which cycles through every connected solenoid.
    - `cal.cpp`: sweep, tune and walk.
    - `ui.cpp`: the screen, HOME / COILS / PLAY / PANIC.
    - `audio.cpp`: the BOX speaker (PC music stream) and mics (calibration sweep, `/mic` stream to the PC).
    - `stream.cpp`: the PC music stream (UDP), strikes timed on the speaker's sample clock.
    - `show.cpp`: whole songs stored on FAT (`/song`), played from the BOX with no PC.
    - `servo.cpp`: servo shakers. Show outputs 65–96 are servo channels 0–31 on the hexapod servo board; core 1 queues each hit and a core-0 task sends `hit <ch> <vel>` by UDP (port 47720) to the host in `/servo` (NVS `svh`/`svp`, default `hexapod`). The servo board never goes on the driver bus (it locks up at 400 kHz).
    - `simple.cpp`: the simple big-button page at `/` (the full page is at `/full`).
    - `lights.cpp`: WS2812 lights that follow the beat (24-LED ring on G39, 8x32 panel on G12); read-only on strikes.
    - `pads.cpp`: USB drum pads. With NVS `usbh` = 1 (the default) the BOX's own USB-C is a **USB host**: no USB serial, updates over WiFi only; `/pads?on=0` gives serial back after a restart. The pad (an Akai LPD8 mk2, or the shop's XIAO M0 pad) goes through a powered hub, since the BOX gives no 5 V on its USB. Each note-on becomes one `sendMsg(M_EXACT)`: pads 1–8 → outputs `pout` (default 25–32), notes `pnote` (default 36–43), velocity × `pboost`, knob K*n* (CC `pkcc`, default 70–77) raises pad *n*'s strike from the output's full to its cap. A crosstalk filter, `/pads?learn=1`, and `/padpage` (the phone page). USB host errors are copied into the `/status` log as `esp: ...`. Known: a hub attached at boot sometimes fails to start and only a physical replug helps (`/pads?replug=1` hasn't worked with that hub, and once restarted the BOX).
  - **Generated files:** `presets.cpp` (the Tribe of Abraham presets, MIT). Regenerate them with `chime_box/tools/`; never hand-edit them.
  - **Pins:**
    - Drivers: MCP23017 0x20–0x27 on SDA 41 / SCL 40, up to 64 outputs. Outputs 1–25 are the tubes.
    - Panel PANIC button on G10. BOOT is panic. Lights on G39 (ring) and G12 (panel).
    - The tester MOSFET is on G9. Never put a pull-up (pedal, power sense or button) on G9.
    - The BOX's own pins are LCD 4/5/6/7/45/48, I2C 8/18, touch INT 3 and audio 2/15/16/17/46/47. Never use them for anything else.
  - **Safety:**
    - A 60 ms hard cap (`HARD_CAP_US`, raised from 30 by the owner on 2026-11-20 for the kick), each output's own cap below it, no hold anywhere.
    - A supply budget in mA, a heat bucket per coil, and an off gap before the next strike.
    - A flash-write hold around every NVS or OTA write.
    - Everything off at boot (`driversOffNow` first) and on panic.
    - Every 2 s, while no coil is on, each OK board's IODIR is read back: a board that lost its own power still ACKs but is back to all inputs, so it is set up again (off first).
  - **Never put the plain `chime.bin` on a BOX:** it drives the screen's pins. Install latest only accepts a manifest with `"box": true`.
  - **NVS:** namespace `chime`; DESIGN.md and ROUND2.md list the keys. USB serial `wifi<TAB>ssid<TAB>pass` sets the hall WiFi, and `help` lists the bench commands.
  - **Local OTA from the PC:**

    ```
    curl -F "f=@chime_box.ino.bin" http://hall-chimes.local/update
    ```

    After it, check `/status` `fw`.

## Build / publish

| Path | Workflow | Publishes to gh-pages |
|---|---|---|
| `solenoid/**` | `solenoid.yml` | `sol/` (`keep_files`) |
| `chime/**` | `chime.yml` | `chime/` (`keep_files`) |
| `chime_box/**` | `chimebox.yml` | `chimebox/` (`keep_files`); 16 MB, PSRAM opi, `app3M_fat9M_16MB`, **core 3.3.10** (USB hub support for the pads) |
| `window/**` | `window.yml` | `window/` (`keep_files`) |
| `stairs/**` | `stairs.yml` | `stairs/` (`keep_files`) |
| `drumseq/**` | `drumseq.yml` | `drum/` (`keep_files`); 16 MB, PSRAM opi, `app3M_fat9M_16MB`, USB-OTG (TinyUSB MIDI) |
| `drumpad/**` | `drumpad.yml` | `pad/` (`keep_files`); 4 MB like the solenoid, + Adafruit SSD1306/GFX |
| `hexapod/**` | `hexapod.yml` | `servo/` (`keep_files`); 16 MB + OPI PSRAM like the drum |
| `legacy/**` | `legacy.yml` | `legacy/` (`keep_files`); 16 MB, PSRAM opi, `app3M_fat9M_16MB`, core 3.3.10 |
| `pedal/**` | `pedal.yml` | `pedal/` (`keep_files`); 4 MB, USB-OTG (TinyUSB MIDI), + Adafruit NeoPixel, **core 3.1.0** (lights dark on 3.2.0) |
| `flasher/**` | `flasher.yml` | the page root (`keep_files`) |

- **Firmware builds:** arduino-cli with esp32 core 3.2.0, FQBN `esp32:esp32:esp32s3:CDCOnBoot=cdc,PSRAM=disabled,FlashSize=4M,PartitionScheme=default,FlashMode=dio`.
- **Versions:** CI writes `<dir>/version.h` with `FW_VERSION` = the short SHA (gitignored). That's the same value as `manifest.json` `version`, which is how a board's page knows it's up to date.
- **Every publish job shares the `gh-pages` concurrency group.** Never use `force_orphan` here: it would wipe the other folders.

## Rules

- **Nothing secret in the repo or on Pages** (both public): no WiFi passwords, MQTT logins or OTA passwords. They're typed on the board's page and kept in NVS.
- **Keep xarm's paths:** `https://jobot101.github.io/xarm/fw/` and `/cam/` belong to xarm. Muffin's auto-update and the old flasher at `/xarm/` still use them.
- **Keep it plain:** the Ragamuffin Hall voice and plain words on the page.
- **Page design = the Ragamuffin Hall logo.** `brand/BRAND.md` is the spec and `brand/ragamuffin-hall-logo.png` the original; match it, don't reinterpret it.
  - White paper, black ink outlines, flat glass colours: red #c62b29, yellow #fdcd09, blue #60b6e5, green #8dad3e, ink #060709.
  - New Rocker for the wordmark and headings (a stand-in for the logo's face), Alegreya Sans for the UI. Both are self-hosted through @fontsource.
  - **`flasher/rose.js`** draws the window exactly. It's used by the page and by `brand/ragamuffin-hall-window.svg`; regenerate that file if rose.js changes.
  - While flashing, the petals go white and get coloured in as progress (`roseFill`). The progress bar uses the ring's red/blue dashes.
  - **Board colours:** arm = yellow, camera = blue, solenoid = green, chimes and Chimes BOX = red, window lights = yellow, stair lights = blue (`body[data-board]` → `--gem` fills the Flash button). A new board needs a colour from those four.
