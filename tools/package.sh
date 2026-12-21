#!/usr/bin/env bash
# The release files, as CI publishes them for a tag v* (.github/workflows/firmware.yml) and
# tools/release_dryrun.sh makes them on a PC.
#
# Usage:
#   tools/package.sh uf2 <dist>
#       build/firmware/striso_control.uf2 (tools/build.sh) to <dist>/striso_control_<fw version>.uf2,
#       the version the firmware reports (build/firmware/generated/fwversion.h)
#   tools/package.sh modules <dist>
#       the board's engine packages, built with the firmware (build/firmware/modules/<id>.awvapkg:
#       cmake --build --preset firmware --target target_modules; the fault_* test modules left
#       out), to <dist>/striso_modules_<fw version>.zip: a folder striso_modules_<fw version>/ of
#       order.txt and its <id>.awvapkg files, for `striso install-modules <that folder>`
#   tools/package.sh virtual <build dir> <dist> [<version>]
#       the virtual board built by tools/virtual.sh (Windows: build/host-virtual, macOS:
#       UNIVERSAL=1, build/host-virtual-universal) to
#       <dist>/striso_virtual-<version>-<platform>.zip   platform: windows-x64 | macos-universal
#       with the library, include/striso_virtual.h, COPYING, the factory store and manifest.json:
#       the factory store is the board's install (every awva engine a module, slots 0..9:
#       virtual/tests/stores/factory.store; macOS one per architecture, factory.store.arm64 and
#       .x86_64), for a host to start a board on (sv_options.module_store, a copy of it), as the
#       board itself has its modules installed; the manifest names it (factory_store: architecture
#       -> file) and its sha256s (factory_store_sha256). The release version,
#       the firmware version and the C API version the library reports (sv_firmware_version,
#       sv_api_version, read by loading it: on macOS each architecture), its sha256, the commit,
#       the libraries it links, the minimum OS version. Checks: macOS, both arm64 and x86_64 load
#       (x86_64 under Rosetta) and agree, nothing linked outside the system (/usr/lib, /System);
#       Windows, a 64-bit DLL that loads.
#       <version>: default `git describe --tags --always --dirty` (on a tag: the tag)
#   tools/package.sh sums <dist>
#       <dist>/SHA256SUMS of every other file in <dist>
#   tools/package.sh check <dist> [<platform>...]
#       checks a release directory: SHA256SUMS, the UF2 (every block: magic, numbering, the board's
#       family 0xa21e1295, above the bootloader), the modules zip (the UF2's version; every package's
#       header, one ABI), each virtual zip against its manifest and name, a virtual zip for each
#       <platform> given (windows-x64, macos-universal), one version for all virtual zips
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
FW="$(cd "$HERE/.." && pwd)"
die() { echo "package.sh: $*" >&2; exit 1; }
py="$(command -v python3 || command -v python)" || die "no python3"

uf2() {
  local dist="$1" v
  v="$(sed -n 's/.*FWVERSION "\(.*\)".*/\1/p' "$FW/build/firmware/generated/fwversion.h")"
  [ -n "$v" ] || die "no version in build/firmware/generated/fwversion.h"
  mkdir -p "$dist"
  cp "$FW/build/firmware/striso_control.uf2" "$dist/striso_control_$v.uf2"
  echo "$dist/striso_control_$v.uf2"
}

modules() {
  local dist="$1" v
  v="$(sed -n 's/.*FWVERSION "\(.*\)".*/\1/p' "$FW/build/firmware/generated/fwversion.h")"
  [ -n "$v" ] || die "no version in build/firmware/generated/fwversion.h"
  mkdir -p "$dist"
  PKG_FACTORY="$FW/cmake/factory.cmake" PKG_SRC="$FW/build/firmware/modules" \
    PKG_OUT="$dist/striso_modules_$v.zip" PKG_TOP="striso_modules_$v" "$py" - <<'EOF'
import os, re, sys, zipfile
src, out, top = os.environ["PKG_SRC"], os.environ["PKG_OUT"], os.environ["PKG_TOP"]
with open(os.environ["PKG_FACTORY"], encoding="utf-8") as cmake:
    factory = re.search(r"^\s*set\(STRISO_FACTORY_MODULES\s+([^)]*)\)", cmake.read(), re.M)
    if not factory:
        sys.exit("package.sh: no factory order in cmake/factory.cmake")
    ids = factory.group(1).split()
with open(os.path.join(src, "order.txt"), encoding="utf-8") as order:
    if not ids or len(set(ids)) != len(ids) or order.read().splitlines() != ids:
        sys.exit(f"package.sh: {src}/order.txt does not match the factory install")
# A reused build may also hold obsolete packages and the fault_* test modules.
pkgs = [i + ".awvapkg" for i in ids]
for name in pkgs:
    if not os.path.isfile(os.path.join(src, name)):
        sys.exit(f"package.sh: missing {src}/{name} (cmake --build --preset firmware --target target_modules)")
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    z.write(os.path.join(src, "order.txt"), f"{top}/order.txt")
    for f in pkgs:
        z.write(os.path.join(src, f), f"{top}/{f}")
print(f"{out}: {' '.join(ids)}")
EOF
}

