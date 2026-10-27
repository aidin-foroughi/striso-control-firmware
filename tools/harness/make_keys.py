"""The firmware's scripted key streams, tools/harness/keys/<name>.csv: what the host and virtual board
renders, control_replay, the message path and the bounds tests play (no recorded takes). Each is the
key scanner's stream as tools/record_keys.py writes it, a row per key every 2 ms while it is down and
one at 0 when it comes up:

    t,src,id,pres,velo,x,y        (src 0: a key; id its button; raw 14-bit values)

  staccato  repeated strikes on one key, runs, thirds across the range, soft taps, the lowest and
            highest keys: fast attacks (clipped velocities), short notes, a key struck again
  legato    an overlapping melody with swells and vibrato (x) over a held chord whose timbre (y)
            sweeps, a slow swell bent at its end, slow attacks and releases
  chords    six-key chords struck together, a twelve-key cluster (more keys than the 10 voices),
            held keys struck again, a chord let go at once and the next one at once

Deterministic: only + - * / and floor (no libm), so every OS writes the same bytes. The keys are
the firmware's: src/synth/tuning.h (the layout) and src/app/config_store.cpp (button_number_map).

Usage: python tools/harness/make_keys.py [--check]   (--check: fail unless the files are current)
"""
import math
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT = ROOT / "tools" / "harness" / "keys"
STEP = 0.002  # the stream's interval per key


def table(text, name):
    m = re.search(name + r"\[[^\]]*\]\s*=\s*\{([^}]*)\}", text)
    if not m:
        raise SystemExit(f"make_keys: no {name} table")
    return [int(v) for v in re.findall(r"-?\d+", m.group(1))]


tuning = (ROOT / "src" / "synth" / "tuning.h").read_text()
C0, C1 = table(tuning, "coord0"), table(tuning, "coord1")
KEYS = table((ROOT / "src" / "app" / "config_store.cpp").read_text(), "button_number_map")


def key(semitones):
    """the button playing D + semitones (12-TET), the one nearest the middle column"""
    c = [b for b in KEYS if 12 * C0[b] + 7 * C1[b] == semitones]
    if not c:
        raise SystemExit(f"make_keys: no key plays D{semitones:+d}")
    return min(c, key=lambda b: (abs(C1[b]), b))


PITCHES = sorted({12 * C0[b] + 7 * C1[b] for b in KEYS})


def rnd(x):
    return int(math.floor(x + 0.5))


def clamp(x, lo, hi):
    return lo if x < lo else hi if x > hi else x


def wave(cycles):
    """a sine-like wave (-1 .. 1) of a phase in cycles, without libm"""
    u = (cycles - math.floor(cycles)) * 2.0 - 1.0
    return -4.0 * u * (1.0 - abs(u))


class Press:
    def __init__(self, semis, t0, t1, att=0.01, rel=0.03, peak=0.7, swell=0.0, vib=0.0, rate=5.5, y0=0.0, y1=0.0,
                 x_end=0.0):
        self.b, self.t0, self.t1, self.att, self.rel, self.peak = key(semis), t0, t1, att, rel, peak
        self.swell, self.vib, self.rate, self.y0, self.y1, self.x_end = swell, vib, rate, y0, y1, x_end

    def pres(self, t):
        if t < self.t0 + self.att:
            u = (t - self.t0) / self.att
            return self.peak * u * u * (3.0 - 2.0 * u)
        if t < self.t1:
            return self.peak * (1.0 + self.swell * wave(0.7 * (t - self.t0)))
        held = self.pres(self.t1 - 1e-9)
        return max(held * (1.0 - (t - self.t1) / self.rel), 0.0)

    def rows(self):
        out = []
        phase = (self.b % 7) * 0.0003  # (the keys' messages interleave)
        last_p, last_t = 0, self.t0 + phase - STEP
        j = 0
        while True:
            t = self.t0 + phase + j * STEP
            j += 1
            p = clamp(rnd(self.pres(t) * 8191), 0, 8191)
            end = t >= self.t1 + self.rel or (t > self.t1 and p == 0)
            if end:
                p = 0
            if p == 0 and not end:
                last_p, last_t = p, t
                continue  # (not down yet: the scanner sends nothing)
            velo = clamp(rnd(0.02 * (p - last_p) / (t - last_t)), -8191, 8191)
            since = t - self.t0
            x = self.vib * wave(self.rate * since) * min(since / 0.3, 1.0)
            if self.x_end:
                x += self.x_end * clamp((t - (self.t1 - 0.2)) / 0.2, 0.0, 1.0)
            y = self.y0 + (self.y1 - self.y0) * clamp(since / (self.t1 - self.t0), 0.0, 1.0)
            xr, yr = (0, 0) if end else (clamp(rnd(x * 8191), -8191, 8191), clamp(rnd(y * 8191), -8191, 8191))
            out.append((rnd(t * 10000), self.b, p, velo, xr, yr))
            last_p, last_t = p, t
            if end:
                return out


