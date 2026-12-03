# Drum pad: handoff

The 4-piezo drum pad with one push knob and a small screen. It is meant to play the drum sequencer (`drumseq/`) over WiFi.

## Hardware (what's known, 2026-12-03)
- **Board:** Seeed **XIAO ESP32-S3** (8 MB flash, 8 MB PSRAM). It replaced the pad's original XIAO SAMD21 ("LooperABL"), so the wiring is on XIAO pins.
- **Screen:** SSD1306 OLED at **0x3C** on the XIAO I2C pins **D4 = SDA (GPIO 5) / D5 = SCL (GPIO 6)**.
- **Piezos:** probably **D0-D3** (GPIO 1-4). D1-D3 rest at 0 and D0 at about 650. Not confirmed with hits yet.
- **Knob:** probably D8/D9 (GPIO 7/8, pulled high on the pad board) and D6/D7 (GPIO 43/44), with the push maybe on D10 (GPIO 9, floating, so it needs a pull-up). Not confirmed yet.

## This firmware = the pin finder
- At boot the screen shows **PAD TEST**. Hit a pad and it shows **PAD HIT** with the pin and peak. Turn or push the knob and it shows **KNOB?** with the pin and level.
- USB serial (115200) prints the same lines, plus the I2C scan.
- It joins the drum's hotspot **Raga-drumseq** by itself (it came up at 192.168.4.2). Without it, it opens its own **Raga-drumpad** / ragamuffin with the update page at 192.168.4.1/update.

## Next
1. At the pad, read which pin each pad and knob direction shows. Write them down here.
2. Replace this with the real pad firmware: send each hit to the drum (`http://192.168.4.1/do?a=hit&t=<voice>&v=<1-3>`, or UDP later). Use the knob for tempo, push for play/stop and hold for Rec, and show BPM and the last hit on the screen.
3. The old SAMD21 pad had heavy crosstalk between piezos. Expect to need the loudest-in-20-ms pick plus a per-pad gain.
