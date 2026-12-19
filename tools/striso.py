"""Striso board helper: talk to the USB bulk console and flash firmware without pressing buttons.

Usage (from tools/):  .venv/Scripts/python striso.py <command>
  version            print firmware version, serial and calibration date
  threads            print ChibiOS thread table
  load [seconds]     measure synth DSP CPU load (synth-dev firmware)
  profile [seconds]  per-section synth cycle profile (strisy engine)
  voice [name|n]     list voices (strisy, then the installed modules' engines), or switch to one: e.g.
                     voice bowed, voice pad
  params [fx|touch|keys]   list live parameters: current voice (default), effects, global touch
                     sensitivity, per-key sensitivity factors
  set [fx|touch|keys] <name|i> <value>   set a live parameter (e.g. set touch pressure 1.5)
  save-touch         save the live touch settings and per-key factors to the board's user settings
                     (preset 1 + iGpreset 1, fCfac<key>); backs up the old settings, reboots, verifies
  cmd <X>            send console command 'Stc<X>' and print the reply
  bank2              read only: bank 2's flash controller (Stcb): its registers (lock, status, the bank
                     swap and write protection), the erases and writes since boot, the last of each
  bootloader         reboot into the UF2 bootloader drive
  backup             reboot into bootloader (if needed) and back up the drive contents
  flash <file.uf2> [--no-backup]
                     back up, flash, wait for reboot and verify the version string
  install-modules <dir> [--order va,modal,...] [--dry-run | --verify] [--yes --backup <CURRENT.UF2 backup>]
                     install engine packages (<dir>/<id>.awvapkg) into the module slots, guarded: every check
                     first, writes only with --yes and a firmware backup, each slot read back, the first failure
                     stops; --verify after the next boot (--virtual <dll> --store <file>: on the virtual board)

Folders (outside the repository, next to the firmware checkout by default):
  STRISO_BACKUP_DIR    board backups (default: <firmware checkout>/../backup)
  STRISO_RELEASES_DIR  official release UF2s for recovery (default: <firmware checkout>/../firmware)
"""
import os, re, shutil, string, struct, sys, time
from datetime import datetime
from pathlib import Path

from config_schema import Schema

import libusb_package
import usb.core
import usb.util

VID, PID = 0xF055, 0x57C0
BULK_IF, EP_OUT, EP_IN = 2, 0x02, 0x82
ROOT = Path(__file__).resolve().parent.parent  # the firmware checkout these tools are in
BACKUP_DIR = Path(os.environ.get("STRISO_BACKUP_DIR") or ROOT.parent / "backup")
RELEASES_DIR = Path(os.environ.get("STRISO_RELEASES_DIR") or ROOT.parent / "firmware")
APP_START, SETTINGS_START = 0x08040000, 0x081E0000
# the application is bank 1 (ld/STM32H743xI_uf2.ld); bank 2 starts with the sound preset store
APP_END, PRESETS_START, PRESETS_END = 0x08100000, 0x08100000, 0x08140000


def find_device():
    return usb.core.find(idVendor=VID, idProduct=PID, backend=libusb_package.get_libusb1_backend())


def console(cmd, wait=0.3):
    """Send 'Stc<cmd>' (cmd: str or bytes) over the bulk interface and return the text reply."""
    d = find_device()
    if d is None:
        raise SystemExit("Striso board not found on USB")
    usb.util.claim_interface(d, BULK_IF)
    try:
        _read_all(d, 0.05)
        d.write(EP_OUT, b"Stc" + (cmd if isinstance(cmd, bytes) else cmd.encode()))
        return _read_all(d, wait).decode(errors="replace")
    except usb.core.USBError:
        return ""  # board reset before replying (bootloader command)
    finally:
        try:
            usb.util.release_interface(d, BULK_IF)
            usb.util.dispose_resources(d)
        except usb.core.USBError:
            pass


def _read_all(d, timeout_s):
    out = b""
    deadline = time.time() + timeout_s + 2.0  # a stream left on (StcS) would otherwise never go quiet
    while time.time() < deadline:
        try:
            out += bytes(d.read(EP_IN, 512, timeout=int(timeout_s * 1000)))
        except usb.core.USBTimeoutError:
            return out
    return out


def version():
    m = re.search(r"\S*_v[\w.\-]+", console("V"))
    return m.group(0) if m else None


def load(seconds=2.0):
    """Synth DSP load over the given window (needs firmware with the 'L' command)."""
    console("L")
    time.sleep(seconds)
    reply = console("L")
    m = re.search(r"blocks (\d+) avg (\d+) peak (\d+) budget (\d+)", reply)
    if not m:
        return f"no load reply (stock firmware?): {reply!r}"
    blocks, avg, peak, budget = map(int, m.groups())
    return (f"synth DSP: avg {100 * avg / budget:.1f}%  peak {100 * peak / budget:.1f}%  "
            f"({avg}/{peak} of {budget} cycles per block, {blocks} blocks)")


def voices():
    """[(index, name, current)] from the 'v' console command."""
    out = []
    for line in console("v").splitlines():
        m = re.match(r"([ *]) (\d+) (.+?)\s*$", line)
        if m:
            out.append((int(m.group(2)), m.group(3), m.group(1) == "*"))
    return out


