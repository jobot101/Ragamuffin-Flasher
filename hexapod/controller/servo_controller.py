"""Local controller for the hexapod servo board on COM7.

Channels 0, 1, and 2 only. Pulse width stays in 1300-1700 us.
The server slews about 10 us every 50 ms. The first command to a
channel is 1500 us, because a limp servo jumps to its first pulse.

Run: python controller/servo_controller.py [COMx]   (default COM7)
Then open http://127.0.0.1:8765
"""

import json
import sys
import threading
import time
import webbrowser
from collections import deque
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import serial

PORT = sys.argv[1] if len(sys.argv) > 1 else "COM7"
HTTP_PORT = 8765
BAUD = 115200
CHANNELS = (0, 1, 2)
US_MIN = 1300
US_MAX = 1700
CENTER = 1500
STEP_US = 10
STEP_S = 0.05

PAGE = r"""<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Hexapod servos</title>
<style>
  :root {
    --bg: #1a1c19;
    --panel: #242824;
    --ink: #f2f0e9;
    --muted: #a7aaa0;
    --line: #3a4038;
    --amber: #e2a53a;
    --amber-dim: #8a6420;
    --ok: #8fbf7a;
    --bad: #e06a5c;
  }
  * { box-sizing: border-box; }
  body {
    margin: 0;
    background: var(--bg);
    color: var(--ink);
    font: 16px/1.4 "Segoe UI", sans-serif;
  }
  header, main, footer { width: min(880px, calc(100% - 32px)); margin: 0 auto; }
  header { padding: 28px 0 8px; display: flex; justify-content: space-between; gap: 16px; align-items: end; }
  h1 { font-size: 28px; font-weight: 650; margin: 0; letter-spacing: -0.03em; }
  .sub { color: var(--muted); margin: 4px 0 0; }
  #status {
    border: 1px solid var(--line);
    border-radius: 999px;
    padding: 6px 12px;
    color: var(--muted);
    white-space: nowrap;
  }
  #status.ready { color: var(--ok); border-color: #3e5a36; }
  #status.bad { color: var(--bad); border-color: #6a3832; }
  main { display: grid; gap: 14px; padding: 18px 0; }
  .card {
    background: var(--panel);
    border: 1px solid var(--line);
    border-radius: 16px;
    padding: 16px 18px 14px;
  }
  .top { display: flex; justify-content: space-between; align-items: baseline; gap: 12px; }
  .name { font-size: 18px; font-weight: 650; }
  .actual { font-variant-numeric: tabular-nums; color: var(--amber); font-size: 20px; }
  .actual.limp { color: var(--muted); font-size: 16px; }
  input[type=range] {
    -webkit-appearance: none;
    appearance: none;
    width: 100%;
    height: 28px;
    margin: 14px 0 6px;
    background: transparent;
  }
  input[type=range]:focus { outline: none; }
  input[type=range]::-webkit-slider-runnable-track {
    height: 8px;
    background: linear-gradient(90deg, var(--amber-dim), var(--amber));
    border-radius: 99px;
  }
  input[type=range]::-webkit-slider-thumb {
    -webkit-appearance: none;
    width: 22px;
    height: 22px;
    margin-top: -7px;
    border-radius: 50%;
    background: var(--ink);
    border: 2px solid var(--amber);
    cursor: pointer;
  }
  .scale { display: flex; justify-content: space-between; color: var(--muted); font-size: 13px; }
  .row { display: flex; justify-content: space-between; align-items: center; margin-top: 10px; }
  button {
    background: #31362f;
    color: var(--ink);
    border: 1px solid var(--line);
    border-radius: 10px;
    padding: 8px 14px;
    font: inherit;
    cursor: pointer;
  }
  button:hover { border-color: var(--muted); }
  button.danger { background: #6e322c; border-color: #6e322c; }
  footer { padding-bottom: 28px; }
  .actions { display: flex; justify-content: space-between; align-items: center; gap: 12px; margin-bottom: 12px; }
  .note { color: var(--muted); font-size: 14px; margin: 0; }
  pre {
    margin: 0;
    min-height: 120px;
    max-height: 220px;
    overflow: auto;
    background: #101210;
    color: #c8cbbf;
    border-radius: 12px;
    padding: 12px;
    font: 13px/1.45 Consolas, monospace;
    white-space: pre-wrap;
  }
</style>
</head>
<body>
<header>
  <div>
    <h1>Hexapod servos</h1>
    <p class="sub">Channels 0–2 on COM7. Travel stays inside 1300–1700 µs, about ±18°.</p>
  </div>
  <div id="status">Connecting…</div>
</header>
<main id="cards"></main>
<footer>
  <div class="actions">
    <p class="note">The first signal on a channel jumps that servo to center, then it eases to the slider. Closing this program lets the board reset and the servos go limp.</p>
    <button class="danger" id="off" type="button">Release all</button>
  </div>
  <pre id="log"></pre>
</footer>
<script>
const channels = [0, 1, 2];
const cards = document.getElementById("cards");
const statusEl = document.getElementById("status");
const logEl = document.getElementById("log");
const sliders = {};
let lastSend = 0;
let pending = null;

for (const ch of channels) {
  const card = document.createElement("section");
  card.className = "card";
  card.innerHTML = `
    <div class="top">
      <div class="name">Channel ${ch}</div>
      <div class="actual limp" id="actual-${ch}">limp</div>
    </div>
    <input id="slider-${ch}" type="range" min="1300" max="1700" step="10" value="1500" aria-label="Channel ${ch} pulse width">
    <div class="scale"><span>1300 µs</span><span id="target-${ch}">slider 1500 µs · 0°</span><span>1700 µs</span></div>
    <div class="row"><span></span><button type="button" id="center-${ch}">Ease to center</button></div>`;
  cards.appendChild(card);
  const slider = card.querySelector("input");
  sliders[ch] = slider;
  slider.addEventListener("input", () => {
    showTarget(ch, Number(slider.value));
    queue(ch, Number(slider.value));
  });
  slider.addEventListener("change", () => send(ch, Number(slider.value)));
  card.querySelector("button").addEventListener("click", () => {
    slider.value = "1500";
    showTarget(ch, 1500);
    send(ch, 1500);
  });
}

function showTarget(ch, us) {
  const deg = Math.round((us - 1500) / 100 * 9);
  const sign = deg > 0 ? "+" : "";
  document.getElementById("target-" + ch).textContent = `slider ${us} µs · ${sign}${deg}°`;
}

function queue(ch, us) {
  pending = { ch, us };
  const now = Date.now();
  if (now - lastSend > 80) {
    lastSend = now;
    const job = pending;
    pending = null;
    send(job.ch, job.us);
  } else {
    setTimeout(() => {
      if (!pending) return;
      const job = pending;
      pending = null;
      lastSend = Date.now();
      send(job.ch, job.us);
    }, 90);
  }
}

function send(ch, us) {
  fetch("/api/target", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ ch, us })
  }).catch(() => {});
}

document.getElementById("off").addEventListener("click", () => {
  fetch("/api/off", { method: "POST" }).then(() => {
    for (const ch of channels) {
      sliders[ch].value = "1500";
      showTarget(ch, 1500);
    }
  });
});

function apply(state) {
  statusEl.className = "";
  if (!state.connected) {
    statusEl.textContent = state.error || "Serial closed";
    statusEl.classList.add("bad");
  } else if (!state.ready) {
    statusEl.textContent = "Board is booting";
  } else {
    statusEl.textContent = "Ready · " + state.port;
    statusEl.classList.add("ready");
  }
  for (const ch of channels) {
    const pos = state.positions[String(ch)];
    const el = document.getElementById("actual-" + ch);
    if (pos == null) {
      el.textContent = "limp";
      el.classList.add("limp");
    } else {
      const deg = Math.round((pos - 1500) / 100 * 9);
      const sign = deg > 0 ? "+" : "";
      el.textContent = `${pos} µs · ${sign}${deg}°`;
      el.classList.remove("limp");
    }
    const slider = sliders[ch];
    if (document.activeElement !== slider && state.targets[String(ch)] != null) {
      slider.value = String(state.targets[String(ch)]);
      showTarget(ch, state.targets[String(ch)]);
    }
  }
  logEl.textContent = (state.log || []).join("\n");
}

async function poll() {
  try {
    const state = await fetch("/api/state").then(r => r.json());
    apply(state);
  } catch (err) {
    statusEl.textContent = "Controller page lost the server";
    statusEl.className = "bad";
  }
}
poll();
setInterval(poll, 250);
</script>
</body>
</html>
"""


