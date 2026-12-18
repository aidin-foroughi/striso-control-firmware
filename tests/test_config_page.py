"""The board's information page (src/app/config_editor/config.htm), which the UF2 bootloader serves
as CONFIG.HTM in update mode from the .fwinfo record's seven segments (src/app/start.c): part 1,
the device id, the firmware version, part 2, the default config, the flash config, part 3.
- config_editor.py splits it into three parts, none empty (the bootloader's segments are never
  empty; tools/fwinfo_check.py checks all seven in the built firmware);
- the page has no script: no <script>, no event handler attribute, no javascript: URL;
- the config records go into a hidden raw-text element, so the page shows only its text.
Exit code 1 on a failure."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "src/app/config_editor"))
from config_editor import parts  # noqa: E402

failures = []


def check(ok, what):
    if not ok:
        failures.append(what)
        print("FAILED:", what)


page = (ROOT / "src/app/config_editor/config.htm").read_bytes()
p1, p2, p3 = parts(page)
check(all(len(p) > 0 for p in (p1, p2, p3)), "three parts, none empty")
check(all(b < 128 for b in page), "plain ASCII")
low = page.lower()
check(b"<script" not in low, "no <script>")
check(b"javascript:" not in low, "no javascript: URL")
check(not re.search(rb"<[^>]*\son\w+\s*=", low), "no event handler attribute")
check(p2.endswith(b"<xmp hidden>") and p3.startswith(b"</xmp>"), "the config records in a hidden <xmp>")
check(b"Striso Live" in p1, "it says where the settings are edited")
# as the bootloader assembles it: a 16-byte id (NUL padded), the version, two config copies
served = p1 + b"SB12345\0\0\0\0\0\0\0\0\0" + b"Firmware version: striso_control_v9.9.9" + p2 + \
    b"iGpreset1       " * 4 + b"\xff" * 64 + p3
check(served.count(b"<xmp hidden>") == 1 and served.endswith(b"</html>\n"), "the served page is whole")

print("config page checks:", f"{len(failures)} FAILED" if failures else "passed")
sys.exit(1 if failures else 0)
