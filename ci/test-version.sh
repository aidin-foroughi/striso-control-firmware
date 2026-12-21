#!/usr/bin/env bash
# Both the direct CMake build and Docker's host override must give Live a _v version.
set -euo pipefail
cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf -- "$tmp"' EXIT
git init -q "$tmp"
echo test > "$tmp/file"
git -C "$tmp" add file
git -C "$tmp" -c user.name=test -c user.email=test@example.invalid -c commit.gpgSign=false commit -qm test
export STRISO_IN_IMAGE=1 FW_DIR="$tmp"
# shellcheck source=tools/docker_env.sh
. tools/docker_env.sh

check_version() {
  local expected actual
  expected="$(git -C "$tmp" show -s --date=short --format=%ad)_$1"
  actual="$(striso_git_version)"
  if [ "$actual" != "$expected" ]; then
    echo "Docker version $actual, expected $expected" >&2
    return 1
  fi
  cmake "-DSOURCE_DIR=$FW" "-DOUT=$FW/version.h" -P cmake/StrisoVersion.cmake
  grep -Fx "#define FWVERSION \"$expected\"" "$tmp/version.h"
}

rev="$(git -C "$tmp" rev-parse --short HEAD)"
check_version "v0.0.0-g$rev"
echo modified >> "$tmp/file"
check_version "v0.0.0-g$rev-dirty"
git -C "$tmp" -c tag.gpgSign=false tag v1.2.3
check_version "v1.2.3-0-g$rev-dirty"
