#!/usr/bin/env bash
# Runs the jobs of .github/workflows/firmware.yml on the commit checked out here, before a push:
# the same ci/<job>.sh scripts GitHub runs, each in its own clean clone of the commit.
#   Linux jobs     in Docker on this machine (the build image of tools/build-env/Dockerfile; the
#                  lint images), each on 4 CPUs of its own (CI_DOCKER_ARGS=--cpuset-cpus=...)
#   Windows job    on this machine, when it is Windows (JOBS=4)
#   macOS job      on this machine when it is a Mac, else on the Mac named by `git config ci.mac`
#                  (an ssh host): the commit goes there with git push (to a bare repository in
#                  ~/ci-work), never as a copy of files (JOBS=4)
# Every job runs at once. The clones are in `git config ci.work` (default ~/.cache/ci-work)/
# <repo>/<job>, kept between runs (build/ and .ccache too: later builds are incremental; --fresh
# starts them again); their submodules come from their URLs, as on GitHub, so a submodule commit
# that is not pushed fails here too. Logs: <ci.work>/logs/<repo>-<commit>/. Uncommitted changes
# are not in the run (it says so).
#
# Usage: ci/local.sh [--fresh] [<job>...]
#   jobs: lint firmware-all firmware-strisy host host-asan virtual-windows virtual-macos
#         (default: all of them; the release job runs only for a tag on GitHub)
# Exit status: 0 when every job passed.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
name="$(basename "$root")"
commit="$(git rev-parse HEAD)"
fresh=0
if [ "${1:-}" = --fresh ]; then fresh=1; shift; fi
all=(lint firmware-all firmware-strisy host host-asan virtual-windows virtual-macos)
want=("$@")
[ ${#want[@]} -gt 0 ] || want=("${all[@]}")
for j in "${want[@]}"; do
  case " ${all[*]} " in *" $j "*) ;; *) echo "ci/local.sh: no job $j (jobs: ${all[*]})" >&2; exit 2 ;; esac
done
wants() { case " ${want[*]} " in *" $1 "*) return 0 ;; *) return 1 ;; esac; }

work="$(git config --get ci.work || echo "$HOME/.cache/ci-work")"
logs="$work/logs/$name-${commit:0:12}"
mkdir -p "$logs"
for j in "${want[@]}"; do rm -f "$logs/$j.status"; done
if ! git diff --quiet --ignore-submodules=dirty HEAD --; then
  echo "ci/local.sh: uncommitted changes are not in this run (it tests ${commit:0:12})" >&2
fi
case "$(uname -s)" in MINGW* | MSYS* | CYGWIN*) os=windows ;; Darwin) os=macos ;; *) os=linux ;; esac
# Windows' OpenSSH (its agent holds the keys), not Git Bash's
if [ "$os" = windows ]; then ssh_cmd=/c/Windows/System32/OpenSSH/ssh.exe; else ssh_cmd=ssh; fi
trap 'kill 0 2> /dev/null' INT TERM

# the clean clone of the commit for a job: <work>/<repo>/<job>; build/ and .ccache stay
sync_clone() { # <clone>
  local c="$1"
  [ "$fresh" = 0 ] || rm -rf "$c"
  [ -d "$c/.git" ] || git clone --quiet --no-checkout "$root" "$c"
  git -C "$c" fetch --quiet --force --tags "$root" "$commit"
  git -C "$c" checkout --quiet --force --detach "$commit"
  git -C "$c" submodule --quiet sync --recursive
  git -C "$c" submodule --quiet update --init --recursive --force
  git -C "$c" clean -ffdxq -e /build -e /.ccache
  git -C "$c" submodule --quiet foreach --recursive git clean -ffdxq
}

# job <name> <command...>: in its clone; output in <logs>/<name>.log, result and time in
# <logs>/<name>.status
job() {
  local j="$1" t0 rc=0
  shift
  wants "$j" || return 0
  t0=$(date +%s)
  echo "  $j: started ($logs/$j.log)"
  # in the background and waited for: set -e stays on in it (a `cmd || rc=$?` would turn it off)
  (cd "$work/$name/$j" 2> /dev/null || cd "$root"; "$@") > "$logs/$j.log" 2>&1 &
  wait $! || rc=$?
  echo "$rc $(($(date +%s) - t0))" > "$logs/$j.status"
  if [ "$rc" = 0 ]; then echo "  $j: passed"; else echo "  $j: FAILED (exit $rc)"; fi
}

