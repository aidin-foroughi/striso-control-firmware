#!/usr/bin/env python3
"""Embed the board's information page (config.htm) in the firmware as C arrays, split at the
{FWVERSION} and {CONFIGDATA} placeholders the firmware fills in. The UF2 bootloader serves it as
CONFIG.HTM from the .fwinfo record (src/app/start.c): part 1, the device id, the firmware version,
part 2, the default config, the flash config, part 3. The page is static HTML without script: the
settings are edited in Striso Live, through the firmware's console.

usage: config_editor.py [config.htm] [config_editor.h]
(defaults: config.htm next to this script, config_editor.h next to it; the build writes the
header into its own directory, build/<preset>/generated/config_editor/)"""
import os
import sys


def convert_to_carray(file_content, var_name):
    outp = "const unsigned long %s_len = %d;\n" % (var_name, len(file_content))
    outp += "const unsigned char %s[] __attribute__((aligned(16))) = {" % var_name
    for i in range(len(file_content)):
        if i % 16 == 0:
            outp += "\n"
        outp += "0x%02x, " % file_content[i]
    outp += "\n};\n"
    return outp


def parts(page):
    """the page's three parts, around {FWVERSION} and {CONFIGDATA} (each placeholder once)"""
    for p in (b"{FWVERSION}", b"{CONFIGDATA}"):
        if page.count(p) != 1:
            raise SystemExit(f"config.htm: {p.decode()} must be there once")
    p1, remainder = page.split(b"{FWVERSION}")
    p2, p3 = remainder.split(b"{CONFIGDATA}")
    if not (p1 and p2 and p3):
        raise SystemExit("config.htm: a part is empty (the bootloader's segments are never empty)")
    return p1, p2, p3


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    src = argv[1] if len(argv) > 1 else os.path.join(here, "config.htm")
    dst = argv[2] if len(argv) > 2 else os.path.join(here, "config_editor.h")
    with open(src, mode='rb') as f:
        p1, p2, p3 = parts(f.read())
    outpbuf = convert_to_carray(p1, "confightm_p1")
    outpbuf += convert_to_carray(p2, "confightm_p2")
    outpbuf += convert_to_carray(p3, "confightm_p3")
    os.makedirs(os.path.dirname(os.path.abspath(dst)), exist_ok=True)
    # newline='\n': the same bytes on every platform
    with open(dst, mode='w', newline='\n') as f:
        f.write(outpbuf)


if __name__ == "__main__":
    main(sys.argv)
