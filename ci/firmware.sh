#!/usr/bin/env bash
# Job "firmware": the firmware (strisy built in, every awva engine a module) built in the build
# image (guards: soft-float, synth stack, load address), its target renders and tests (the modules
# on QEMU too), and the UF2 and the board's engine packages (a zip) named by its version in dist/.
# Usage: [IMAGE=<image>] ci/firmware.sh     (IMAGE: default ci/image.sh's, built if needed)
. "$(dirname "$0")/lib.sh"
need docker python3
IMAGE="${IMAGE:-$(ci/image.sh)}"
export IMAGE
# shellcheck disable=SC2016 # expanded in the container
tools/ci_docker.sh bash -c '
  set -e
  tools/build.sh
  cmake --build --preset firmware --target target_renders
  ctest --preset firmware -j"$(nproc)"'
tools/package.sh uf2 dist
tools/package.sh modules dist
# Exercise the release checker on every firmware build. The board CLI built by striso_check_uf2
# also reads each extracted ARM package in install order without opening a board.
# shellcheck disable=SC2016 # expanded in the container
tools/ci_docker.sh bash -c '
  set -eu
  d="$(mktemp -d)"
  cp dist/*.uf2 dist/striso_modules_*.zip "$d/"
  tools/package.sh sums "$d"
  tools/package.sh check "$d"
  python3 -m zipfile -e "$d"/striso_modules_*.zip "$d"
  build/firmware/striso-cli/debug/striso install-modules "$d"/striso_modules_*/ --dry-run'