virtual() {
  local bdir="$1" dist="$2" version="${3:-}" platform lib deps commit minos
  [ -n "$version" ] || version="$(git -C "$FW" describe --tags --always --dirty)"
  commit="$(git -C "$FW" rev-parse HEAD 2>/dev/null || echo unknown)"
  case "$(uname -s)" in
  MINGW* | MSYS* | CYGWIN*) platform=windows-x64 lib="$bdir/virtual/striso_virtual.dll" ;;
  Darwin) platform=macos-universal lib="$bdir/virtual/libstriso_virtual.dylib" ;;
  *) die "releases are for Windows and macOS" ;;
  esac
  [ -f "$lib" ] || die "no $lib (tools/virtual.sh build)"
  local stores="$bdir/virtual/tests/stores"
  case "$platform" in
  windows-x64) [ -f "$stores/factory.store" ] || die "no $stores/factory.store (tools/virtual.sh build)" ;;
  *) for a in arm64 x86_64; do [ -f "$stores/factory.store.$a" ] || die "no $stores/factory.store.$a (UNIVERSAL=1 tools/virtual.sh build)"; done ;;
  esac
  if [ "$platform" = windows-x64 ]; then
    deps="" # read from the DLL's import directory below
    minos="windows=10"
  else
    local archs a
    archs="$(lipo -archs "$lib")"
    minos=""
    for a in arm64 x86_64; do
      case " $archs " in *" $a "*) ;; *) die "$lib has no $a (lipo: $archs): build with UNIVERSAL=1" ;; esac
      minos+="$a=$(otool -arch "$a" -l "$lib" | awk '/^ *(minos|version) /{print $2; exit}') "
    done
    # otool -L: the file, its install name, then what it links
    deps="$(otool -arch arm64 -L "$lib" | tail -n +3 | awk '{print $1}')"
    if grep -Ev '^(/usr/lib/|/System/)' <<< "$deps"; then die "$lib links the above outside the system"; fi
  fi
  local name="striso_virtual-$version-$platform"
  mkdir -p "$dist"
  # the values go in the environment (a python found as a Windows .bat shim mangles arguments)
  PKG_FW="$FW" PKG_LIB="$lib" PKG_OUT="$dist/$name.zip" PKG_NAME="$name" PKG_VERSION="$version" \
    PKG_PLATFORM="$platform" PKG_COMMIT="$commit" PKG_DEPS="$deps" PKG_MINOS="$minos" PKG_STORES="$stores" "$py" - <<'EOF'
import hashlib, json, os, struct, subprocess, sys, zipfile
fw, lib, out, name, version, plat, commit, deps, minos, stores = (os.environ["PKG_" + k] for k in
    ("FW", "LIB", "OUT", "NAME", "VERSION", "PLATFORM", "COMMIT", "DEPS", "MINOS", "STORES"))
lib = os.path.abspath(lib)

def query(prefix):
    # sv_api_version() and sv_firmware_version() of the library, loaded by a python of that arch
    code = ("import ctypes,sys; l=ctypes.CDLL(sys.argv[1]); l.sv_firmware_version.restype=ctypes.c_char_p;"
            "print(l.sv_api_version()); print(l.sv_firmware_version().decode())")
    r = subprocess.run(prefix + ["-c", code, lib], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f"package.sh: loading {lib} with {' '.join(prefix)} failed:\n{r.stdout}{r.stderr}")
    api, fwv = r.stdout.split("\n")[:2]
    return int(api), fwv

