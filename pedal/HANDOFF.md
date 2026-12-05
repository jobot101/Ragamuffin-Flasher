# Foot pedal (Tribe of Abraham MIDI pedal) + Hall BOX link

- Hardware: ESP32-S3 Super Mini, 4 footswitches on GPIO 9/10/11/12 (active low), one NeoPixel on GPIO 13. USB name "Tribe Pedal", VID 303A PID 8030.
- Firmware: the open-source pedal firmware (MIT), github.com/tribeofabraham/midi-foot-pedal @ a70e8ad (`src/main.cpp` -> `pedal.ino`, the rest as is).
  Ragamuffin additions are `hallbox.cpp/.h` and the lines marked "Ragamuffin" in `pedal.ino` and `config.cpp`.
- **Hall BOX link:** the pedal joins the hall Wi-Fi and drives the chimes BOX's stored shows over HTTP, with no computer.
  Button 1 = start/stop "Run Rudolph Run", 2 = start/stop "Freak Out", 3 = "yes" (two dings), 4 = "no" (one ding); a ding = cowbell out 5 + hi-hat 61 + open hat 62 (the brightest metal; the bell made it too low); cues are `YES`/`NO` in hallbox.cpp (owner: no pause needed).
- Four lights, one per button. The wiring isn't known yet: the stock build showed nothing on GPIO 13 x4 (2026-12-05).
  "Find the lights" (page button or serial `findlights`) tries each free pin as WS2812 data then as a plain LED, 1.2 s each;
  the user taps a button when lights come on (for plain LEDs, the button under the lit one). Saved in NVS `hall` `lpin lcnt pp0..pp3`.
  Colours: all red = no hall Wi-Fi, all amber = BOX not answering, ready = 1-3 blue + 4 red; light 1/2 green = its show is playing,
  light 3 green (yes), light 4 red (no). A tap flashes its light white; a failed tap shows red for 1.5 s.
  The pedal polls the BOX's `/songs` every 2 s so the lights follow shows started from the BOX page too.
- Set the hall Wi-Fi over USB (USB serial port next to the MIDI port, `/dev/cu.usbmodem*` on a Mac): `wifi<TAB>ssid<TAB>password`; `status` prints JSON.
- Or from a phone: join the pedal's own Wi-Fi (named after the pedal, open), open `http://192.168.4.1/hall`, type the hall Wi-Fi name + password, Save.
  Settings are in NVS namespace `hall` (`on ssid wpass host ip a b`); the password is never in the repo.
- The BOX is `hall-chimes.local` (mDNS) with `192.168.1.246` as the fallback. Show names are matched to `/songs` ignoring case.
- Wi-Fi now starts on a plain charger too (3 s after boot if no USB host); the original firmware only started it with a computer attached.
- **Update over Wi-Fi** (since 2026-12-05, like the other hall boards): the pedal's page `http://<pedal ip>/hall` (or `tribepedal.local/hall`)
  -> Install latest (the phone fetches `pedal.bin` from Pages and posts it to `/update`), or upload a file, or from a computer:
  `curl -F "f=@pedal.bin" http://tribepedal.local/update`. Lights go purple while it installs; settings are kept.
- Download mode (USB, only needed if Wi-Fi updates fail): hold buttons 1 + 4 while plugging in (LED flashes yellow). Flashing only the app at 0x10000 keeps the pedal's settings.
