#!/usr/bin/env bash
# Job "virtual": the virtual board (striso_virtual) built and tested natively (tools/virtual.sh):
# Windows x64, or on macOS universal (arm64 + x86_64) with the x86_64 slice's tests under Rosetta;
# then its zip in dist/ (tools/package.sh; <version>: a tag's name, else git describe).
# Usage: ci/virtual.sh [<version>]        JOBS: builds and tests at once (default: the CPU count)
. "$(dirname "$0")/lib.sh"
export JOBS="$jobs"
case "$(uname -s)" in
MINGW* | MSYS* | CYGWIN*)
  need cmake python cygpath cargo
  [ -x "/c/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" ] ||
    { echo "ci: no vswhere: Visual Studio with the C++ tools is needed" >&2; exit 127; }
  build=build/host-virtual
  ;;
Darwin)
  need cmake ninja python3 clang lipo otool cargo
  arch -x86_64 /usr/bin/true 2> /dev/null ||
    { echo "ci: Rosetta is not installed (softwareupdate --install-rosetta --agree-to-license)" >&2; exit 127; }
  export UNIVERSAL=1
  build=build/host-virtual-universal
  ;;
*) echo "ci/virtual.sh: for Windows or macOS" >&2; exit 2 ;;
esac
ci/test-version.sh
tools/virtual.sh all
if [ -n "${CCACHE:-}" ]; then "$CCACHE" --show-stats; fi
if [ "$(uname -s)" = Darwin ]; then python3 tools/ctest_arch.py -j "$jobs" "$build" arch -x86_64; fi
tools/package.sh virtual "$build" dist ${1:+"$1"}