def pe_imports(data):
    # a PE32+ DLL's machine and the DLLs it imports (its import directory; no tool needed)
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[:2] != b"MZ" or data[pe:pe + 4] != b"PE\0\0":
        sys.exit("package.sh: not a PE file")
    machine, nsec = struct.unpack_from("<HH", data, pe + 4)
    optsize = struct.unpack_from("<H", data, pe + 20)[0]
    opt = pe + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x20B:
        sys.exit("package.sh: not a 64-bit (PE32+) DLL")
    imp_rva = struct.unpack_from("<I", data, opt + 112 + 8)[0]
    secs = [struct.unpack_from("<IIII", data, opt + optsize + 40 * i + 8) for i in range(nsec)]
    def off(rva):
        for vsize, va, rawsize, raw in secs:
            if va <= rva < va + max(vsize, rawsize):
                return raw + rva - va
        sys.exit(f"package.sh: RVA {rva:#x} in no section")
    names, d = [], off(imp_rva)
    while any(desc := struct.unpack_from("<5I", data, d)):
        n = off(desc[3])
        names.append(data[n:data.index(b"\0", n)].decode())
        d += 20
    return machine, names

if plat.startswith("windows"):
    if struct.calcsize("P") != 8:
        sys.exit("package.sh: a 64-bit python is needed to check the DLL")
    machine, imports = pe_imports(open(lib, "rb").read())
    if machine != 0x8664:
        sys.exit(f"package.sh: {lib} is for machine {machine:#x}, not x64")
    deps = " ".join(imports)
    archs = {"x86_64": query([sys.executable])}
else:
    # a python that runs as either architecture: /usr/bin/python3 (Xcode's), else python.org's
    # universal2 build (macOS 27's Command Line Tools python is arm64 only; Homebrew's may be too)
    def universal(py):
        return all(subprocess.run(["arch", "-" + a, py, "-c", ""], capture_output=True).returncode == 0
                   for a in ("arm64", "x86_64"))
    pys = ["/usr/bin/python3", "/Library/Frameworks/Python.framework/Versions/Current/bin/python3"]
    py = next((p for p in pys if os.path.exists(p) and universal(p)), None)
    if py is None:
        sys.exit("package.sh: no python here runs as both arm64 and x86_64 (" + ", ".join(pys) +
                 "): install Xcode or python.org's universal2 Python")
    archs = {a: query(["arch", "-" + a, py]) for a in ("arm64", "x86_64")}
if len(set(archs.values())) != 1:
    sys.exit(f"package.sh: the architectures disagree: {archs}")
api, fwv = next(iter(archs.values()))
data = open(lib, "rb").read()
manifest = {
    "name": "striso_virtual",
    "version": version,
    "platform": plat,
    "architectures": sorted(archs),
    "library": os.path.basename(lib),
    "sha256": hashlib.sha256(data).hexdigest(),
    "api_version": api,
    "firmware_version": fwv,
    "commit": commit,
    "header": "striso_virtual.h",
    "links": deps.split(),
    "minimum_os": dict(kv.split("=") for kv in minos.split()),
}
# the factory store: the board's install, one per architecture (a store holds its machine's images)
store_files = {"x86_64": "factory.store"} if plat.startswith("windows") else {a: f"factory.store.{a}" for a in ("arm64", "x86_64")}
store_data = {f: open(os.path.join(stores, f), "rb").read() for f in store_files.values()}
manifest["factory_store"] = store_files
manifest["factory_store_sha256"] = {f: hashlib.sha256(b).hexdigest() for f, b in store_data.items()}
if any(d.upper().startswith(("MSVCP", "VCRUNTIME")) for d in manifest["links"]):
    # MSVCP140_ATOMIC_WAIT.dll: Visual Studio 2019 16.8 (14.28) or later
    manifest["runtime"] = "Microsoft Visual C++ Redistributable 2015-2022 (x64), 14.28 or later"
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
    z.writestr(f"{name}/{manifest['library']}", data)
    z.write(os.path.join(fw, "virtual/include/striso_virtual.h"), f"{name}/striso_virtual.h")
    z.write(os.path.join(fw, "COPYING"), f"{name}/COPYING")
    for f, b in store_data.items():
        z.writestr(f"{name}/{f}", b)
    z.writestr(f"{name}/manifest.json", json.dumps(manifest, indent=2) + "\n")
print(out)
print(json.dumps(manifest, indent=2))
EOF
}

