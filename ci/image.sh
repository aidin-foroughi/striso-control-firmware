#!/usr/bin/env bash
# Job "image": the build image (tools/build-env/Dockerfile), tagged striso-fw:<the Dockerfile's
# sha256, 12 digits> as tools/docker_env.sh tags it; built when Docker has no image of that tag.
# Usage: ci/image.sh --tag            prints the tag
#        ci/image.sh [--save <tar>]   builds it (if needed), and saves it to <tar> (CI's cache)
. "$(dirname "$0")/lib.sh"
need sha256sum
tag="striso-fw:$(sha256sum < tools/build-env/Dockerfile | cut -c1-12)"
if [ "${1:-}" = --tag ]; then echo "$tag"; exit 0; fi
need docker
docker image inspect "$tag" > /dev/null 2>&1 || docker build -t "$tag" tools/build-env
if [ "${1:-}" = --save ]; then docker save -o "${2:?--save <tar>}" "$tag"; fi
echo "$tag"