def select_voice(which):
    """Switch voice by index, full name ('va:pad') or unique part of the name ('pad', 'bowed')."""
    vs = voices()
    if not vs:
        raise SystemExit("the board lists no voices")
    if which.isdigit():
        match = [v for v in vs if v[0] == int(which)]
    else:
        match = [v for v in vs if v[1] == which] or [v for v in vs if which in v[1].split(":") or v[1].startswith(which)]
    if len(match) != 1:
        hint = " (strisy alone: no module installed, see striso.py install-modules)" if {v[1].split(":")[0] for v in vs} == {"strisy"} else ""
        raise SystemExit(f"'{which}' matches {[v[1] for v in match] or 'nothing'}; voices: {[v[1] for v in vs]}{hint}")
    n = match[0][0]
    reply = console(b"W" + bytes([n & 0xFF, n >> 8])).strip()  # StcW: any entry (0x80 + n reaches 128)
    if not reply and n < 128:
        # Temporary, for the bench tool only: boards on firmware from before StcW (a4fbdbe) don't
        # answer it; their one-byte select reaches the first 128 entries. Remove once they're updated.
        reply = console(bytes([0x80 + n])).strip()
    return reply


def params(target=0):
    """(header, [(index, name, group, min, max, value, kind)]) of target 0 (voice) or 1 (fx)."""
    import struct as st
    f = lambda h: st.unpack("<f", st.pack("<I", int(h, 16)))[0]
    lines = console({0: "p", 1: "f", 2: "g", 3: "k"}[target], wait=0.5).splitlines()
    head = next((l for l in lines if l.startswith("params ")), "")
    out = []
    for l in lines:
        c = l.split()
        if len(c) == 7 and c[0].isdigit():
            out.append((int(c[0]), c[1], c[2], f(c[3]), f(c[4]), f(c[5]), int(c[6])))
    return head, out


def set_param(target, which, value):
    """Set parameter (index or name) of target 0 (voice) or 1 (fx)."""
    import struct as st
    _, ps = params(target)
    match = [p for p in ps if str(p[0]) == which or p[1] == which]
    if len(match) != 1:
        raise SystemExit(f"no parameter '{which}'; available: {[p[1] for p in ps]}")
    reply = console(b"Q" + bytes([target, match[0][0]]) + st.pack("<f", float(value)), wait=0.1)
    return reply.strip() or f"{match[0][1]} = {value}"


def find_drive():
    for letter in string.ascii_uppercase:
        info = Path(f"{letter}:/INFO_UF2.TXT")
        try:
            if info.exists() and "Striso" in info.read_text(errors="replace"):
                return Path(f"{letter}:/")
        except OSError:
            pass
    return None


def wait_for(pred, timeout, what):
    t0 = time.time()
    while time.time() - t0 < timeout:
        r = pred()
        if r:
            return r
        time.sleep(0.5)
    raise SystemExit(f"timed out waiting for {what}")


def enter_bootloader():
    drive = find_drive()
    if drive:
        return drive
    console("B")
    return wait_for(find_drive, 30, "UF2 bootloader drive")


