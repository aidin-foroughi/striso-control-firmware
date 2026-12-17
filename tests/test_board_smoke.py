"""tools/board_smoke.py against a fake board (no USB): every check passes on a healthy board and
leaves its voice as it was; a board without StcW, a scan counted twice and a switch over the block
budget fail; StcX's reply as the firmware's ("X keys <n>", the keys, "X end"): its end line isn't a
key, and a reply without it or with another count fails; --switch-all reports every voice's peak and
the highest."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import board_smoke  # noqa: E402

NAMES = ["strisy", "va:classic", "va:pad", "modal:vibraphone"]


class Board:
    def __init__(self, has_w=True, twice=False, peak=100000, layout="X keys 2\r\nX 0 switch midi - - k MPE|MPE\r\nX 1 voice - - k va|va\r\nX end\r\n"):
        self.voice, self.has_w, self.twice, self.peak, self.layout = 1, has_w, twice, peak, layout
        self.scans = 1000

    def console(self, cmd, wait=0.3):
        c = cmd.encode() if isinstance(cmd, str) else cmd
        if c == b"V":
            return "2026-10-25_v2.2.4-300-g3f59bf6_all 564952544C41555400000001 Striso board\r\nCalibration date: x\r\n"
        if c == b"Y":
            return f"Y 1 voice={self.voice} midi=mpe ch=2 voices=10\r\n"
        if c == b"X":
            return self.layout
        if c == b"H":
            return f"H {self.voice} cut_base res | rvmix dlmix\r\n"
        if c == b"v":
            return "".join(f"{'*' if n == self.voice else ' '} {n} {s}\r\n" for n, s in enumerate(NAMES))
        if c[:1] == b"W" and len(c) == 3:
            if not self.has_w:
                return ""
            n = c[1] | c[2] << 8
            if n >= len(NAMES):
                return f"no voice {n}\r\n"
            self.voice = n
            return f"voice {n} {NAMES[n]}\r\n"
        if c == b"E":
            self.scans += 5000
            frames = self.scans * (2 if self.twice else 1)
            return f"scan scans {self.scans} frames {frames} seq_gaps 0 overruns 0 lost_wakeups 1\r\nscan queue_full 0 off_retries 0 msg_underruns 0\r\n"
        if c == b"L":
            return f"synth blocks 300 avg 50000 peak {self.peak + 1000 * self.voice} budget 266666 cycles\r\n"
        return ""


def run(board, switch_all=False):
    lines = []
    rc = board_smoke.Smoke(board.console, sleep=lambda s: None, out=lines.append).run(1.0, switch_all)
    return rc, lines


def test():
    b = Board()
    rc, lines = run(b, switch_all=True)
    assert rc == 0, lines
    assert all(ln.startswith(("PASS", "     ", "board smoke")) for ln in lines), lines
    assert sum(ln.startswith("PASS") for ln in lines) == 7, lines
    assert any("the highest peak 103000 cycles (modal:vibraphone)" in ln for ln in lines), lines
    assert b.voice == 1  # left as it was
    rc, lines = run(Board(has_w=False))
    assert rc == 1 and any(ln.startswith("FAIL voice W") and "before StcW" in ln for ln in lines), lines
    rc, lines = run(Board(twice=True))
    assert rc == 1 and any(ln.startswith("FAIL scan") and "exactly once" in ln for ln in lines), lines
    for bad in ("X keys 2\r\nX 0 switch midi - - k MPE|MPE\r\nX 1 voice - - k va|va\r\n",  # no end line
                "X keys 3\r\nX 0 switch midi - - k MPE|MPE\r\nX 1 voice - - k va|va\r\nX end\r\n"):  # one key short
        rc, lines = run(Board(layout=bad))
        assert rc == 1 and any(ln.startswith("FAIL layout") for ln in lines), lines
    rc, lines = run(Board(peak=270000), switch_all=True)
    assert rc == 1 and any(ln.startswith("FAIL switch all") for ln in lines), lines


if __name__ == "__main__":
    test()
    print("board_smoke: all passed")
