#!/usr/bin/env python3
"""Turn a drum MIDI file into a BOX show (a hit list) and optionally upload it.

    python show_from_midi.py "Backyard Show.mid"                 # writes "Backyard Show.txt"
    python show_from_midi.py "Backyard Show.mid" --box 192.168.1.246   # also uploads it as "Backyard Show"
    python show_from_midi.py song.mid --name "Opener" --box hall-chimes.local

Hit list format (what POST /song?name= takes): one hit per line, "<ms> <output> <velocity> [<exact pulse ms>]".
The note map and bell articulations are the ones in drum-box-tools/play_midi.py (Nov 25 2026); the /full page
does the same conversion in the browser. Keep the three in step.
"""
import sys, struct, os, argparse, urllib.request, urllib.parse

NOTE_MAP = {48: 1, 49: 2, 50: 3, 51: 4, 45: 57, 47: 58, 46: 59, 52: 60}
GM = {35: 1, 36: 1, 37: 3, 38: 3, 39: 3, 40: 3, 41: 57, 43: 57, 45: 57, 47: 58, 48: 58, 50: 2,
      42: 4, 44: 4, 46: 4, 49: 4, 51: 4, 52: 4, 53: 60, 55: 4, 57: 4, 59: 4, 54: 59, 56: 60, 69: 59, 70: 59, 82: 59,
      80: 60, 81: 60}
MAXHITS = 3
BELL = 60
BELL_ART = {
    72: [(0, 'v')],
    73: [(0, 11), (0.35, 60)],
    74: [(0, 60)],
    75: [(0, 5), (0.035, 11)],
    76: [(0, 11), (0.12, 8)],
    77: [(0, 11), (0.2, 6), (0.3, 6)],
    78: [(i * 0.07, 5) for i in range(8)],
    79: [(0, 12), (0.25, 10), (0.56, 8), (0.93, 6), (1.36, 5)],
    71: [(0.0, 5.0), (0.13, 5.0), (0.257, 5.1), (0.382, 5.1), (0.503, 5.2), (0.622, 5.3), (0.738, 5.5), (0.851, 5.6),
         (0.962, 5.8), (1.069, 6.0), (1.174, 6.2), (1.276, 6.4), (1.375, 6.6), (1.472, 6.8), (1.565, 7.1), (1.656, 7.4),
         (1.744, 7.7), (1.829, 8.0), (1.912, 8.3), (1.991, 8.7), (2.068, 9.0), (2.142, 9.4), (2.213, 9.8), (2.282, 10.2),
         (2.347, 10.6), (2.41, 11.0), (2.52, 11)],
    80: [(0, 60)], 81: [(0, 'v')],
}


def read_midi(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'MThd', 'not a MIDI file'
    _, fmt, ntrk, div = struct.unpack('>IHHH', d[4:14])
    p = 14; evs = []; tempos = [(0, 500000)]
    for _ in range(ntrk):
        assert d[p:p + 4] == b'MTrk'
        ln = struct.unpack('>I', d[p + 4:p + 8])[0]; q = p + 8; end = q + ln; p = end
        tick = 0; run = 0

        def vl():
            nonlocal q
            v = 0
            while True:
                b = d[q]; q += 1; v = (v << 7) | (b & 0x7f)
                if not b & 0x80:
                    return v
        while q < end:
            tick += vl(); st = d[q]
            if st == 0xff:
                typ = d[q + 1]; q += 2; l = vl()
                if typ == 0x51:
                    tempos.append((tick, int.from_bytes(d[q:q + 3], 'big')))
                q += l; continue
            if st in (0xf0, 0xf7):
                q += 1; l = vl(); q += l; continue
            if st & 0x80:
                run = st; q += 1
            n = 1 if run & 0xf0 in (0xc0, 0xd0) else 2
            a = d[q:q + n]; q += n
            if run & 0xf0 == 0x90 and a[1] > 0:
                evs.append((tick, a[0], a[1]))
    tempos.sort()

    def sec(t):
        s = 0; lt, lus = 0, 500000
        for tt, us in tempos:
            if tt >= t:
                break
            s += (tt - lt) * lus / div / 1e6; lt, lus = tt, us
        return s + (t - lt) * lus / div / 1e6
    return sorted((sec(t), n, v) for t, n, v in evs)


def hits(path):
    groups, extra, unk = {}, [], set()
    for t, n, v in read_midi(path):
        if n in BELL_ART:
            for dt, ms in BELL_ART[n]:
                if ms == 'v':
                    groups.setdefault(round(t, 3), []).append((BELL, v))
                else:
                    extra.append((round(t + dt, 3), BELL, ms))
            continue
        o = NOTE_MAP.get(n, GM.get(n))
        if o is None:
            unk.add(n); continue
        g = groups.setdefault(round(t, 3), [])
        if o not in [x for x, _ in g] and len(g) < MAXHITS:
            g.append((o, v))
    lines = [(t, f'{round(t * 1000)} {o} {v}') for t in groups for o, v in groups[t]]
    lines += [(t, f'{round(t * 1000)} {o} 100 {ms:g}') for t, o, ms in extra]
    lines.sort(key=lambda x: x[0])
    return [l for _, l in lines], sorted(unk)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('midi')
    ap.add_argument('--name', help='show name on the BOX (default: the file name)')
    ap.add_argument('--box', help='BOX address to upload to, e.g. 192.168.1.246')
    ap.add_argument('--out', help='hit list to write (default: next to the MIDI file, .txt)')
    a = ap.parse_args()
    name = (a.name or os.path.splitext(os.path.basename(a.midi))[0])[:31]
    lines, unk = hits(a.midi)
    text = f'# {name}: {len(lines)} hits, from {os.path.basename(a.midi)}\n' + '\n'.join(lines) + '\n'
    out = a.out or os.path.splitext(a.midi)[0] + '.txt'
    open(out, 'w', newline='\n').write(text)
    last = int(lines[-1].split()[0]) if lines else 0
    print(f'{name}: {len(lines)} hits, {last / 1000:.1f} s -> {out}')
    if unk:
        print('skipped notes with no drum:', unk)
    if a.box:
        url = f'http://{a.box}/song?name={urllib.parse.quote(name)}'
        req = urllib.request.Request(url, data=text.encode(), headers={'Content-Type': 'text/plain'}, method='POST')
        try:
            print(urllib.request.urlopen(req, timeout=20).read().decode())
        except urllib.error.HTTPError as e:
            sys.exit(f'BOX said {e.code}: {e.read().decode()}')


if __name__ == '__main__':
    main()