# shellcheck disable=SC2329 # run by job
mac_job() { # the macOS job: here on a Mac, else on ci.mac over ssh
  if [ "$os" = macos ]; then
    JOBS=4 ci/virtual.sh
    return
  fi
  local mac
  mac="$(git -C "$root" config --get ci.mac)" || { echo "no Mac: set one with git config ci.mac <ssh host>" >&2; return 2; }
  "$ssh_cmd" -o BatchMode=yes "$mac" "mkdir -p ci-work && { [ -d ci-work/$name.git ] || git init --quiet --bare ci-work/$name.git; }"
  GIT_SSH_COMMAND="$ssh_cmd" git -C "$root" push --quiet --force "$mac:ci-work/$name.git" \
    "$commit:refs/heads/ci/virtual-macos" '+refs/tags/*:refs/tags/*'
  # shellcheck disable=SC2087 # expanded here on purpose (the names), the rest quoted for the Mac
  "$ssh_cmd" -o BatchMode=yes "$mac" bash -s << EOF
set -euo pipefail
export PATH="/opt/homebrew/bin:/usr/local/bin:\$PATH" JOBS=4
c="ci-work/$name/virtual-macos"
[ "$fresh" = 0 ] || rm -rf "\$c"
mkdir -p "ci-work/$name"
[ -d "\$c/.git" ] || git clone --quiet --no-checkout "ci-work/$name.git" "\$c"
cd "\$c"
git fetch --quiet --force --tags origin ci/virtual-macos
git checkout --quiet --force --detach "$commit"
git submodule --quiet sync --recursive
git submodule --quiet update --init --recursive --force
git clean -ffdxq -e /build -e /.ccache
git submodule --quiet foreach --recursive git clean -ffdxq
ci/virtual.sh
EOF
}

echo "ci/local.sh: ${commit:0:12}, clones in $work/$name"
t_start=$(date +%s)
linux=(lint firmware-all firmware-strisy host host-asan)
for j in "${linux[@]}" virtual-windows; do
  if wants "$j" && { [ "$j" != virtual-windows ] || [ "$os" = windows ]; }; then sync_clone "$work/$name/$j"; fi
done
# the build image once, before the jobs that use it start
for j in firmware-all firmware-strisy host host-asan; do
  if wants "$j"; then (cd "$work/$name/$j" && ci/image.sh > /dev/null); break; fi
done
cpu=0
for j in "${linux[@]}"; do
  if wants "$j"; then
    case "$j" in
    lint) cmd=(ci/lint.sh) ;;
    firmware-*) cmd=(ci/firmware.sh "${j#firmware-}") ;;
    *) cmd=(ci/host.sh "$j") ;;
    esac
    CI_DOCKER_ARGS="--cpuset-cpus=$cpu-$((cpu + 3))" job "$j" "${cmd[@]}" &
    cpu=$((cpu + 4))
  fi
done
if [ "$os" = windows ]; then
  job virtual-windows env JOBS=4 ci/virtual.sh &
elif wants virtual-windows; then
  echo "no Windows here: virtual-windows not run" > "$logs/virtual-windows.log"
  echo "2 0" > "$logs/virtual-windows.status"
fi
job virtual-macos mac_job &
wait

echo
printf '%-18s %-7s %s\n' job result time
failed=0
for j in "${all[@]}"; do
  wants "$j" || continue
  read -r rc secs < "$logs/$j.status" || { rc=1 secs=0; }
  if [ "$rc" = 0 ]; then r=passed; else r=FAILED; failed=1; fi
  printf '%-18s %-7s %dm%02ds\n' "$j" "$r" $((secs / 60)) $((secs % 60))
done
total=$(($(date +%s) - t_start))
echo "${commit:0:12}: $([ $failed = 0 ] && echo 'every job passed' || echo 'FAILED') in $((total / 60))m$((total % 60))s; logs in $logs"
exit "$failed"
