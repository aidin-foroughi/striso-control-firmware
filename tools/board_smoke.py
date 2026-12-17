#!/usr/bin/env python3
"""Board smoke test over the USB console: a line per check, PASS or FAIL, exit code 1 on a FAIL.

Usage: tools/.venv/Scripts/python tools/board_smoke.py [--scan-seconds N] [--switch-all]

By default it only reads the board's state and leaves it as it found it:
  version     StcV: the firmware version and the board's UID
  state       StcY: the board's state in one line
  layout      StcX: the settings-key layout, as many keys as it says
  heroes      StcH: the current voice's hero parameters and the effects'
  voice W     StcW to the next voice entry, its reply and StcY's voice; then StcW back to the voice
              it had, and 'v' marks it current again (firmware before StcW doesn't answer W: FAIL)
  scan        StcE, then again after --scan-seconds (default 10, idle): every scan processed
              exactly once, no overruns, no seq gaps, no full queue (tools/check_scan_board.py)
--switch-all  also steps every voice entry with StcW, and for each one reads the synth's load
              since the switch (StcL: its peak block, which contains the switch); then back to the
              voice it had. PASS if no peak reaches the block budget. Prints every voice's peak and
              the highest. (It plays nothing: a switch with no keys pressed.)
Close Striso Live first (one program holds the USB interface). Settings and flash are not touched.
"""
import argparse
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_scan_board  # noqa: E402


def w(n):
    """StcW n: the two-byte voice select (little endian)."""
    return b"W" + bytes([n & 0xFF, n >> 8])


def voices(console):
    """[(index, name, current)] from 'v'."""
    out = []
    for line in console("v").splitlines():
        m = re.match(r"([ *]) (\d+) (.+?)\s*$", line)
        if m:
            out.append((int(m.group(2)), m.group(3), m.group(1) == "*"))
    return out


def load_peak(text):
    """(peak, budget) cycles from StcL's reply, or None."""
    m = re.search(r"synth blocks \d+ avg \d+ peak (\d+) budget (\d+)", text)
    return (int(m.group(1)), int(m.group(2))) if m else None


class Smoke:
    def __init__(self, console, sleep=time.sleep, out=print):
        self.console, self.sleep, self.out = console, sleep, out
        self.failures = 0

    def result(self, ok, name, detail):
        self.failures += not ok
        self.out(f"{'PASS' if ok else 'FAIL'} {name}: {detail}")
        return ok

    def version(self):
        r = self.console("V").strip()
        first = r.splitlines()[0] if r else ""
        return self.result(bool(re.match(r"\S+ [0-9A-F]{24} ", first)), "version", first or "no reply to StcV")

    def state(self):
        r = self.console("Y").strip()
        return self.result(r.startswith("Y ") and "voice=" in r and len(r.splitlines()) == 1, "state", r or "no reply to StcY")

    def layout(self):
        # "X keys <n>", a line per key, "X end"
        lines = self.console("X").strip().splitlines()
        m = re.match(r"X keys (\d+)$", lines[0]) if lines else None
        keys = lines[1:-1] if len(lines) >= 2 and lines[-1] == "X end" else None
        ok = bool(m) and keys is not None and len(keys) == int(m.group(1)) and all(re.match(r"X \d+ ", ln) for ln in keys)
        detail = f"{lines[0]}, {len(keys)} key lines" if keys is not None else f"{lines[0]}, no 'X end'"
        return self.result(ok, "layout", detail if lines else "no reply to StcX")

    def heroes(self):
        r = self.console("H").strip()
        return self.result(bool(re.match(r"H \d+ .*\|", r)) and len(r.splitlines()) == 1, "heroes", r or "no reply to StcH")

    def voice_w(self):
        vs = voices(self.console)
        cur = [v for v in vs if v[2]]
        if not vs or not cur:
            return self.result(False, "voice W", "no voice list ('v'), or none marked current")
        here = cur[0][0]
        there = vs[(here + 1) % len(vs)][0]
        r = self.console(w(there)).strip()
        if not r:
            return self.result(False, "voice W", f"no reply to StcW {there} (firmware before StcW?)")
        ok = r.startswith(f"voice {there} ") and f" voice={there} " in self.console("Y")
        back = self.console(w(here)).strip()
        ok = ok and back.startswith(f"voice {here} ")
        now = [v[0] for v in voices(self.console) if v[2]]
        ok = ok and now == [here]
        return self.result(ok, "voice W", f"{there}: \"{r}\", back to {here}: \"{back}\", current now {now}")

    def scan(self, seconds):
        a = self.console("E")
        if "scan scans" not in a:
            return self.result(False, "scan", "no StcE reply (firmware without the scanner counters?)")
        self.sleep(seconds)
        problems, summary = check_scan_board.check(check_scan_board.parse(a), check_scan_board.parse(self.console("E")))
        return self.result(not problems, "scan", f"over {seconds:g} s idle: {summary}" + (" | " + "; ".join(problems) if problems else ""))

    def switch_all(self, settle=0.25):
        vs = voices(self.console)
        cur = [v[0] for v in vs if v[2]]
        if not vs or not cur:
            return self.result(False, "switch all", "no voice list ('v'), or none marked current")
        worst, over, budget = (-1, ""), [], 0
        for n, name, _ in vs:
            self.console("L")  # (resets the load counters)
            r = self.console(w(n)).strip()
            self.sleep(settle)
            pb = load_peak(self.console("L"))
            if not r.startswith(f"voice {n} ") or pb is None:
                over.append(f"{n} {name}: {r or 'no reply'}")
                continue
            peak, budget = pb
            self.out(f"     {n:3d} {name:28s} peak {peak:7d} of {budget} cycles ({100.0 * peak / budget:5.1f} %)")
            worst = max(worst, (peak, name))
            if peak >= budget:
                over.append(f"{n} {name}: peak {peak} of {budget}")
        back = self.console(w(cur[0])).strip()
        ok = not over and back.startswith(f"voice {cur[0]} ")
        detail = f"{len(vs)} voices, the highest peak {worst[0]} cycles ({worst[1]}) of {budget}; back to {cur[0]}"
        return self.result(ok, "switch all", detail + (" | " + "; ".join(over) if over else ""))

    def run(self, scan_seconds=10.0, switch_all=False):
        self.version()
        self.state()
        self.layout()
        self.heroes()
        self.voice_w()
        self.scan(scan_seconds)
        if switch_all:
            self.switch_all()
        self.out("board smoke: " + ("all passed" if not self.failures else f"{self.failures} FAILED"))
        return 1 if self.failures else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--scan-seconds", type=float, default=10.0, help="the idle scan check's interval (default 10)")
    ap.add_argument("--switch-all", action="store_true", help="also step every voice entry and report the load peaks")
    a = ap.parse_args()
    from striso import console  # noqa: E402 (needs pyusb: tools/requirements.txt)
    return Smoke(console).run(a.scan_seconds, a.switch_all)


if __name__ == "__main__":
    sys.exit(main())
