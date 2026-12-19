"""tools/striso.py without a board: the UF2 checks flash() runs before writing anything, the version
it expects the board to report afterwards, the checks of the board-built config (Stcc) it copies,
and install-modules' guards and stops (on a fake console that answers as the firmware does).

usage: test_striso_py.py [<firmware.uf2> <expected version>]
  with a firmware UF2 (ctest --preset firmware): it passes check_uf2 (Striso blocks, all inside
  the app region) and uf2_version finds the version the board will report.
Exit code 1 on a failure."""
import struct
import sys
import types
from pathlib import Path

# striso.py talks USB through pyusb and libusb_package: not needed for these functions
for name in ("libusb_package", "usb", "usb.core", "usb.util"):
    sys.modules[name] = types.ModuleType(name)
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import striso  # noqa: E402

failures = []


def check(cond, msg):
    if not cond:
        failures.append(msg)
        print("FAIL:", msg)


def refused(fn, *args):
    try:
        fn(*args)
    except SystemExit as e:
        return str(e).startswith("REFUSED")
    return False


def block(addr, payload, n=0, total=1, family=0xA21E1295):
    head = struct.pack("<8I", 0x0A324655, 0x9E5D5157, 0x2000, addr, len(payload), n, total, family)
    return head + payload.ljust(476, b"\0") + struct.pack("<I", 0x0AB16F30)


# --- the board's CONFIG UF2 (Stcc): what save-touch copies, and what it refuses -----------------------
def config_reply(blocks, count=None):
    data = b"".join(blocks)
    return f"c uf2 {len(data) if count is None else count}\r\n" + "".join(
        data[i:i + 64].hex() + "\r\n" for i in range(0, len(data), 64)) + "c end\r\n"


body = b"MConfig v1.0    iGpreset1       MCfgEnd         ".ljust(256, b"\xff")
good = [block(striso.CONFIG_START, body, 0, 1)]
check(striso.config_uf2_from_reply(config_reply(good)) == good[0], "a board-built config is taken as it is")
check(refused(striso.config_uf2_from_reply, config_reply([block(striso.APP_START, body, 0, 1)])),
      "a block outside the config sector is refused")
check(refused(striso.config_uf2_from_reply, config_reply([block(striso.CONFIG_START, body, 0, 1, family=0x12345678)])),
      "another family is refused")
check(refused(striso.config_uf2_from_reply, config_reply(good, count=1024)), "a reply whose size isn't its count is refused")
check(refused(striso.config_uf2_from_reply, config_reply([block(striso.CONFIG_START, body, 1, 1)])),
      "a block out of order is refused")
try:
    striso.config_uf2_from_reply("c err too large: 9000 records\r\n")
    check(False, "the board's refusal stops the save")
except SystemExit:
    pass
check(striso.CONFIG_START == 0x08020000 and striso.CONFIG_END == 0x08040000, "the config sector")

# --- app UF2 checks ----------------------------------------------------------------------------
app = block(striso.APP_START, b"striso_control_2026-10-23_v2.2.4-69-gd9d7b7c_all\r\n")
check(not refused(striso.check_uf2, app), "an app block is accepted")
check(refused(striso.check_uf2, block(0x08000000, b"x")), "a bootloader block is refused")
check(refused(striso.check_uf2, block(striso.SETTINGS_START, b"x")), "a settings block is refused")
check(refused(striso.check_uf2, block(striso.PRESETS_START, b"x")), "a block in the preset store (bank 2) is refused")
check(refused(striso.check_uf2, block(striso.APP_END - 128, b"x" * 256)), "a block across the end of bank 1 is refused")
check(refused(striso.check_uf2, block(striso.APP_START, b"x", family=0x12345678)), "another family is refused")
check(refused(striso.check_uf2, app[:100]), "a truncated file is refused")
check(striso.uf2_version(app) == "2026-10-23_v2.2.4-69-gd9d7b7c_all", "uf2_version reads the version")

# --- voice: StcW, and the one-byte select when a board on older firmware doesn't answer W ----------
def _fake_console(answers_w, sent):
    def console(cmd, wait=0.3):
        sent.append(cmd)
        if cmd == "v":
            return "* 0 strisy\r\n  1 va:classic\r\n  2 va:pad\r\n"
        if cmd[:1] == b"W":
            return "voice %d va:pad\r\n" % (cmd[1] | cmd[2] << 8) if answers_w else ""
        return "voice %d va:pad\r\n" % (cmd[0] - 0x80)
    return console


_real_console = striso.console
for answers_w, want in ((True, [b"W\x02\x00"]), (False, [b"W\x02\x00", b"\x82"])):
    sent = []
    striso.console = _fake_console(answers_w, sent)
    check(striso.select_voice("pad") == "voice 2 va:pad", f"voice pad (W answered: {answers_w}): the reply")
    check(sent[1:] == want, f"voice pad (W answered: {answers_w}): sent {sent[1:]}, expected {want}")
striso.console = _real_console

