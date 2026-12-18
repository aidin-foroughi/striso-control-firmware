#!/usr/bin/env bash
# Job "host": the host tests of a preset (host | host-asan) in the build image; with host also
# clang-format and clang-tidy.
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
  tools/ci_docker.sh bash -c 'tools/format.sh --check && tools/tidy.sh'
fi