def staccato():
    ps = []
    t = 0.1
    for i in range(8):  # one key struck again and again, hard and harder
        ps.append(Press(0, t, t + 0.06, att=0.004, rel=0.01, peak=0.7 + 0.03 * i))
        t += 0.15
    for s in [0, 2, 4, 5, 7, 9, 11, 12, 14, 12, 11, 9, 7, 5, 4, 2, 0]:  # a run up and down
        ps.append(Press(s, t, t + 0.07, att=0.008, rel=0.015, peak=0.6))
        t += 0.11
    for s in range(-18, 13, 6):  # thirds across the range
        ps.append(Press(s, t, t + 0.09, att=0.006, rel=0.02, peak=0.75))
        ps.append(Press(s + 4, t + 0.003, t + 0.09, att=0.006, rel=0.02, peak=0.65))
        t += 0.2
    for s in [7, 9, 7, 5]:  # soft taps (the velocities that aren't clipped)
        ps.append(Press(s, t, t + 0.1, att=0.04, rel=0.04, peak=0.25))
        t += 0.25
    ps.append(Press(PITCHES[0], t, t + 0.3, att=0.005, rel=0.05, peak=0.9))  # the lowest and highest keys
    ps.append(Press(PITCHES[-1], t + 0.4, t + 0.7, att=0.005, rel=0.05, peak=0.9))
    return ps


def legato():
    ps = []
    melody = [12, 14, 16, 17, 19, 21, 19, 17, 16, 14, 12, 7]
    t = 0.2
    for i, s in enumerate(melody):  # each note starts 50 ms before the last one lets go
        ps.append(Press(s, t, t + 0.55, att=0.05, rel=0.08, peak=0.55 + 0.02 * (i % 4), swell=0.15, vib=0.3))
        t += 0.5
    for s, y0, y1 in [(-12, -1.0, 1.0), (-5, 1.0, -1.0), (0, -0.5, 0.5)]:  # a chord under it, the timbre sweeping
        ps.append(Press(s, 0.3, 5.0, att=0.2, rel=0.4, peak=0.35, swell=0.1, y0=y0, y1=y1))
    ps.append(Press(9, t + 0.2, t + 2.2, att=0.4, rel=0.6, peak=0.8, swell=0.3, x_end=0.8))  # a slow swell, bent
    return ps


def chords():
    ps = []
    t = 0.1
    for root in [-12, -7, -3, 2]:  # six keys struck together
        for i, s in enumerate([0, 4, 7, 12, 16, 19]):
            ps.append(Press(root + s, t + 0.001 * i, t + 0.8, att=0.01, rel=0.05, peak=0.4 + 0.03 * i))
        t += 1.0
    for i in range(12):  # a cluster of twelve: more keys than voices
        ps.append(Press(-6 + i, t + 0.005 * i, t + 1.2, att=0.012, rel=0.1, peak=0.35))
    t += 1.5
    for s in [0, 4, 7]:  # a held chord, its keys struck again while the others hold
        ps.append(Press(s, t, t + 0.4, att=0.01, rel=0.02, peak=0.6))
        ps.append(Press(s, t + 0.45, t + 0.9, att=0.006, rel=0.02, peak=0.8))
    ps.append(Press(12, t, t + 0.9, att=0.01, rel=0.03, peak=0.5))
    t += 1.2
    for s in [-5, -1, 2, 5]:  # let go at once, the next chord at once
        ps.append(Press(s, t, t + 0.5, att=0.01, rel=0.005, peak=0.55))
    for s in [-4, 0, 3, 7, 10, 14]:
        ps.append(Press(s, t + 0.51, t + 1.1, att=0.01, rel=0.05, peak=0.45))
    return ps


def text(presses):
    rows = sorted(r for p in presses for r in p.rows())
    lines = ["t,src,id,pres,velo,x,y"]
    lines += [f"{t // 10000}.{t % 10000:04d},0,{b},{p},{v},{x},{y}" for t, b, p, v, x, y in rows]
    return "\n".join(lines) + "\n"


STREAMS = {"staccato": staccato, "legato": legato, "chords": chords}


def main(argv):
    check = argv == ["--check"]
    if argv and not check:
        print(__doc__)
        return 2
    stale = []
    OUT.mkdir(exist_ok=True)
    for name, make in STREAMS.items():
        path = OUT / f"{name}.csv"
        new = text(make())
        if check:
            if not path.exists() or path.read_text() != new:
                stale.append(path.name)
        else:
            path.write_text(new, newline="\n")
            print(f"{path.relative_to(ROOT)}: {new.count(chr(10)) - 1} rows")
    others = sorted(p.name for p in OUT.glob("*.csv") if p.stem not in STREAMS)
    if others:
        print(f"!! not made here: {', '.join(others)} (the key streams are only make_keys.py's)")
        return 1
    if stale:
        print(f"!! out of date: {', '.join(stale)} (python tools/harness/make_keys.py)")
        return 1
    if check:
        print(f"key streams: {len(STREAMS)} current")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
