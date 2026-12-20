#!/usr/bin/env bash
# Job "lint": actionlint (with shellcheck on every run step) on the workflows, shellcheck on tools/
# and ci/, both in pinned images; the scripts' modes and the CRLF files' line endings in git; the
# ci/ files shared with the other repositories, ioquay's at ci/common.pin (common_check).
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
common_check
bad="$(git ls-files -s -- 'ci/*.sh' 'tools/*.sh' | awk '$1 != "100755" {print $4}' |
  while read -r f; do grep -q '^# shellcheck shell=' "$f" || echo "$f"; done)"
[ -z "$bad" ] || { echo "ci: not executable in git (git update-index --chmod=+x): ${bad//$'\n'/ }" >&2; exit 1; }
# the files .gitattributes keeps as committed with CRLF (its -text list): each CRLF in the
# repository, and no other text file is (-text keeps what an edit writes: a tool that saves one
# with LF line endings would commit that)
eol="$(git ls-files --eol)"
listed="$(awk '!/^#/ && $2 == "-text" {print $1}' .gitattributes | tr '\n' ' ')"
bad=""
for f in $listed; do
  [ "$(printf '%s\n' "$eol" | awk -F '\t' -v f="$f" '$2 == f {print substr($1, 1, 6)}')" = i/crlf ] || bad="$bad $f"
done
for f in $(printf '%s\n' "$eol" | awk -F '\t' '$1 ~ /^i\/crlf / {print $2}'); do
  case " $listed " in *" $f "*) ;; *) git check-attr binary -- "$f" | grep -q ': set$' || bad="$bad $f" ;; esac
done
[ -z "$bad" ] || { echo "ci: line endings: not CRLF in the repository, or CRLF but not in .gitattributes' -text list:$bad" >&2; exit 1; }
