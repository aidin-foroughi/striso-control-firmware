#!/usr/bin/env bash
# Runs the jobs of .github/workflows/firmware.yml on the commit checked out here, before a push:
# the same ci/<job>.sh scripts GitHub runs, each in its own clean clone of the commit (ci/local_lib.sh:
# the run's folders, the slots, the Mac, the machine's queue; any number of runs at once).
#   Linux jobs     in Docker on this machine (the build image of tools/build-env/Dockerfile, built
#                  by the first job that needs it; the lint images); the builds each on their
#                  lane's 4 CPUs (CI_DOCKER_ARGS=--cpuset-cpus=...)
#   Windows job    on this machine, when it is Windows
#   macOS job      on this machine when it is a Mac, else on the Mac named by `git config ci.mac`
# A slot keeps build/ and .ccache (later builds are incremental). Submodules come from their URLs,
# as on GitHub, so a submodule commit that is not pushed fails here too.
#
# Usage: ci/local.sh [--fresh] [--affected [<base>] | <job>...]
#   jobs: lint firmware host host-asan virtual-windows virtual-macos
#         (default: all of them; the release job runs only for a tag on GitHub)
#   --affected: the jobs whose inputs the commit changes since <base> (default: main's upstream),
#         for iterating; a full run before a push
# Exit status: 0 when every job passed.
set -euo pipefail
. "$(dirname "$0")/local_lib.sh"
all="lint firmware host host-asan virtual-windows virtual-macos"
keep="/build /.ccache"
light="lint"
# shellcheck disable=SC2329 # run by ci_affected
ci_changed() { # <job> <base>: the commit changes what the job builds, checks or runs since <base>
  local rest=(. ':!doc' ':!*.md' ':!ci' ':!.github') shared=(ci/lib.sh ci/common.sh)
  case "$1" in
  lint) ci_diff "$2" . ;; # (every file's mode and line endings)
  firmware) ci_diff "$2" "${rest[@]}" ':!virtual' || ci_diff "$2" ci/firmware.sh ci/image.sh "${shared[@]}" ;;
  host*) ci_diff "$2" "${rest[@]}" || ci_diff "$2" ci/host.sh ci/image.sh "${shared[@]}" ;;
  virtual-*) ci_diff "$2" "${rest[@]}" ':!tools/build-env' || ci_diff "$2" ci/virtual.sh "${shared[@]}" ;;
  esac
}
ci_init "$all" "$all" "$@"

# shellcheck disable=SC2329 # run by ci_job
in_lane() { CI_DOCKER_ARGS="--cpuset-cpus=$CI_CPUS" "$@"; } # <command...>: its docker runs on the lane's CPUs
ci_job lint linux ci/lint.sh &
ci_job firmware linux in_lane ci/firmware.sh &
ci_job host linux in_lane ci/host.sh host &
ci_job host-asan linux in_lane ci/host.sh host-asan &
ci_job virtual-windows windows ci/virtual.sh &
ci_job virtual-macos mac ci/virtual.sh &
wait
ci_summary