def uf2_version(data):
    payload = b"".join(data[i * 512 + 32:i * 512 + 288] for i in range(len(data) // 512))
    m = re.search(rb"striso_control_([\x21-\x7e]+_v[\x21-\x7e]+)", payload)
    return m.group(1).decode() if m else None


def uf2_extract(data, lo, hi):
    """Keep non-empty blocks with lo <= addr < hi, renumbered into a standalone UF2."""
    keep = []
    for i in range(len(data) // 512):
        b = data[i * 512:(i + 1) * 512]
        addr, size = struct.unpack("<2I", b[12:20])
        if lo <= addr < hi and any(x != 0xFF for x in b[32:32 + size]):
            keep.append(b)
    return b"".join(b[:20] + struct.pack("<2I", n, len(keep)) + b[28:] for n, b in enumerate(keep))


def backup(drive):
    fw = (drive / "INFO_FW.TXT").read_text(errors="replace").split(":")[-1].strip()
    dest = BACKUP_DIR / f"{datetime.now():%Y-%m-%d_%H%M%S}_{fw}"
    dest.mkdir(parents=True)
    for f in drive.iterdir():
        if f.is_file():
            shutil.copy2(f, dest / f.name)
    current = (dest / "CURRENT.UF2").read_bytes()
    if current != (drive / "CURRENT.UF2").read_bytes():
        raise SystemExit("backup verification failed")
    (dest / "RESTORE_app_only.uf2").write_bytes(uf2_extract(current, APP_START, APP_END))
    (dest / "RESTORE_presets.uf2").write_bytes(uf2_extract(current, PRESETS_START, PRESETS_END))
    (dest / "RESTORE_settings_sector.uf2").write_bytes(uf2_extract(current, SETTINGS_START, 0x08200000))
    print(f"backed up {fw} -> {dest}")
    return dest


RECOVERY = """
!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!
!! {msg}
!! The bootloader is untouched, so the board can always be recovered:
!!   unplug, hold the square button, plug in, then run
!!   .venv/Scripts/python striso.py flash {releases}/<official release>.uf2
!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!"""


def check_uf2(data):
    """Refuse anything that is not a Striso app image confined to the app region."""
    if len(data) == 0 or len(data) % 512:
        raise SystemExit("REFUSED: not a UF2 file (size is not a multiple of 512)")
    for i in range(len(data) // 512):
        m0, m1, flags, addr, size, _, _, family = struct.unpack("<8I", data[i * 512:i * 512 + 32])
        if (m0, m1) != (0x0A324655, 0x9E5D5157) or family != 0xA21E1295:
            raise SystemExit(f"REFUSED: block {i} is not a Striso UF2 block")
        if not (APP_START <= addr and addr + size <= APP_END):
            raise SystemExit(f"REFUSED: block {i} writes 0x{addr:08X}, outside the app region "
                             f"0x{APP_START:08X}-0x{APP_END:08X} (bootloader/settings/preset store protection)")


def flash(uf2_path, do_backup=True):
    data = Path(uf2_path).read_bytes()
    check_uf2(data)
    expected = uf2_version(data)
    drive = enter_bootloader()
    if do_backup:
        backup(drive)
    print(f"flashing {Path(uf2_path).name} ({expected})")
    with open(drive / Path(uf2_path).name, "wb") as f:
        f.write(data)
        f.flush()
        try:
            os.fsync(f.fileno())
        except OSError:
            pass  # the bootloader can reboot (dropping the drive) as soon as the last block lands; the checks after the reboot tell
    wait_for(lambda: find_drive() is None and find_device() is not None, 60, "board to reboot")
    # health check: the console runs in the lowest priority thread, so a reply means the firmware isn't starved
    t0, got = time.time(), None
    while time.time() - t0 < 15 and not got:
        got = version()
    if not got:
        raise SystemExit(RECOVERY.format(releases=RELEASES_DIR, msg="FLASHED FIRMWARE IS NOT RESPONDING on the USB console."))
    print(f"running: {got}")
    if expected and expected not in got and got not in expected:
        raise SystemExit(RECOVERY.format(releases=RELEASES_DIR, msg=f"VERSION MISMATCH: expected {expected}, board reports {got}"))
    reply = load(1.0)
    if "avg" in reply:
        print(reply)
        if float(re.search(r"peak ([\d.]+)%", reply).group(1)) > 90:
            print(RECOVERY.format(releases=RELEASES_DIR, msg="SYNTH IS OVERLOADED (>90% CPU): audio will glitch, flash a lighter build."))
    # runtime stack check: ChibiOS fills stacks with 0x55, the 'unused' column counts untouched bytes
    for line in console("I").splitlines():
        cols = line.split()
        if len(cols) >= 8 and cols[-1] == "SYNTH":
            unused = int(cols[3])
            print(f"synth thread stack: {unused} bytes never used")
            if unused < 256:
                raise SystemExit(RECOVERY.format(releases=RELEASES_DIR, msg=f"SYNTH THREAD STACK NEARLY FULL ({unused} bytes left): flash the official release."))


# ---------------------------------------------------------------------------------------------
# User settings (config) in flash at 0x08020000: 16-byte records, 8-char key + 8-char value, both
# space padded, between "MConfig "/"v1.0    " and "MCfgEnd ". Same format as Striso's config
# editor (config_editor/config.htm), written as CONFIG.UF2 through the bootloader drive. The board
# builds the UF2 for a save itself (console Stcc, src/app/config_uf2.hpp): this only checks and copies it. The
# keys, the address and the markers come from the firmware's schema (src/app/config_schema.hpp,
# tools/config_schema.py): a setting striso.py writes must be one the firmware reads.

TARGETS = {"voice": 0, "fx": 1, "touch": 2, "keys": 3}
SCHEMA = Schema()
CONFIG_START = SCHEMA.flash_address
CONFIG_END = SCHEMA.flash_address + SCHEMA.flash_size
STRISO_FAMILY = 0xA21E1295


def check_config_uf2(data):
    """Refuses (SystemExit) a CONFIG UF2 that isn't whole Striso-family blocks, in order, each inside the
    config sector (the board builds it: Stcc; this is the copier's own check before the drive)."""
    if not data or len(data) % 512:
        raise SystemExit("REFUSED: the config UF2 isn't whole 512-byte blocks")
    total = len(data) // 512
    for i in range(total):
        b = data[i * 512:(i + 1) * 512]
        m0, m1, flags, addr, size, n, count, family = struct.unpack("<8I", b[:32])
        end = struct.unpack("<I", b[508:512])[0]
        if (m0, m1, end) != (0x0A324655, 0x9E5D5157, 0x0AB16F30) or not flags & 0x2000 or family != STRISO_FAMILY:
            raise SystemExit(f"REFUSED: config block {i} is not a Striso UF2 block")
        if n != i or count != total or size != 256:
            raise SystemExit(f"REFUSED: config block {i} is out of order")
        if not (CONFIG_START <= addr and addr + size <= CONFIG_END):
            raise SystemExit(f"REFUSED: config block {i} writes 0x{addr:08X}, outside the config sector")


def config_uf2_from_reply(reply):
    """The CONFIG UF2 of a Stcc reply ('c uf2 <bytes>', hex lines, 'c end'), checked."""
    lines = [l.strip() for l in reply.splitlines() if l.strip()]
    if not lines:
        raise SystemExit("the board didn't answer Stcc: its firmware predates the board-built config (flash a newer one)")
    if lines[0].startswith("c err"):
        raise SystemExit(f"the board can't build its config: {lines[0][6:]}")
    m = re.fullmatch(r"c uf2 (\d+)", lines[0])
    if not m or lines[-1] != "c end":
        raise SystemExit("REFUSED: a damaged Stcc reply")
    data = bytes.fromhex("".join(lines[1:-1]))
    if len(data) != int(m.group(1)):
        raise SystemExit(f"REFUSED: the Stcc reply has {len(data)} bytes, it says {m.group(1)}")
    check_config_uf2(data)
    return data


def save_touch():
    """Save the board's live touch settings (target 2), per-key factors (target 3) and voice keys to its
    user settings. The board builds the CONFIG UF2 itself (Stcc: its page with what plays now); this
    copies it to the bootloader drive, backs up the old one, and checks the values after the reboot."""
    _, touch = params(2)
    _, keys = params(3)
    if len(touch) != 5 or len(keys) != 61:
        raise SystemExit("this firmware has no live touch/key settings")
    data = config_uf2_from_reply(console("c", wait=1.0))
    drive = enter_bootloader()
    current = (drive / "CONFIG.UF2").read_bytes()
    BACKUP_DIR.mkdir(parents=True, exist_ok=True)
    bk = BACKUP_DIR / f"config_{datetime.now():%Y-%m-%d_%H%M%S}.uf2"
    bk.write_bytes(current)
    print(f"config: {len(data) // 512} blocks from the board (the previous config backed up to {bk.name})")
    with open(drive / "NEWCFG.UF2", "wb") as f:
        f.write(data)
        f.flush()
        try:
            os.fsync(f.fileno())
        except OSError:
            pass  # the bootloader can reboot (dropping the drive) as soon as the last block lands; the checks after the reboot tell
    wait_for(lambda: find_drive() is None and find_device() is not None, 60, "board to reboot")
    wait_for(version, 15, "version reply")
    # verify: the values the board loaded at boot match what was saved
    _, touch2 = params(2)
    _, keys2 = params(3)
    bad = [(a[1], a[5], b[5]) for a, b in zip(touch + keys, touch2 + keys2) if abs(a[5] - b[5]) > 2e-3 * max(1, abs(a[5]))]
    if bad:
        raise SystemExit(f"!! saved values differ after reboot: {bad[:8]}")
    print("touch and key settings saved and verified after reboot")


# --- engine modules: install-modules (the console's Stci, Stco, Stce, Stcv; research/board_engine_modules.md 4.2) ---
#
# A guarded one-shot install of engine packages (.awvapkg) into the board's module slots. Before it
# writes anything it checks every package (its checksums, the board's image in it, its ABI and sizes
# against the board's slot limits), that the board runs the strisy-plus-modules image (no awva
# engine built in), and what each slot will hold; it writes only with --yes and a firmware backup.
# The board picks the slot itself (module_store.hpp: the slot that holds the same engine, else the
# first empty or unfinished one); the plan predicts it and the install is stopped if the board
# takes another. Each package is checked on the way in (the board's running crc32 of what it got
# against the package's own) and after it (the board's reply, then its slot listing: Stco reads the
# slot back and checks its image's crc). The first failure stops the run. New modules run from the
# next boot: then `install-modules <dir> --verify` reads the slots, the engines and the voice list.

BOARD_TAG = "armv7em-fpv5-d16-softfp"
# the order of the old image's voice list with every engine built in (strisy, then va ... clarinet: entries 0..66),
# then reed and sine: slots 0..9 on an empty board
DEFAULT_ORDER = ["va", "modal", "bowed", "wind", "ep", "brass", "accordion", "clarinet", "reed", "sine"]
_MODULE_MAGIC, _PACKAGE_MAGIC = 0x4D43534E, 0x5043534E


def _c(b):
    return b.split(b"\0")[0].decode(errors="replace")


def read_package(path, tag):
    """An engine package's checked fields: {id, version, abi, image_size, hot, stream, bulk, stack,
    max_voices, presets (None: not said), bytes}; raises ValueError naming what is wrong."""
    import zlib, json
    data = Path(path).read_bytes()
    if len(data) < 64 or struct.unpack_from("<I", data, 0)[0] != _PACKAGE_MAGIC:
        raise ValueError("not an engine package (no NSCP header)")
    if zlib.crc32(data[:60]) != struct.unpack_from("<I", data, 60)[0]:
        raise ValueError("package header crc")
    abi, = struct.unpack_from("<I", data, 8)
    n, table, size, table_crc = struct.unpack_from("<IIII", data, 16)
    if size != len(data):
        raise ValueError(f"the file has {len(data)} bytes, its header says {size}")
    if not 0 < n <= 32 or table + 48 * n > len(data) or zlib.crc32(data[table:table + 48 * n]) != table_crc:
        raise ValueError("section table")
    image = manifest = None
    for i in range(n):
        e = table + 48 * i
        kind, = struct.unpack_from("<I", data, e)
        stag = _c(data[e + 4:e + 36])
        off, sz, crc = struct.unpack_from("<III", data, e + 36)
        if off + sz > len(data) or zlib.crc32(data[off:off + sz]) != crc:
            raise ValueError(f"section {i} ({stag}) crc")
        if kind == 2 and stag == tag:
            image = data[off:off + sz]
        elif kind == 1:
            manifest = json.loads(data[off:off + sz])
    if image is None:
        raise ValueError(f"no image for this board ({tag})")
    h = image[:256]
    if len(h) < 256 or struct.unpack_from("<I", h, 0)[0] != _MODULE_MAGIC or zlib.crc32(h[:252]) != struct.unpack_from("<I", h, 252)[0]:
        raise ValueError("module header")
    m_abi, = struct.unpack_from("<I", h, 8)
    image_size, reloc_count, _entry, stack, hot, stream, bulk = struct.unpack_from("<IIIIIII", h, 72)
    max_voices, = struct.unpack_from("<i", h, 100)
    if m_abi != abi:
        raise ValueError(f"its module says ABI {m_abi}, the package {abi}")
    presets = manifest.get("presets") if isinstance(manifest, dict) else None
    return {"id": _c(h[116:148]), "version": _c(h[212:244]), "abi": m_abi, "image_size": image_size, "hot": hot,
            "stream": stream, "bulk": bulk, "stack": stack, "max_voices": max_voices,
            "presets": len(presets) if isinstance(presets, list) else None, "bytes": data, "path": Path(path)}


def parse_slots(reply):
    """Stco: ({limit: int}, {slot: dict(state, id, version, abi, size, reason)})."""
    limits, slots = {}, {}
    for line in reply.splitlines():
        line = line.strip()
        if line.startswith("slot limits "):
            w = line.split()[2:]
            limits = {w[i]: int(w[i + 1]) for i in range(0, len(w) - 1, 2)}
            continue
        m = re.match(r"slot (\d+) (empty|partial)$", line)
        if m:
            slots[int(m.group(1))] = {"state": m.group(2), "id": None, "version": None, "abi": None, "size": None, "reason": ""}
            continue
        m = re.match(r"slot (\d+) (\S+) (\S+) (\S+) (\S+) (ok|disabled: (.*))$", line)
        if m:
            num = lambda s: int(s) if s.isdigit() else None
            slots[int(m.group(1))] = {"state": "ok" if m.group(6) == "ok" else "disabled", "id": None if m.group(2) == "-" else m.group(2),
                                      "version": None if m.group(3) == "-" else m.group(3), "abi": num(m.group(4)),
                                      "size": num(m.group(5)), "reason": m.group(7) or ""}
    return limits, slots


def parse_engines(reply):
    """Stce: ([(id, slot, first entry, entries)], [error lines])."""
    ok, err = [], []
    for line in reply.splitlines():
        m = re.match(r"e ok (\d+) (\d+) \S+ (\S+) slot(\d+)", line.strip())
        if m:
            ok.append((m.group(3), int(m.group(4)), int(m.group(1)), int(m.group(2))))
        elif line.startswith("e err"):
            err.append(line.strip())
    return ok, err


def parse_voices(reply):
    """Stcv: [(entry, engine id, preset or None, current)]."""
    out = []
    for line in reply.splitlines():
        m = re.match(r"([ *]) (\d+) (\S+?)(?::(.+?))?\s*$", line)
        if m:
            out.append((int(m.group(2)), m.group(3), m.group(4), m.group(1) == "*"))
    return out


def predict_slots(slots, pkgs):
    """[(package, slot, what the slot holds now)] as the board's installer picks, one after another
    (module_store.cpp start_image): the slot of the same engine, else the first empty or partial one"""
    held = {k: dict(v) for k, v in slots.items()}
    plan = []
    for p in pkgs:
        pick = None
        for k in sorted(held):
            if held[k]["state"] in ("ok", "disabled") and held[k]["id"] == p["id"]:
                pick = k
        if pick is None:
            for k in sorted(held):
                if held[k]["state"] in ("empty", "partial"):
                    pick = k
                    break
        plan.append((p, pick, dict(held[pick]) if pick is not None else None))
        if pick is not None:
            held[pick] = {"state": "ok", "id": p["id"], "version": p["version"], "abi": p["abi"], "size": p["image_size"], "reason": ""}
    return plan


def check_fits(p, limits):
    """what in package p the board refuses (its slot limits, Stco's first line), [] if nothing"""
    why = []
    if "abi" in limits and p["abi"] != limits["abi"]:
        why.append(f"ABI {p['abi']}, the board's is {limits['abi']}")
    for k, lk in (("image_size", "image"), ("hot", "hot"), ("stream", "stream"), ("bulk", "bulk"), ("stack", "stack")):
        if lk in limits and p[k] > limits[lk]:
            why.append(f"{lk} {p[k]} over the board's {limits[lk]}")
    if "voices" in limits and p["max_voices"] < limits["voices"]:
        why.append(f"{p['max_voices']} voices, the board plays {limits['voices']}")
    return why


class UsbLink:
    """The board's bulk console, the interface held for the whole run."""

    def __init__(self):
        self.d = find_device()
        if self.d is None:
            raise SystemExit("Striso board not found on USB")
        usb.util.claim_interface(self.d, BULK_IF)
        _read_all(self.d, 0.05)

    def write(self, b):
        for at in range(0, len(b), 512 * 8):
            self.d.write(EP_OUT, b[at:at + 512 * 8], timeout=20000)

    def read(self, timeout_s):
        try:
            return bytes(self.d.read(EP_IN, 4096, timeout=int(timeout_s * 1000))).decode(errors="replace")
        except usb.core.USBTimeoutError:
            return ""

    def command(self, cmd, wait=0.5):
        self.write(b"Stc" + (cmd if isinstance(cmd, bytes) else cmd.encode()))
        out, deadline = "", time.time() + wait + 3.0
        while time.time() < deadline:
            r = self.read(wait)
            if not r:
                break
            out += r
        return out

    def reboot(self):
        return False  # (the board: the user power-cycles it)

    def close(self):
        try:
            usb.util.release_interface(self.d, BULK_IF)
            usb.util.dispose_resources(self.d)
        except usb.core.USBError:
            pass


class VirtualLink:
    """The same console on the virtual board (striso_virtual: virtual/include/striso_virtual.h), its
    slots kept in a store file: a rehearsal of an install without the board."""

    def __init__(self, dll, store):
        import ctypes as C
        self.C, self.store = C, str(store)
        self.lib = C.CDLL(str(dll))
        L = self.lib
        L.sv_create.restype = C.c_void_p
        L.sv_destroy.argtypes = [C.c_void_p]
        L.sv_advance_ms.argtypes = [C.c_void_p, C.c_int32]
        L.sv_console_write.argtypes = [C.c_void_p, C.c_char_p, C.c_int32]
        L.sv_console_read.argtypes = [C.c_void_p, C.c_char_p, C.c_int32]
        L.sv_last_error.restype = C.c_char_p
        L.sv_firmware_version.restype = C.c_char_p

        class Options(C.Structure):
            _fields_ = [("size", C.c_uint32), ("flash", C.c_void_p), ("flash_len", C.c_uint32), ("drive_dir", C.c_char_p),
                        ("port_key_held", C.c_int32), ("serial", C.c_uint32), ("boot_ms", C.c_int32), ("bank2", C.c_void_p),
                        ("bank2_len", C.c_uint32), ("module_store", C.c_char_p)]
        self.Options = Options
        self.b = None
        self.reboot()

    def reboot(self):
        if self.b:
            self.lib.sv_destroy(self.b)
        o = self.Options()
        o.size = self.C.sizeof(o)
        o.module_store = self.store.encode()
        self.b = self.lib.sv_create(self.C.byref(o))
        if not self.b:
            raise SystemExit(f"sv_create: {self.lib.sv_last_error().decode()}")
        return True

    def write(self, b):
        at = 0
        while at < len(b):
            k = min(len(b) - at, 4096)
            if self.lib.sv_console_write(self.b, bytes(b[at:at + k]), k) == k:
                at += k
            else:
                self.lib.sv_advance_ms(self.b, 5)

    def read(self, timeout_s):
        buf = self.C.create_string_buffer(65536)
        out = b""
        for _ in range(max(1, int(timeout_s * 1000) // 20)):
            self.lib.sv_advance_ms(self.b, 20)
            n = self.lib.sv_console_read(self.b, buf, len(buf))
            if n > 0:
                out += buf.raw[:n]
                break
        return out.decode(errors="replace")

    def command(self, cmd, wait=0.5):
        self.write(b"Stc" + (cmd if isinstance(cmd, bytes) else cmd.encode()))
        out = ""
        for _ in range(int(wait * 1000) // 20 + 25):
            r = self.read(0.02)
            out += r
            if not r and out:
                break
        return out

    def close(self):
        if self.b:
            self.lib.sv_destroy(self.b)
            self.b = None


RECOVERY = ("recovery: nothing else was written. A slot whose install stopped lists as 'partial' (or "
            "'disabled: ...') and is never run; the board keeps working with what it had. Fix the cause and "
            "run the same command again: it replaces a slot that holds the same engine and fills partial ones first.")


def install_one(link, p, slot, log=print):
    """Stci one package; its checks on the way and after. Returns (True, '') or (False, why)."""
    import zlib
    data = p["bytes"]
    link.write(b"Stcis" + struct.pack("<I", len(data)))
    reply, deadline = "", time.time() + 5.0
    while time.time() < deadline and "m begin ok" not in reply and "m err" not in reply:
        reply += link.read(0.25)
    begun = "m begin ok" in reply
    if not begun:
        link.write(data)  # (the board takes the announced bytes whatever it answers: in step again)
        link.read(1.0)
        return False, (re.search(r"m err [^\r\n]*", reply) or [f"no answer to Stci: {reply.strip()!r}"])[0]
    out = reply
    for at in range(0, len(data), 4096):  # (all of it, after an "m err" too: the board drops the rest)
        link.write(data[at:at + 4096])
        out += link.read(0.05)
        if "m err timeout" in out:  # (but not after a timeout: the board took the stream as ended, and
            break                   # would read the rest as commands)
    deadline = time.time() + 60.0  # (a sector's erase, its neighbours staged and written back)
    while time.time() < deadline and not re.search(r"m (ok|err) [^\r\n]*\r?\n", out):
        out += link.read(0.5)
    m = re.search(r"m err ([^\r\n]*)", out)
    if m:
        return False, f"m err {m.group(1)}"
    # (the board's hex is upper case: chprintf's; every 4 KB boundary before the last byte is reported)
    progress = re.findall(r"^m (\d+) ([0-9a-fA-F]{8})\s*$", out, re.M)
    for got, crc in progress:
        if int(crc, 16) != zlib.crc32(data[:int(got)]):
            return False, f"the board's crc32 of its first {got} bytes is {crc}, the package's {zlib.crc32(data[:int(got)]):08x}"
    if "m ok " in out and len(progress) != (len(data) - 1) // 4096:
        return False, f"the board reported {len(progress)} crc32s of the {(len(data) - 1) // 4096} 4 KB steps: {out.strip()[-200:]!r}"
    m = re.search(r"m ok (\d+) (\S+) (\S+) (\d+)", out)
    if not m:
        return False, f"no answer after the package: {out.strip()[-200:]!r}"
    k, mid, ver, abi = int(m.group(1)), m.group(2), m.group(3), int(m.group(4))
    if (mid, ver, abi) != (p["id"], p["version"], p["abi"]):
        return False, f"the board installed {mid} {ver} ABI {abi}, the package is {p['id']} {p['version']} ABI {p['abi']}"
    if slot is not None and k != slot:
        return False, f"the board took slot {k}, the plan said {slot}"
    # read back: the slot as the board lists it now (Stco inspects it: its header, record and image crc)
    _, slots = parse_slots(link.command("o", 1.0))
    s = slots.get(k)
    if not s or s["state"] != "ok" or (s["id"], s["version"], s["abi"], s["size"]) != (p["id"], p["version"], p["abi"], p["image_size"]):
        return False, f"slot {k} lists as {s} after the install, not {p['id']} {p['version']} ok"
    log(f"  slot {k:2d}: {p['id']} {p['version']} ok ({len(data)} bytes, crc checked on the way, slot read back ok)")
    return True, ""


def verify_installed(link, pkgs, log=print):
    """After a boot: every package's engine is in its slot (Stco ok), loaded (Stce ok, with its
    entries) and in the voice list (Stcv). Returns the problems ([] when none)."""
    bad = []
    _, slots = parse_slots(link.command("o", 1.0))
    engines, errs = parse_engines(link.command("e", 1.0))
    vs = parse_voices(link.command("v", 1.0))
    loaded = {e[0]: e for e in engines}
    for p in pkgs:
        held = [k for k, s in slots.items() if s["id"] == p["id"]]
        if not held or slots[held[0]]["state"] != "ok" or slots[held[0]]["version"] != p["version"]:
            bad.append(f"{p['id']}: slot {held[0] if held else '-'} is {slots.get(held[0]) if held else 'not there'}")
            continue
        e = loaded.get(p["id"])
        if not e:
            bad.append(f"{p['id']}: in slot {held[0]} but not loaded (Stce: {errs or 'no line'}; power-cycle the board after an install)")
            continue
        n = sum(1 for v in vs if v[1] == p["id"])
        if n != e[3] or (p["presets"] is not None and e[3] != max(1, p["presets"])):
            bad.append(f"{p['id']}: {e[3]} entries loaded, {n} in the voice list" + (f", the package has {p['presets']} presets" if p["presets"] is not None else ""))
            continue
        log(f"  {p['id']:10s} slot {held[0]:2d} {p['version']}: loaded, voice entries {e[2]}..{e[2] + e[3] - 1}")
    for line in errs:
        bad.append(f"the board: {line}")
    return bad


def install_modules(argv):
    """install-modules <dir> [--order a,b,...] [--dry-run | --verify] [--yes (--backup <file.uf2> | --backup-done)]
    [--virtual <striso_virtual dll> --store <file>]"""
    import argparse
    ap = argparse.ArgumentParser(prog="striso.py install-modules")
    ap.add_argument("dir")
    ap.add_argument("--order", help="engine ids, comma separated (default: " + ",".join(DEFAULT_ORDER) + ")")
    ap.add_argument("--dry-run", action="store_true", help="check the packages and print the plan; no board")
    ap.add_argument("--verify", action="store_true", help="read only: the packages' engines installed, loaded and listed")
    ap.add_argument("--yes", action="store_true", help="write the slots (after the checks)")
    ap.add_argument("--backup", help="the backup of the board's CURRENT.UF2 (striso.py backup): its version must be the board's")
    ap.add_argument("--backup-done", action="store_true", help="the firmware was backed up some other way")
    ap.add_argument("--virtual", help="rehearse on the virtual board: striso_virtual's library")
    ap.add_argument("--store", help="(--virtual) its module slots' file")
    a = ap.parse_args(argv)

    tag = BOARD_TAG
    if a.virtual:
        import platform
        arch = "arm64" if platform.machine().lower() in ("arm64", "aarch64") else "x86_64"
        tag = f"{arch}-{ {'Windows': 'windows', 'Darwin': 'macos'}.get(platform.system(), 'linux') }"
    order = [s for s in (a.order or ",".join(DEFAULT_ORDER)).split(",") if s]
    pkgs, problems = [], []
    for eid in order:
        path = Path(a.dir) / f"{eid}.awvapkg"
        if not path.exists():
            problems.append(f"{path}: not there")
            continue
        try:
            p = read_package(path, tag)
        except ValueError as e:
            problems.append(f"{path.name}: {e}")
            continue
        if p["id"] != eid:
            problems.append(f"{path.name}: its engine is {p['id']}, not {eid}")
        pkgs.append(p)
    extra = sorted({f.stem for f in Path(a.dir).glob("*.awvapkg")} - set(order))
    print(f"packages ({tag}) in {a.dir}:")
    for p in pkgs:
        print(f"  {p['id']:10s} {p['version']:16s} ABI {p['abi']}  image {p['image_size']:6d}  hot {p['hot']:6d}  stream {p['stream']:6d}"
              f"  bulk {p['bulk']:6d}  stack {p['stack']:4d}  voices {p['max_voices']}")
    if extra:
        print(f"  (not in the order, left out: {', '.join(extra)})")
    if problems:
        raise SystemExit("REFUSED, nothing written:\n  " + "\n  ".join(problems))
    if a.dry_run:
        print("plan on an empty board: " + ", ".join(f"slot {i}: {p['id']}" for i, p in enumerate(pkgs)))
        print("(dry run: no board touched)")
        return

    link = VirtualLink(a.virtual, a.store or Path(a.dir) / "virtual.store") if a.virtual else UsbLink()
    try:
        ver = link.command("V", 0.5).strip().splitlines()
        print(f"board: {ver[0] if ver else '(no version reply)'}")
        if a.verify:
            bad = verify_installed(link, pkgs)
            if bad:
                raise SystemExit("VERIFY FAILED:\n  " + "\n  ".join(bad))
            print(f"verified: {len(pkgs)} engines installed, loaded and in the voice list")
            return
        limits, slots = parse_slots(link.command("o", 1.0))
        if not limits:
            raise SystemExit("REFUSED, nothing written: the board doesn't list module slots (Stco): its firmware has no module store")
        print("slot limits: " + " ".join(f"{k} {v}" for k, v in limits.items()))
        # the image: strisy built in, every other engine a module (an engine in the voice list that
        # no slot gives is built in)
        from_slots = {e[0] for e in parse_engines(link.command("e", 1.0))[0]}
        built_in = sorted({v[1] for v in parse_voices(link.command("v", 1.0))} - from_slots)
        if built_in != ["strisy"]:
            raise SystemExit(f"REFUSED, nothing written: engines built into this firmware: {built_in}. Flash the strisy image "
                             "(strisy built in, every engine a module) first")
        bad = [f"{p['id']}: {w}" for p in pkgs for w in check_fits(p, limits)]
        if bad:
            raise SystemExit("REFUSED, nothing written: the board's limits:\n  " + "\n  ".join(bad))
        plan = predict_slots(slots, pkgs)
        print("slots now and the plan:")
        planned = {k for _, k, _ in plan if k is not None}
        for k in sorted(slots):
            s = slots[k]
            now = s["state"] if s["state"] in ("empty", "partial") else f"{s['id']} {s['version']} {s['state']}{' ' + s['reason'] if s['reason'] else ''}"
            new = next((f"<- {p['id']} {p['version']}" + (" (replaces it)" if was and was.get("id") == p["id"] else "")
                        for p, kk, was in plan if kk == k), "(kept)" if s["state"] not in ("empty", "partial") else "")
            print(f"  slot {k:2d}: {now:40s} {new}")
        if any(k is None for _, k, _ in plan):
            raise SystemExit("REFUSED, nothing written: not enough free slots for " + ", ".join(p["id"] for p, k, _ in plan if k is None)
                             + " (erase one with: striso.py cmd z<NN>)")
        print("""
!! This WRITES THE BOARD'S FLASH: bank 2, sectors 2-6 (the module slots), with the firmware's own flash
!! driver. A slot's sector holds three slots: its neighbours are staged in RAM and written back. The preset
!! store (sectors 0-1) and devspec (sector 7: serial, calibration) are never touched. Back up the board's
!! firmware first (striso.py backup: CURRENT.UF2) and keep the board powered and connected throughout.""")
        if not a.yes:
            raise SystemExit("not written: run again with --yes and --backup <CURRENT.UF2 backup> (or --backup-done)")
        if not a.virtual:
            if a.backup:
                bv = uf2_version(Path(a.backup).read_bytes()) if Path(a.backup).is_file() else None
                if not bv:
                    raise SystemExit(f"REFUSED, nothing written: {a.backup} isn't a firmware UF2 backup")
                if not ver or bv not in ver[0]:
                    raise SystemExit(f"REFUSED, nothing written: the backup is {bv}, the board runs {ver[0] if ver else '?'}")
                print(f"backup: {a.backup} ({bv})")
            elif not a.backup_done:
                raise SystemExit("REFUSED, nothing written: no firmware backup: --backup <CURRENT.UF2 backup> or --backup-done")
        done = []
        for p, k, _ in plan:
            ok, why = install_one(link, p, k)
            if not ok:
                if why.startswith("m err erase failed") and not done:
                    raise SystemExit(f"STOPPED at {p['id']}: {why}\nthis firmware doesn't write bank 2 (built without "
                                     "STRISO_BANK2_WRITES): flash the image with bank-2 writes on, then run this again. "
                                     "Nothing was changed.")
                print(f"STOPPED at {p['id']} (slot {k}): {why}")
                print(f"installed before it: {', '.join(done) or 'none'}; not installed: "
                      f"{', '.join(q['id'] for q, _, _ in plan[len(done):])}")
                print("bank 2's flash controller now (read only, Stcb):\n  " + "\n  ".join(link.command("b", 0.5).strip().splitlines()))
                raise SystemExit(RECOVERY)
            done.append(p["id"])
        print(f"installed {len(done)}: {', '.join(done)}")
        if link.reboot():
            bad = verify_installed(link, pkgs)
            if bad:
                raise SystemExit("VERIFY FAILED after the reboot:\n  " + "\n  ".join(bad))
            print("verified after a reboot: every engine loaded and in the voice list")
        else:
            print("the modules run from the next boot: power-cycle the board (unplug and replug USB), then run\n"
                  f"  striso.py install-modules {a.dir} --verify" + (f" --order {','.join(order)}" if a.order else ""))
    finally:
        link.close()


def main(argv):
    if not argv:
        raise SystemExit(__doc__)
    cmd = argv[0]
    if cmd == "version":
        print(console("V").strip())
    elif cmd == "threads":
        print(console("I").rstrip())
    elif cmd == "load":
        print(load(float(argv[1]) if len(argv) > 1 else 2.0))
    elif cmd == "voice":
        if len(argv) > 1:
            print(select_voice(argv[1]))
        else:
            for i, name, cur in voices():
                print(f"{'*' if cur else ' '} {i:2d} {name}")
    elif cmd == "params":
        head, ps = params(TARGETS.get(argv[1], 0) if len(argv) > 1 else 0)
        print(head)
        for i, name, group, lo, hi, val, kind in ps:
            print(f"  {i:3d} {group:>10s}/{name:<14s} {val:10.4g}   [{lo:g} .. {hi:g}]{'  int' if kind == 1 else '  on/off' if kind == 2 else ''}")
    elif cmd == "set":
        tgt = TARGETS.get(argv[1], 0)
        rest = argv[2:] if argv[1] in TARGETS else argv[1:]
        print(set_param(tgt, rest[0], rest[1]))
    elif cmd == "save-touch":
        save_touch()
    elif cmd == "profile":
        console("P")
        time.sleep(float(argv[1]) if len(argv) > 1 else 2.0)
        print(console("P").rstrip())
    elif cmd == "bank2":
        print(console("b").rstrip())
    elif cmd == "cmd":
        print(console(argv[1], wait=float(argv[2]) if len(argv) > 2 else 0.3).rstrip())
    elif cmd == "bootloader":
        print(enter_bootloader())
    elif cmd == "backup":
        backup(enter_bootloader())
    elif cmd == "flash":
        flash(argv[1], do_backup="--no-backup" not in argv)
    elif cmd == "install-modules":
        install_modules(argv[1:])
    else:
        raise SystemExit(__doc__)


if __name__ == "__main__":
    main(sys.argv[1:])
