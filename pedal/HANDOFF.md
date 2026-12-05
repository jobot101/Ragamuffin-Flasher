# Foot pedal (Tribe of Abraham MIDI pedal) + Hall BOX link

- Hardware: ESP32-S3 Super Mini, 4 footswitches on GPIO 9/10/11/12 (active low), one NeoPixel on GPIO 13. USB name "Tribe Pedal", VID 303A PID 8030.
- Firmware: the open-source pedal firmware (MIT), github.com/tribeofabraham/midi-foot-pedal @ a70e8ad (`src/main.cpp` -> `pedal.ino`, the rest as is).
  Ragamuffin additions are `hallbox.cpp/.h` and the lines marked "Ragamuffin" in `pedal.ino` and `config.cpp`.
- **Hall BOX link:** the pedal joins the hall Wi-Fi and drives the chimes BOX's stored shows over HTTP, with no computer.
  Button 1 = start/stop "Run Rudolph Run", 2 = start/stop "Freak Out", 3 = next show, 4 = stop everything (owner: no pause needed).
- Four lights, one per button, assumed chained on GPIO 13 (LED_COUNT 4); at power-up they light 1..4 in turn.
  All dim red = no hall Wi-Fi, all dim amber = BOX not answering, dim blue = ready; light 1/2 green = its show is playing,
  light 3 green = another show is playing, light 4 dim red. A tap flashes its light white; a failed tap shows red for 1.5 s.
  The pedal polls the BOX's `/songs` every 2 s so the lights follow shows started from the BOX page too.
- Set the hall Wi-Fi over USB (USB serial port next to the MIDI port, `/dev/cu.usbmodem*` on a Mac): `wifi<TAB>ssid<TAB>password`; `status` prints JSON.
- Or from a phone: join the pedal's own Wi-Fi (named after the pedal, open), open `http://192.168.4.1/hall`, type the hall Wi-Fi name + password, Save.
  Settings are in NVS namespace `hall` (`on ssid wpass host ip a b`); the password is never in the repo.
- The BOX is `hall-chimes.local` (mDNS) with `192.168.1.246` as the fallback. Show names are matched to `/songs` ignoring case.
- Wi-Fi now starts on a plain charger too (3 s after boot if no USB host); the original firmware only started it with a computer attached.
- Download mode: hold buttons 1 + 4 while plugging in (LED flashes yellow). Flashing only the app at 0x10000 keeps the pedal's settings.