sums() {
  PKG_DIST="$1" "$py" - <<'EOF'
import hashlib, os, sys
d = os.environ["PKG_DIST"]
names = sorted(f for f in os.listdir(d) if f != "SHA256SUMS" and os.path.isfile(os.path.join(d, f)))
if not names:
    sys.exit(f"package.sh: nothing in {d}")
lines = "".join(f"{hashlib.sha256(open(os.path.join(d, f), 'rb').read()).hexdigest()}  {f}\n" for f in names)
open(os.path.join(d, "SHA256SUMS"), "w", newline="\n").write(lines)
print(lines, end="")
EOF
}

check() {
  PKG_DIST="$1" PKG_PLATFORMS="${*:2}" "$py" - <<'EOF'
import hashlib, json, os, re, struct, sys, zipfile
d, platforms = os.environ["PKG_DIST"], os.environ["PKG_PLATFORMS"].split()
errors = []
def err(m): errors.append(m)
files = sorted(f for f in os.listdir(d) if os.path.isfile(os.path.join(d, f)))
def sha(f): return hashlib.sha256(open(os.path.join(d, f), "rb").read()).hexdigest()

# SHA256SUMS: every other file, each hash
sums = {}
if "SHA256SUMS" not in files:
    err("no SHA256SUMS")
else:
    for line in open(os.path.join(d, "SHA256SUMS")):
        h, _, f = line.rstrip("\n").partition("  ")
        sums[f] = h
for f in files:
    if f != "SHA256SUMS" and sums.get(f) != sha(f):
        err(f"SHA256SUMS: {f} missing or wrong")
for f in sums:
    if f not in files:
        err(f"SHA256SUMS lists {f}, which is not there")

# the UF2: the firmware (strisy built in, every awva engine a module), every block well formed, for
# the board's family, above the bootloader (0x08040000)
uf2s = [f for f in files if f.endswith(".uf2")]
if len(uf2s) != 1:
    err(f"want one UF2: {uf2s}")
for f in uf2s:
    b = open(os.path.join(d, f), "rb").read()
    n = len(b) // 512
    if len(b) % 512 or not n:
        err(f"{f}: {len(b)} bytes is not whole 512-byte blocks"); continue
    for i in range(n):
        m0, m1, flags, addr, size, no, total, fam = struct.unpack_from("<8I", b, i * 512)
        end, = struct.unpack_from("<I", b, i * 512 + 508)
        if (m0, m1, end) != (0x0A324655, 0x9E5D5157, 0x0AB16F30) or no != i or total != n \
                or not flags & 0x2000 or fam != 0xA21E1295 or addr < 0x08040000 or size > 476:
            err(f"{f}: block {i} is not a UF2 block of this board (flags {flags:#x} family {fam:#x} addr {addr:#x})")
            break
    print(f"{f}: {n} blocks, {sha(f)[:16]}")

# the board's engine packages: one zip of the UF2's version, order.txt and its <id>.awvapkg, each a whole
# package (awva's nsc/package.h header: NSCP, format 1, its file size), all of one ABI
mods = [f for f in files if re.fullmatch(r"striso_modules_(.+)\.zip", f)]
if len(mods) != 1:
    err(f"want one striso_modules_<version>.zip: {mods}")
for f in mods:
    top = f[:-4]
    if [u[len("striso_control_"):-4] for u in uf2s] != [top[len("striso_modules_"):]]:
        err(f"{f}: not the UF2's version ({uf2s})")
    with zipfile.ZipFile(os.path.join(d, f)) as z:
        if z.testzip() is not None:
            err(f"{f}: corrupt"); continue
        names, abis = z.namelist(), set()
        order = f"{top}/order.txt"
        if names.count(order) != 1:
            err(f"{f}: want one {order}"); continue
        try:
            ids = z.read(order).decode("utf-8").splitlines()
        except UnicodeDecodeError:
            err(f"{f}: {order} is not UTF-8"); continue
        names.remove(order)
        if not ids or len(set(ids)) != len(ids) or names != [f"{top}/{i}.awvapkg" for i in ids]:
            err(f"{f}: order.txt does not match the archived packages in factory order"); continue
        for n in names:
            b = z.read(n)
            if not re.fullmatch(re.escape(top) + r"/[a-z0-9_]+\.awvapkg", n) or n.split("/")[1].startswith("fault_"):
                err(f"{f}: {n} is not <folder>/<engine>.awvapkg"); continue
            if len(b) < 64:
                err(f"{f}: {n} has a truncated package header"); continue
            # awva-package's PackageHeader: format and header_size are u16, file_size is at 24.
            magic, fmt, hsize, abi, size = struct.unpack_from("<4sHHI12xI", b)
            if (magic, fmt, hsize, size) != (b"NSCP", 1, 64, len(b)):
                err(f"{f}: {n} is not a whole engine package"); continue
            abis.add(abi)
        if not names or len(abis) != 1:
            err(f"{f}: {len(names)} packages, ABIs {sorted(abis)}: want packages of one ABI")
        else:
            print(f"{f}: {len(names)} engine packages, ABI {abis.pop()}")

# the virtual boards: a zip per platform, each with its library, header, licence and a manifest
# that matches the library and the file name
zips = {}
for f in files:
    m = re.fullmatch(r"striso_virtual-(.+)-(windows-x64|macos-universal)\.zip", f)
    if f.endswith(".zip") and not m and f not in mods:
        err(f"{f}: not a striso_virtual-<version>-<platform>.zip")
    if m:
        zips[m.group(2)] = f
        version, plat, top = m.group(1), m.group(2), f[:-4]
        with zipfile.ZipFile(os.path.join(d, f)) as z:
            if z.testzip() is not None:
                err(f"{f}: corrupt"); continue
            names = set(z.namelist())
            try:
                man = json.loads(z.read(f"{top}/manifest.json"))
            except KeyError:
                err(f"{f}: no {top}/manifest.json"); continue
            lib = f"{top}/{man.get('library')}"
            stores = man.get("factory_store") or {}
            want = {lib, f"{top}/striso_virtual.h", f"{top}/COPYING", f"{top}/manifest.json"} | {f"{top}/{s}" for s in stores.values()}
            if names != want:
                err(f"{f}: files {sorted(names)}, want {sorted(want)}"); continue
            want_store_archs = ["arm64", "x86_64"] if plat == "macos-universal" else ["x86_64"]
            if sorted(stores) != want_store_archs:
                err(f"{f}: factory_store for {sorted(stores)}, want {want_store_archs}")
            for s in stores.values():
                if hashlib.sha256(z.read(f"{top}/{s}")).hexdigest() != (man.get("factory_store_sha256") or {}).get(s):
                    err(f"{f}: {s}'s sha256 is not the manifest's")
            if hashlib.sha256(z.read(lib)).hexdigest() != man.get("sha256"):
                err(f"{f}: the library's sha256 is not the manifest's")
            if man.get("version") != version or man.get("platform") != plat:
                err(f"{f}: manifest says {man.get('version')} {man.get('platform')}")
            if not isinstance(man.get("api_version"), int) or not man.get("firmware_version"):
                err(f"{f}: manifest without api_version or firmware_version")
            want_archs = ["arm64", "x86_64"] if plat == "macos-universal" else ["x86_64"]
            if man.get("architectures") != want_archs:
                err(f"{f}: architectures {man.get('architectures')}, want {want_archs}")
            print(f"{f}: api {man.get('api_version')}, firmware {man.get('firmware_version')}, "
                  f"{'+'.join(man.get('architectures', []))}")
for p in platforms:
    if p not in zips:
        err(f"no striso_virtual zip for {p}")
if len({re.sub(r"-(windows-x64|macos-universal)\.zip$", "", z) for z in zips.values()}) > 1:
    err(f"the zips' versions differ: {sorted(zips.values())}")
if errors:
    sys.exit("package.sh check:\n  " + "\n  ".join(errors))
print(f"{d}: {len(files)} files, all good")
EOF
}

case "${1:-}" in
uf2) [ $# -eq 2 ] || die "usage: tools/package.sh uf2 <dist>"; uf2 "$2" ;;
modules) [ $# -eq 2 ] || die "usage: tools/package.sh modules <dist>"; modules "$2" ;;
virtual) [ $# -ge 3 ] && [ $# -le 4 ] || die "usage: tools/package.sh virtual <build dir> <dist> [<version>]"; virtual "${@:2}" ;;
sums) [ $# -eq 2 ] || die "usage: tools/package.sh sums <dist>"; sums "$2" ;;
check) [ $# -ge 2 ] || die "usage: tools/package.sh check <dist> [<platform>...]"; check "${@:2}" ;;
*) die "usage: tools/package.sh uf2|modules|virtual|sums|check ... (see the top of tools/package.sh)" ;;
esac
