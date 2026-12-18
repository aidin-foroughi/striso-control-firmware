#!/usr/bin/env bash
# Build and test the virtual board (striso_virtual, virtual/) natively, for this machine's OS: the
# library is loaded by programs here (Striso Live, the tests), so it is not built in Docker.
#   Windows  clang with the Visual Studio libraries, found with vswhere (Git Bash): Visual Studio's
#            own clang when it has one (C++ Clang tools), else the clang on the PATH (LLVM)
#   macOS    Xcode's clang (the command line tools)
#   Linux    clang (or CC/CXX)
# Needs cmake (3.25+), ninja and python3.
#
# Usage: [FW_DIR=<checkout>] [UNIVERSAL=1] [BUILD_DIR=<dir>] [CHIBIOS_DIR=<dir>]
#          tools/virtual.sh [build|test|all] [ctest arguments...]
#   build   configure (the host-virtual preset) and build
#   test    ctest (the goldens through the board, the protocol, the API)
#   all     both (default)
#   STRISY=1      the strisy-only image (STRISO_VIRTUAL_STRISY: every other engine a module from a
#                 package in a slot; its tests are the renders), in <build dir>-strisy
#   UNIVERSAL=1   macOS: one library for arm64 and x86_64, macOS 11 and later (std::binary_semaphore;
#                 Striso Live itself runs on 10.15),
#                 in build/host-virtual-universal; tools/ctest_arch.py runs its x86_64 slice
#   BUILD_DIR     the build directory, relative to the checkout (default build/host-virtual)
#   JOBS          builds and tests at once (default: the cores)
#   CHIBIOS_DIR   ChibiOS (its os/hal is built in) when the checkout has no third_party/ChibiOS
#                 and is no git worktree of one that has it (e.g. a `git archive` copy)
# The library: <build dir>/virtual/striso_virtual.dll | libstriso_virtual.dylib | .so
# (build/host-virtual is where Striso Live's tests look for it)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
FW="$(cd "${FW_DIR:-$HERE/..}" && pwd)"
what="${1:-all}"
[ $# -gt 0 ] && shift
jobs="${JOBS:-$( (nproc || sysctl -n hw.ncpu) 2>/dev/null || echo 4)}"

case "$(uname -s)" in
MINGW* | MSYS* | CYGWIN*)
  vswhere="/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe"
  vs="$("$vswhere" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | tr -d '\r')"
  [ -n "$vs" ] || { echo "virtual.sh: no Visual Studio with the C++ tools (vswhere)" >&2; exit 1; }
  bat="$(mktemp -d)/virtual.bat"
  # every step in the Visual Studio environment (its libraries for clang, its cmake and ninja)
  in_env() {
    {
      printf '@call "%s\\VC\\Auxiliary\\Build\\vcvars64.bat" >nul || exit /b 1\n' "$vs"
      echo "@cd /d \"$(cygpath -w "$FW")\" || exit /b 1"
      echo "@$*"
    } > "$bat"
    cmd //c "$(cygpath -w "$bat")"
  }
  ;;
*)
  in_env() { (cd "$FW" && eval "$*"); }
  ;;
esac

# ChibiOS (its HAL code is built in): CHIBIOS_DIR, the submodule, or in a git worktree without it
# the main checkout's (as tools/docker_env.sh)
cfg=()
if [ -n "${CHIBIOS_DIR:-}" ]; then
  cfg+=("-DSTRISO_CHIBIOS_DIR=$(cd "$CHIBIOS_DIR" && { pwd -W 2>/dev/null || pwd; })")
elif [ ! -f "$FW/third_party/ChibiOS/os/hal/src/hal_buffers.c" ]; then
  common="$(git -C "$FW" rev-parse --path-format=absolute --git-common-dir 2>/dev/null || true)"
  for c in "$common/../third_party/ChibiOS" "$common/../ChibiOS"; do
    if [ -n "$common" ] && [ -f "$c/os/hal/src/hal_buffers.c" ]; then
      cfg+=("-DSTRISO_CHIBIOS_DIR=$(cd "$c" && { pwd -W 2>/dev/null || pwd; })")
      break
    fi
  done
fi

# Windows: the clang Visual Studio ships, when it is installed (C++ Clang tools), not the one on
# the PATH: its C++ library (the MSVC STL) refuses a clang older than the one it comes with
# (STL1000), e.g. the runners' LLVM 20 with MSVC 14.52, which wants Clang 22
llvm="${vs:+$vs/VC/Tools/Llvm/x64/bin}"
if [ -n "$llvm" ] && [ -f "$llvm/clang.exe" ]; then
  cxx="$llvm/clang++.exe"
  [ -f "$cxx" ] || cxx="$llvm/clang.exe"
  cfg+=("-DCMAKE_C_COMPILER=$(cygpath -m "$llvm/clang.exe")" "-DCMAKE_CXX_COMPILER=$(cygpath -m "$cxx")")
fi

bdir="${BUILD_DIR:-build/host-virtual}"
if [ "${UNIVERSAL:-0}" = 1 ]; then
  [ "$(uname -s)" = Darwin ] || { echo "virtual.sh: UNIVERSAL=1 is for macOS" >&2; exit 2; }
  bdir="${BUILD_DIR:-build/host-virtual-universal}"
  cfg+=("-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64" -DCMAKE_OSX_DEPLOYMENT_TARGET=11.0)
fi
if [ "${STRISY:-0}" = 1 ]; then
  [ -n "${BUILD_DIR:-}" ] || bdir="$bdir-strisy"
  cfg+=(-DSTRISO_VIRTUAL_STRISY=ON)
else
  cfg+=(-DSTRISO_VIRTUAL_STRISY=OFF)
fi

q() { [ $# -eq 0 ] || printf '"%s" ' "$@"; }
if [ "$what" = build ] || [ "$what" = all ]; then
  log="$(mktemp)"
  in_env "cmake --preset host-virtual -B $(q "$bdir" ${cfg[@]+"${cfg[@]}"})" > "$log" 2>&1 || { cat "$log"; exit 1; }
  in_env "cmake --build $(q "$bdir") -j$jobs"
fi
if [ "$what" = test ] || [ "$what" = all ]; then
  # as the host-virtual test preset (which only knows build/host-virtual)
  in_env "ctest --test-dir $(q "$bdir") --output-on-failure --no-tests=error -j$jobs $(q "$@")"
fi
