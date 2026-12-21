#!/usr/bin/env bash
# Job "host": the host tests of a preset (host | host-asan) in the build image; with host also
# clang-format, clang-tidy and the quick start guide's check (doc/guide/build.py --check: its tables
# against the firmware, its committed PDFs of the pages it makes now).
# Usage: [IMAGE=<image>] ci/host.sh <preset>        (IMAGE: default ci/image.sh's, built if needed)
. "$(dirname "$0")/lib.sh"
PRESET="${1:?usage: ci/host.sh <preset>}"
export PRESET
need docker
IMAGE="${IMAGE:-$(ci/image.sh)}"
export IMAGE
# shellcheck disable=SC2016 # expanded in the container
tools/ci_docker.sh bash -c 'tools/test.sh "$PRESET"'
if [ "$PRESET" = host ]; then
  # build/host's configuration names the compiler launcher, which tools/ci_docker.sh mounts
  tools/ci_docker.sh bash -c 'tools/format.sh --check && tools/tidy.sh && python3 doc/guide/build.py --check'
fi
