#!/usr/bin/env bash
# Job "firmware": the firmware with VOICE=<voice> (all | strisy) built in the build image (guards:
# soft-float, synth stack, load address), its target renders and tests, and the UF2 named by its
# version in dist/.
# Usage: [IMAGE=<image>] ci/firmware.sh <voice>     (IMAGE: default ci/image.sh's, built if needed)
. "$(dirname "$0")/lib.sh"
VOICE="${1:?usage: ci/firmware.sh <voice>}"
export VOICE
need docker python3
IMAGE="${IMAGE:-$(ci/image.sh)}"
export IMAGE
# shellcheck disable=SC2016 # expanded in the container
tools/ci_docker.sh bash -c '
  set -e
  tools/build.sh VOICE="$VOICE"
  cmake --build --preset firmware --target target_renders
  ctest --preset firmware -j"$(nproc)"'
tools/package.sh uf2 dist
