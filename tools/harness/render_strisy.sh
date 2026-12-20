#!/usr/bin/env bash
# Render strisy (the firmware's C++ engine) on the host with extra compiler flags: its component
# library built with them (tools/harness/CMakeLists.txt: strisy_custom, STRISO_RENDER_FLAGS) and
# played by awva's renderer, awva_render (built and run in Docker). For renders without extra
# flags the plain renderer is simpler: build/host/<awva_render> --engine <strisy library or an awva
# engine's name> --ctl <controls file> --wav <file> (doc/engines.md).
# Usage: [FW_DIR=<checkout>] [PERF=<name>] tools/harness/render_strisy.sh <out-name> [compiler flags] [renderer options...]
#   FW_DIR: firmware checkout, relative to the current directory or absolute (default: this
#     repository; e.g. FW_DIR=../worktrees/fw-bowed from the repository root)
#   PERF: one of awva's scripted performances (default "default"; awva_render plays its controls
#     file, build/host/performances/<name>.ctl)
#   compiler flags: e.g. "-DNV=10" (one argument)
#   renderer options: --preset N|name, --nv N, --fx, --seconds S, --wav <file>: see awva_render's
#     usage (file paths as the container sees them: /out/x.wav)
# -> tools/harness/out/<out-name>.f32 (float32, 48000 Hz, mono; stereo with --fx); awva_render's log
#    names the library, the input and the peak, and warns about non-finite samples.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/../docker_env.sh"
NAME="$1"; shift
FLAGS="${1:-}"; [ $# -gt 0 ] && shift
PERF="${PERF:-default}"
mkdir -p "$HERE/out"
MOUNTS+=(-v "$(_winpath "$HERE/out"):/out")
# one build directory per set of flags, so renders with different flags can run in parallel
KEY="$(printf '%s' "$FLAGS" | (sha256sum 2>/dev/null || shasum -a 256) | cut -c1-10)"
q() { [ $# -eq 0 ] || printf "'%s' " "${@//\'/\'\\\'\'}"; }
in_docker bash -c "set -e
B=build/render-$KEY
cmake --preset host -B \$B $(q "-DSTRISO_RENDER_FLAGS=$FLAGS") > /tmp/configure.log 2>&1 || { cat /tmp/configure.log; exit 1; }
cmake --build \$B --target strisy_custom awva_programs awva_performance_files > /tmp/build.log 2>&1 || { cat /tmp/build.log; exit 1; }
\$B/cargo/release/awva_render --engine \$B/strisy_custom.so --ctl \$B/performances/$PERF.ctl --out /out/$NAME.f32 $(q "$@") > /dev/null
"