# --- install-modules: the guards, the install's checks and its stops, on a fake console -----------
import contextlib  # noqa: E402
import io  # noqa: E402
import tempfile  # noqa: E402
import zlib  # noqa: E402


def make_package(eid, version="6e18fbb", abi=8, image_size=20000, tag=striso.BOARD_TAG):
    """an engine package (nsc/package.h) with one image section for tag"""
    h = bytearray(256)
    struct.pack_into("<IHHI", h, 0, 0x4D43534E, 1, 256, abi)
    struct.pack_into("<IIIIIII", h, 72, image_size, 0, 1, 400, 4000, 0, 0)
    struct.pack_into("<i", h, 100, 10)
    h[116:116 + len(eid)] = eid.encode()
    h[212:212 + len(version)] = version.encode()
    struct.pack_into("<I", h, 252, zlib.crc32(bytes(h[:252])))
    image = bytes(h) + bytes((i * 7) & 0xFF for i in range(image_size))
    table_at = 64
    data_at = table_at + 48
    sec = struct.pack("<I32sIII", 2, tag.encode(), data_at, len(image), zlib.crc32(image))
    head = bytearray(64)
    struct.pack_into("<IHHIIIIII", head, 0, 0x5043534E, 1, 64, abi, 0, 1, table_at, data_at + len(image), zlib.crc32(sec))
    struct.pack_into("<I", head, 60, zlib.crc32(bytes(head[:60])))
    return bytes(head) + sec + image


class FakeBoard:
    """the console's Stci / Stco / Stce / Stcv / StcV as the firmware answers them (src/app/console.cpp)"""

    def __init__(self, built_in=("strisy",), mode="ok", image_limit=43360):
        self.slots = {k: None for k in range(15)}  # k: (id, version, abi, size) or None
        self.loaded = {}
        self.built_in, self.mode, self.image_limit = list(built_in), mode, image_limit
        self.out, self.rx, self.need, self.installs, self.writes = "", b"", 0, 0, 0
        self.stray = 0  # bytes written after a stream the board ended (it reads them as commands)

    def command(self, cmd, wait=0.5):
        self.write(b"Stc" + (cmd if isinstance(cmd, bytes) else cmd.encode()))
        out, self.out = self.out, ""
        return out

    def write(self, b):
        if self.need and self.mode == "timeout":  # (the first install's: the stream cut off at its erase)
            self.out += f"m err timeout: no byte for 2201 ms at 2304 of {self.need}\r\n"
            self.need = 0
            return
        if self.need:
            self.rx += b
            got = len(self.rx)
            if got // 4096 != (got - len(b)) // 4096 and got < self.need and self.mode != "no_progress":
                crc = zlib.crc32(self.rx[:got])
                if self.mode == "bad_crc" and self.installs == 2:
                    crc ^= 1
                self.out += f"m {got} {crc:08X}\r\n"  # (chprintf's hex: upper case)
            if got >= self.need:
                self.need = 0
                self.finish()
            return
        if b.startswith(b"Stcis"):
            self.need, self.rx = struct.unpack("<I", b[5:9])[0], b""
            self.installs += 1
            self.out += "m begin ok armv7em-fpv5-d16-softfp 15\r\n"
        elif not b.startswith(b"Stc"):
            self.stray += len(b)
        elif b == b"StcV":
            self.out += "Striso_v2.2.4-strisy\r\n"
        elif b == b"Stco":
            self.out += f"slot limits hot 24576 stream 102400 bulk 163840 stack 3072 voices 10 abi 8 image {self.image_limit}\r\n"
            for k, s in self.slots.items():
                self.out += f"slot {k} empty\r\n" if s is None else f"slot {k} {s[0]} {s[1]} {s[2]} {s[3]} ok\r\n"
            self.out += "slot end\r\n"
        elif b == b"Stce":
            n = len(self.built_in)
            for eid, k in self.loaded.items():
                self.out += f"e ok {n} 1 102030 {eid} slot{k}\r\n"
                n += 1
            self.out += "e end\r\n"
        elif b == b"Stcv":
            for n, eid in enumerate(self.built_in + list(self.loaded)):
                self.out += f"{'*' if n == 0 else ' '} {n} {eid}\r\n"

    def finish(self):
        h = self.rx[112:112 + 256]
        eid, ver = striso._c(h[116:148]), striso._c(h[212:244])
        size, = struct.unpack_from("<I", h, 72)
        if self.mode == "erase_failed":
            self.out += "m err erase failed\r\n"
            return
        k = next((k for k, s in self.slots.items() if s and s[0] == eid), None)
        if k is None:
            k = next(k for k, s in self.slots.items() if s is None)
        if self.mode == "bad_crc" and self.installs == 2:
            return  # (stopped before: the tool saw the crc)
        self.slots[k] = (eid, ver, 8, size)
        self.writes += 1
        self.out += f"m ok {k} {eid} {ver} 8\r\n"

    def read(self, timeout_s):
        out, self.out = self.out, ""
        return out

    def reboot(self):
        self.loaded = {s[0]: k for k, s in self.slots.items() if s}
        return True

    def close(self):
        pass


