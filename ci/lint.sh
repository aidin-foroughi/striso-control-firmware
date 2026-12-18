#!/usr/bin/env bash
# Job "lint": actionlint (with shellcheck on every run step) on the workflows, shellcheck on tools/
# and ci/, both in pinned images.
# Usage: ci/lint.sh
. "$(dirname "$0")/lib.sh"
need docker
here="$(pwd -W 2> /dev/null || pwd)"
MSYS_NO_PATHCONV=1 docker run --rm -v "$here:/repo" -w /repo \
  rhysd/actionlint:1.7.12@sha256:b1934ee5f1c509618f2508e6eb47ee0d3520686341fec936f3b79331f9315667 -color
find tools ci -name '*.sh' -print0 | MSYS_NO_PATHCONV=1 xargs -0 docker run --rm -v "$here:/mnt" -w /mnt \
  koalaman/shellcheck:v0.11.0@sha256:61862eba1fcf09a484ebcc6feea46f1782532571a34ed51fedf90dd25f925a8d \
  -x -P SCRIPTDIR
# every script but a sourced one (# shellcheck shell=...) executable in git: a Windows checkout
# does not show the mode, so a new script lands as 100644 and fails on Linux and macOS
need git
bad="$(git ls-files -s -- 'ci/*.sh' 'tools/*.sh' | awk '$1 != "100755" {print $4}' |
  while read -r f; do grep -q '^# shellcheck shell=' "$f" || echo "$f"; done)"
[ -z "$bad" ] || { echo "ci: not executable in git (git update-index --chmod=+x): ${bad//$'\n'/ }" >&2; exit 1; }
