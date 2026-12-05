# Foot pedal (Tribe of Abraham MIDI pedal) + Hall BOX link

- Hardware: ESP32-S3 Super Mini, 4 footswitches on GPIO 9/10/11/12 (active low), one NeoPixel on GPIO 13. USB name "Tribe Pedal", VID 303A PID 8030.
- Firmware: the open-source pedal firmware (MIT), github.com/tribeofabraham/midi-foot-pedal @ a70e8ad (`src/main.cpp` -> `pedal.ino`, the rest as is).
  Ragamuffin additions are `hallbox.cpp/.h` and the lines marked "Ragamuffin" in `pedal.ino` and `config.cpp`.
- **Hall BOX link:** the pedal joins the hall Wi-Fi and drives the chimes BOX's stored shows over HTTP, with no computer.
  Button 1 = play/pause "Run Rudolph Run", 2 = play/pause "Freak Out", 3 = next show, 4 = stop everything.
  LED: green = playing, amber = paused, blue = next, red = stopped or error (no Wi-Fi / BOX not answering / show missing).
- Set it up from a phone: join the pedal's own Wi-Fi (named after the pedal, open), open `http://192.168.4.1/hall`, type the hall Wi-Fi name + password, Save.
  Settings are in NVS namespace `hall` (`on ssid wpass host ip a b`); the password is never in the repo.
- The BOX is `hall-chimes.local` (mDNS) with `192.168.1.246` as the fallback. Show names are matched to `/songs` ignoring case.
- Wi-Fi now starts on a plain charger too (3 s after boot if no USB host); the original firmware only started it with a computer attached.
- Pause sends `/song/play?i=&from=<ms>` on resume. BOX firmware without `from=` restarts the show from the top.
- Download mode: hold buttons 1 + 4 while plugging in (LED flashes yellow). Flashing only the app at 0x10000 keeps the pedal's settings.