def run_install(board, args, ids=("va", "modal", "bowed")):
    with tempfile.TemporaryDirectory() as d:
        for i in ids:
            Path(d, f"{i}.awvapkg").write_bytes(make_package(i, image_size=9000 if i != "huge" else 50000))
        real = striso.UsbLink
        striso.UsbLink = lambda: board
        try:
            with contextlib.redirect_stdout(io.StringIO()):  # (the run's own report)
                striso.install_modules([d, "--order", ",".join(ids)] + args)
            return ""
        except SystemExit as e:
            return str(e)
        finally:
            striso.UsbLink = real


b = FakeBoard()
r = run_install(b, ["--yes", "--backup-done"])
check(r == "" and [b.slots[k][0] for k in (0, 1, 2)] == ["va", "modal", "bowed"], f"install-modules: va, modal, bowed into slots 0..2 ({r!r})")
r = run_install(b, ["--verify"])
check(r == "", f"install-modules --verify after the install: {r!r}")
r = run_install(b, ["--yes", "--backup-done"])
check(r == "" and b.slots[3] is None and b.installs == 6, f"install-modules again: replaced in their slots ({r!r})")
b = FakeBoard()
r = run_install(b, [])
check(r.startswith("not written") and b.installs == 0, f"install-modules without --yes writes nothing: {r!r}")
r = run_install(b, ["--yes"])
check(r.startswith("REFUSED") and "backup" in r and b.installs == 0, f"install-modules without a backup writes nothing: {r!r}")
with tempfile.NamedTemporaryFile(suffix=".uf2", delete=False) as f:
    f.write(b"not a uf2")
r = run_install(b, ["--yes", "--backup", f.name])
check(r.startswith("REFUSED") and b.installs == 0, f"install-modules with a backup that isn't a UF2 writes nothing: {r!r}")
Path(f.name).unlink()
b = FakeBoard(built_in=("strisy", "va", "modal"))
r = run_install(b, ["--yes", "--backup-done"])
check(r.startswith("REFUSED") and "built into" in r and b.installs == 0, f"install-modules refuses a firmware with engines built in: {r!r}")
b = FakeBoard(image_limit=8000)
r = run_install(b, ["--yes", "--backup-done"])
check(r.startswith("REFUSED") and "image 9000 over" in r and b.installs == 0, f"install-modules refuses a package over the slot: {r!r}")
b = FakeBoard(mode="erase_failed")
r = run_install(b, ["--yes", "--backup-done"])
check("STRISO_BANK2_WRITES" in r and "Nothing was changed" in r and b.installs == 1 and b.writes == 0,
      f"install-modules stops at a firmware without bank-2 writes: {r!r}")
b = FakeBoard(mode="bad_crc")
r = run_install(b, ["--yes", "--backup-done"])
check(r.startswith("recovery:") and b.slots[0] and b.slots[0][0] == "va" and b.slots[1] is None and b.installs == 2,
      f"install-modules stops at the first crc the board disagrees with: {r!r}")
b = FakeBoard(mode="timeout")
r = run_install(b, ["--yes", "--backup-done"])
check(r.startswith("recovery:") and b.slots[0] is None and b.installs == 1 and b.stray == 0,
      f"install-modules stops at m err timeout and sends no more of the package (the board would read it as commands): {r!r}, {b.stray} bytes")
b = FakeBoard(mode="no_progress")
r = run_install(b, ["--yes", "--backup-done"])
check(r.startswith("recovery:") and b.installs == 1,
      f"install-modules stops when the board's crc32 reports are missing (none checked is no check): {r!r}")
with tempfile.TemporaryDirectory() as d:
    Path(d, "va.awvapkg").write_bytes(make_package("va"))
    bad = bytearray(make_package("modal"))
    bad[500] ^= 0xFF
    Path(d, "modal.awvapkg").write_bytes(bytes(bad))
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            striso.install_modules([d, "--order", "va,modal", "--dry-run"])
        r = ""
    except SystemExit as e:
        r = str(e)
    check(r.startswith("REFUSED") and "modal.awvapkg: section 0" in r, f"install-modules --dry-run refuses a damaged package: {r!r}")

# --- the firmware as built -------------------------------------------------------------------------
if len(sys.argv) > 2:
    fw = Path(sys.argv[1]).read_bytes()
    check(not refused(striso.check_uf2, fw), f"{sys.argv[1]} passes check_uf2")
    expected = sys.argv[2]
    if expected.endswith(".h"):  # the build's fwversion.h: #define FWVERSION "<version>"
        expected = Path(expected).read_text().split('"')[1]
    got = striso.uf2_version(fw)
    check(got == expected, f"uf2_version of the firmware: {got!r}, expected {expected!r}")

print("striso.py checks:", "FAILED" if failures else "passed")
sys.exit(1 if failures else 0)