class Board:
    def __init__(self):
        self.lock = threading.Lock()
        self.ser = None
        self.running = True
        self.ready = False
        self.boot_seen = False
        self.error = ""
        self.opened_at = 0.0
        self.positions = {ch: None for ch in CHANNELS}
        self.targets = {ch: None for ch in CHANNELS}
        self.log = deque(maxlen=30)
        self.reader = threading.Thread(target=self._read_loop, name="servo-read", daemon=True)
        self.slewer = threading.Thread(target=self._slew_loop, name="servo-slew", daemon=True)

    def start(self):
        try:
            ser = serial.Serial()
            ser.port = PORT
            ser.baudrate = BAUD
            ser.timeout = 0.05
            ser.dtr = False
            ser.rts = False
            ser.open()
            self.ser = ser
            self.opened_at = time.time()
            self._note(f"opened {PORT}")
        except serial.SerialException as exc:
            self.error = f"{PORT} is busy or missing ({exc})"
            self._note(self.error)
            return
        self.reader.start()
        self.slewer.start()

    def stop(self):
        self.running = False
        ser = self.ser
        if ser is not None:
            try:
                ser.close()
            except serial.SerialException:
                pass

    def _note(self, line):
        text = line.strip()
        if not text:
            return
        self.log.append(text)
        print(text, flush=True)

    def _send(self, line):
        ser = self.ser
        if ser is None:
            return
        ser.write((line + "\r\n").encode())

    def set_target(self, ch, us):
        if ch not in CHANNELS:
            raise ValueError("channel must be 0, 1, or 2")
        us = int(us)
        if us < US_MIN or us > US_MAX:
            raise ValueError(f"pulse must be {US_MIN}-{US_MAX} us")
        with self.lock:
            self.targets[ch] = us

    def release_all(self):
        with self.lock:
            for ch in CHANNELS:
                self.targets[ch] = None
                self.positions[ch] = None
        if self.ser is not None and self.ready:
            self._send("off")
            self._note("release all")

    def snapshot(self):
        with self.lock:
            return {
                "connected": self.ser is not None and self.error == "",
                "ready": self.ready,
                "port": PORT,
                "error": self.error,
                "min": US_MIN,
                "max": US_MAX,
                "positions": {str(ch): self.positions[ch] for ch in CHANNELS},
                "targets": {str(ch): self.targets[ch] for ch in CHANNELS},
                "log": list(self.log),
            }

    def _mark_ready(self, line):
        if "cmds:" in line or "init done" in line:
            self.boot_seen = True
            self.ready = True
            return
        if not self.ready and (
            "hexapod servo board" in line or line.startswith("wifi:") or line.startswith("dbg:")
        ):
            self.boot_seen = True

    def _read_loop(self):
        buf = b""
        while self.running and self.ser is not None:
            try:
                chunk = self.ser.read(512)
            except serial.SerialException as exc:
                self.error = str(exc)
                self._note(self.error)
                return
            if chunk:
                buf += chunk
                while b"\n" in buf:
                    raw, buf = buf.split(b"\n", 1)
                    line = raw.decode("utf-8", "replace").strip()
                    if not line:
                        continue
                    self._note(line)
                    self._mark_ready(line)
            elif not self.ready:
                waited = time.time() - self.opened_at
                if self.boot_seen and waited > 25:
                    self.ready = True
                    self._note("boot wait finished")
                elif not self.boot_seen and waited > 3:
                    self.ready = True
                    self._note("board already running")

    def _slew_loop(self):
        while self.running:
            if self.ser is None or not self.ready:
                time.sleep(0.05)
                continue
            moved = False
            with self.lock:
                plan = []
                for ch in CHANNELS:
                    target = self.targets[ch]
                    if target is None:
                        continue
                    current = self.positions[ch]
                    if current is None:
                        plan.append((ch, CENTER))
                    elif current != target:
                        step = STEP_US if target > current else -STEP_US
                        nxt = current + step
                        if (step > 0 and nxt > target) or (step < 0 and nxt < target):
                            nxt = target
                        plan.append((ch, nxt))
            for ch, us in plan:
                try:
                    self._send(f"{ch} {us}")
                except serial.SerialException as exc:
                    self.error = str(exc)
                    self._note(self.error)
                    return
                with self.lock:
                    if self.targets[ch] is not None:
                        self.positions[ch] = us
                moved = True
                time.sleep(STEP_S)
            if not moved:
                time.sleep(0.05)


