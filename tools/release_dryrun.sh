#!/usr/bin/env bash
# A release dry run on this PC: builds what CI publishes for a tag v* (.github/workflows/firmware.yml),
# with the same scripts and tests, into dist/ (or DIST), the parts a Windows PC makes:
#   striso_control_<fw version>.uf2        the firmware (strisy built in)
#   striso_modules_<fw version>.zip        the board's engine packages (striso install-modules)
#   striso_virtual-<version>-windows-x64.zip
#   SHA256SUMS
# (CI adds striso_virtual-<version>-macos-universal.zip, from UNIVERSAL=1 tools/virtual.sh and
# tools/package.sh virtual on macOS.) Every file is checked at the end (tools/package.sh check).
# Nothing is pushed, tagged or uploaded.
#
# Usage: [DIST=<dir>] tools/release_dryrun.sh [--no-tests]
#   --no-tests  build and package only (CI runs the firmware's ctest, QEMU target renders
#               included, and the virtual board's tests before it publishes)
# Needs Docker (the firmware) and what tools/virtual.sh needs (the virtual board, natively).
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/docker_env.sh"
tests=1
case "${1:-}" in
"") ;;
--no-tests) tests=0 ;;
*) echo "usage: tools/release_dryrun.sh [--no-tests]" >&2; exit 2 ;;
esac
FWDIR="$(cd "$HERE/.." && pwd)"
dist="${DIST:-$FWDIR/dist}"
rm -rf "$dist"
mkdir -p "$dist"
start=$SECONDS
step() { printf '\n== %s (%d s)\n' "$*" $((SECONDS - start)); }

# Every tracked script (a file starting with #!) executable in git: CI checks out the modes git
# records, and a Windows checkout (core.filemode=false) neither shows nor records a lost +x.
step "scripts executable in git"
listing="$(mktemp)"
git -C "$FWDIR" ls-files -s -z > "$listing" || { echo "git ls-files failed" >&2; exit 1; }
noexec=()
while IFS= read -r -d '' entry; do
  mode="${entry%% *}" path="${entry#*$'\t'}"
  [ "$mode" = 100644 ] || continue
  [ "$(head -c 2 "$FWDIR/$path" 2>/dev/null | tr -d '\0')" = '#!' ] && noexec+=("$path")
done < "$listing"
rm -f "$listing"
if [ ${#noexec[@]} -gt 0 ]; then
  printf '  not executable in git (mode 100644): %s\n' "${noexec[@]}" >&2
  echo "  fix: git update-index --chmod=+x <file>, then commit" >&2
  exit 1
fi
echo "  every script with a #! is mode 100755"

# Every CI checkout that builds (it takes the submodules) has the whole history: the version string
# is git describe --tags, and a shallow checkout (actions/checkout's default, fetch-depth 1) has no
# tags, so the board's version loses its _v<tag> and the protocol test fails. A local clone always
# has the history, so only the workflow file can show this.
step "CI checkouts that build fetch the history"
shallow="$(awk '
  function check() { if (open && subm && !deep) printf "  %s line %d: submodules without fetch-depth: 0\n", FILENAME, at }
  /uses: actions\/checkout/ { check(); open = 1; subm = 0; deep = 0; at = FNR; next }
  open && (/^ *- / || /^  [A-Za-z0-9_-]+:[ ]*$/) { check(); open = 0 }
  open && /^ *submodules:/ { subm = 1 }
  open && /^ *fetch-depth:[ ]*0([ ]|$)/ { deep = 1 }
  END { check() }' "$FWDIR/.github/workflows/firmware.yml")"
if [ -n "$shallow" ]; then
  echo "$shallow" >&2
  echo "  fix: fetch-depth: 0 on those actions/checkout steps" >&2
  exit 1
fi
echo "  every checkout with submodules has fetch-depth: 0"

step "firmware"
"$HERE/build.sh"
if [ "$tests" = 1 ]; then
  # shellcheck disable=SC2016 # expanded in the container
  in_docker bash -c 'cmake --build --preset firmware --target target_renders && ctest --preset firmware -j"$(nproc)"'
else
  in_docker cmake --build --preset firmware --target target_modules
fi
"$HERE/package.sh" uf2 "$dist"
"$HERE/package.sh" modules "$dist"

step "virtual board"
if [ "$tests" = 1 ]; then "$HERE/virtual.sh" all; else "$HERE/virtual.sh" build; fi
"$HERE/package.sh" virtual "$FWDIR/build/host-virtual" "$dist"

step "SHA256SUMS and checks"
"$HERE/package.sh" sums "$dist"
"$HERE/package.sh" check "$dist" windows-x64
step "done: $dist"
ls -l "$dist"
