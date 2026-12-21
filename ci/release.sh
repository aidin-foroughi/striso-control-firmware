#!/usr/bin/env bash
# Job "release" (a tag v*): SHA256SUMS over dist/ (every job's files), the checks of the release's
# files (tools/package.sh check), and the GitHub release of <tag>.
# Usage: GH_TOKEN=... ci/release.sh <tag>
. "$(dirname "$0")/lib.sh"
TAG="${1:?usage: ci/release.sh <tag>}"
need gh python3 sha256sum
tools/package.sh sums dist
tools/package.sh check dist windows-x64 macos-universal
gh release create "$TAG" dist/* --repo "${GITHUB_REPOSITORY:?}" --verify-tag \
  --title "Striso firmware $TAG" --generate-notes --notes "Firmware: striso_control_*.uf2 (strisy built in), flashed with striso flash. The awva engines: striso_modules_*.zip, the board's engine packages of the same build; unzip it and install them into the slots with striso install-modules <folder> (the board tool, tools/striso; doc/install_modules.md).
The virtual board for Striso Live (loaded at run time, not shipped with the app): striso_virtual-$TAG-windows-x64.zip, striso_virtual-$TAG-macos-universal.zip (macOS 11 or later, Apple silicon and Intel); manifest.json in each gives the firmware and C API versions.
SHA256SUMS: sha256sum -c SHA256SUMS."
