#!/usr/bin/env bash
# Runs the jobs of .github/workflows/firmware.yml on the commit checked out here, before a push:
# the same ci/<job>.sh scripts GitHub runs, each in its own clean clone of the commit (ci/local_lib.sh:
# the run's folders, the slots, the Mac; any number of runs at once).
#   Linux jobs     in Docker on this machine (the build image of tools/build-env/Dockerfile, built
#                  by the first job that needs it; the lint images); the builds each on 4 CPUs of
#                  their own (CI_DOCKER_ARGS=--cpuset-cpus=...)
#   Windows job    on this machine, when it is Windows
#   macOS job      on this machine when it is a Mac, else on the Mac named by `git config ci.mac`
# A slot keeps build/ and .ccache (later builds are incremental). Submodules come from their URLs,
# as on GitHub, so a submodule commit that is not pushed fails here too.
#
# Usage: ci/local.sh [--fresh] [<job>...]
#   jobs: lint firmware host host-asan virtual-windows virtual-macos
#         (default: all of them; the release job runs only for a tag on GitHub)
# Exit status: 0 when every job passed.
set -euo pipefail
. "$(dirname "$0")/local_lib.sh"
all="lint firmware host host-asan virtual-windows virtual-macos"
keep="/build /.ccache"
ci_init "$all" "$all" "$@"

ci_job lint linux ci/lint.sh &
ci_job firmware linux env CI_DOCKER_ARGS=--cpuset-cpus=0-3 ci/firmware.sh &
ci_job host linux env CI_DOCKER_ARGS=--cpuset-cpus=4-7 ci/host.sh host &
ci_job host-asan linux env CI_DOCKER_ARGS=--cpuset-cpus=8-11 ci/host.sh host-asan &
ci_job virtual-windows windows ci/virtual.sh &
ci_job virtual-macos mac ci/virtual.sh &
wait
ci_summary