class Handler(BaseHTTPRequestHandler):
    board = None

    def log_message(self, fmt, *args):
        return

    def _json(self, code, payload):
        body = json.dumps(payload).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path.split("?", 1)[0] == "/":
            body = PAGE.encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path.split("?", 1)[0] == "/api/state":
            self._json(200, self.board.snapshot())
            return
        self._json(404, {"error": "not found"})

    def do_POST(self):
        path = self.path.split("?", 1)[0]
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b"{}"
        try:
            data = json.loads(raw.decode() or "{}")
        except json.JSONDecodeError:
            self._json(400, {"error": "bad json"})
            return
        try:
            if path == "/api/target":
                self.board.set_target(int(data["ch"]), int(data["us"]))
            elif path == "/api/off":
                self.board.release_all()
            else:
                self._json(404, {"error": "not found"})
                return
        except (KeyError, TypeError, ValueError) as exc:
            self._json(400, {"error": str(exc)})
            return
        self._json(200, self.board.snapshot())


def main():
    board = Board()
    Handler.board = board
    board.start()
    server = ThreadingHTTPServer(("127.0.0.1", HTTP_PORT), Handler)
    url = f"http://127.0.0.1:{HTTP_PORT}"
    print(f"controller at {url}", flush=True)
    threading.Timer(0.6, lambda: webbrowser.open(url)).start()
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        board.stop()
        server.shutdown()


if __name__ == "__main__":
    main()
