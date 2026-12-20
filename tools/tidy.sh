#!/usr/bin/env bash
# clang-tidy (15, in Docker) with .clang-tidy on the awva_dsp headers (each compiled alone,
# tests/CMakeLists.txt: striso_dsp_headers), the SDK (sdk/: its sources, the generated engine
# libraries), the host tools, the tests and the message path (src/app/messaging.cpp,
# control_thread.cpp: built for the virtual board), using the host preset's compile_commands.json. Exit 1 on any finding.
# Then clippy on the Rust tools (the workspace in tools/: striso, analysis; every warning an error),
# when no files are named.
# Usage: [FW_DIR=<checkout>] [TIDY_JOBS=<n>] tools/tidy.sh [files...]   (default: all of the above;
#   TIDY_JOBS: clang-tidy processes at once, default the CPU count)
# Not tests/test_config_store.cpp: bugprone-unchecked-optional-access and bugprone-assert-side-effect
# hang clang-tidy 15 on it (research/STATUS.md backlog).
# Without bugprone-unchecked-optional-access everywhere (both .clang-tidy, ours and awva's): clang-tidy
# 15's dataflow analysis for it doesn't terminate on awva's sdk/tools/awva_render.cpp at awva f701fcc
# (step 9; alone it ran 1 h 50 min), as on test_config_store.cpp; every other check takes seconds
# there. Bring it back with a clang-tidy that bounds the analysis (LLVM 16 and later).
# One header filter for every file, ours and awva's: .clang-tidy's (it has awva's paths). awva's own
# 'sdk/' matched its C header nsc.h as awva/sdk/../component/include (the include directory of the
# Rust engines' contract tests, sdk/tests/contract_memory.cpp): C typedefs that modernize-use-using flags.
# Each file has a time limit (tools/clang_tidy_timeout.sh, TIDY_FILE_TIMEOUT, 900 s: awva's
# sdk/tests/contract.cpp takes about 300 s alone): a check that doesn't terminate fails the gate in
# minutes, naming the file.
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/docker_env.sh"
image_build_dir build/host
q() { [ $# -eq 0 ] || printf "'%s' " "${@//\'/\'\\\'\'}"; }
in_docker bash -c "set -e
cmake --preset host > /dev/null
cmake --build --preset host --target striso_dsp_headers > /dev/null
F=($(q "$@"))
if [ \${#F[@]} -eq 0 ]; then
  F=(\$(ls build/host/tests/generated/header_*.cpp) awva/sdk/src/*.cpp awva/sdk/tools/*.cpp awva/sdk/tests/*.cpp build/host/sdk/generated/engine_*.cpp build/host/sdk/generated/effect_fx.cpp build/host/sdk/generated/engines.cpp tools/harness/fx_test.cpp tools/harness/keys_ctl.cpp tests/test_tuning.cpp tests/test_key_scanner.cpp tests/scan_replay.cpp tests/test_event_queue.cpp tests/messaging/test_messaging_model.cpp src/app/messaging.cpp src/app/control_thread.cpp tests/test_console.cpp src/app/console.cpp tests/test_preset_loader.cpp tests/test_settings_keys.cpp tests/test_led_view.cpp tests/test_config_uf2.cpp tests/aux_jack/test_jack_detector.cpp tests/led/test_led.cpp src/drivers/led.cpp tests/motion/test_motion_filter.cpp src/drivers/motion_filter.cpp tests/scan_seq/test_scan_seq.cpp src/app/config_store.cpp tests/config_page.cpp virtual/board/fw_app.cpp)
fi
# run-clang-tidy takes each file as a pattern and checks what matches in compile_commands.json:
# a file that matches nothing would be skipped and the run would pass, so it is an error
for f in \"\${F[@]}\"; do
  grep -qF \"/\${f#./}\\\"\" build/host/compile_commands.json || { echo \"tidy.sh: \$f is not in build/host/compile_commands.json\" >&2; exit 2; }
done
HF=\$(sed -n \"s/^HeaderFilterRegex: '\\(.*\\)'\$/\\1/p\" .clang-tidy)
[ -n \"\$HF\" ] || { echo 'tidy.sh: no HeaderFilterRegex in .clang-tidy' >&2; exit 2; }
T=(-quiet -j ${TIDY_JOBS:-\$(nproc)} -p build/host -clang-tidy-binary tools/clang_tidy_timeout.sh -checks=-bugprone-unchecked-optional-access -header-filter=\"\$HF\")
run-clang-tidy \"\${T[@]}\" \"\${F[@]}\" 2>&1 | grep -v '^clang-tidy-15 \|^[0-9]* warnings\? generated\|Suppressed\|Use -header-filter\|^$\|^tools/clang_tidy_timeout.sh ' || true
run-clang-tidy \"\${T[@]}\" \"\${F[@]}\" > /dev/null 2>&1"
echo "clang-tidy: clean"
if [ $# -eq 0 ]; then
  # (its crates' home in the build: a container's user may not write the image's)
  in_docker bash -c "cd tools && CARGO_HOME=\"\$(cd .. && pwd)/build/host/cargo-home\" cargo clippy --quiet --locked --workspace --all-targets --target-dir ../build/host/striso-cli -- -D warnings"
  echo "clippy: clean"
fi
