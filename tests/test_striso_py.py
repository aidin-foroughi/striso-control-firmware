"""tools/striso.py without a board: the UF2 checks flash() runs before writing anything, the version
it expects the board to report afterwards, and the checks of the board-built config (Stcc) it copies.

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
