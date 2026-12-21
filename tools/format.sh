#!/usr/bin/env bash
# clang-format (15, in Docker) on our C++ and the fork's USB audio C code; .clang-format at the
# root (tabs) and in src/usb (ChibiOS style). Piers' files and third-party code (ChibiOS, uf2,
# doctest) are not formatted, to keep their history readable. The Rust tools (the
# workspace in tools/: striso, analysis): rustfmt with tools/rustfmt.toml.
# Usage: [FW_DIR=<checkout>] tools/format.sh [--check]   (--check: list what would change, exit 1)
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
source "$HERE/docker_env.sh"
MODE="${1:-}"
FILES='dsp/include/striso_dsp/strisy.h dsp/include/striso_dsp/ump_out.h dsp/include/striso_dsp/engines/*.h
  src/synth/synth_strisy.cpp src/synth/tuning.h src/synth/board_geometry.hpp src/synth/preset_loader.hpp src/synth/settings_keys.hpp src/synth/voice_keys.hpp src/synth/led_view.hpp
  src/drivers/key_scanner.h src/drivers/key_scanner.hpp src/drivers/key_scanner_capture.hpp src/drivers/key_scanner.cpp
  src/app/console.hpp src/app/console.cpp src/app/midi_in_parser.hpp src/app/ump_stream.hpp src/app/out_stream.hpp virtual/board/fw_console.cpp
  src/app/app.cpp virtual/board/fw_app.cpp tests/console_sim/messaging_stub.cpp tests/console_sim/modules_stub.cpp
  src/app/event_queue.hpp src/app/wire.hpp src/app/inbox.hpp src/app/messaging.hpp src/app/messaging.cpp
  src/app/control_thread.cpp src/drivers/jack_detector.hpp src/drivers/aux_jack.cpp
  src/drivers/led_presenter.hpp src/drivers/led.cpp src/drivers/motion_filter.hpp src/drivers/motion_filter.cpp
  src/drivers/scan_sequencer.hpp src/drivers/scan_thread.cpp
  src/app/config_table.hpp src/app/config_uf2.hpp src/app/config_schema.hpp src/app/config_store.cpp src/app/config_flash.cpp
  src/app/preset_store.hpp src/app/bank2_flash.h src/app/bank2_flash.cpp src/app/flash_guarded.hpp src/app/presets.cpp src/synth/synth_presets.hpp
  virtual/board/bank2_flash_host.cpp virtual/tests/test_presets.cpp virtual/tests/test_presets_loaded.cpp virtual/tests/fixtures/nsc_renamed.cpp virtual/board/module_image_host.cpp
  src/usb/usb_audio.c src/usb/usb_audio.h src/usb/usb_audio_core.h
  tools/harness/key_stream.h tools/harness/controls_file.h tools/harness/keys_ctl.cpp
  tools/target_render/render_target.cpp tools/target_render/startup.c tools/target_render/render_module.cpp tools/target_render/perf_voice.h
  src/synth/module_store.hpp src/synth/module_store.cpp src/synth/module_host.hpp src/synth/board_limits.hpp src/synth/module_loader.hpp src/synth/module_loader.cpp src/synth/module_image.cpp
  src/synth/module_fault.hpp src/synth/module_fault.cpp src/synth/module_fault_cm7.cpp tools/target_render/module_fault.cpp
  tests/fault_module/fault_module.c virtual/tests/test_module_faults.cpp
  tools/target_render/switch_block.cpp
  virtual/board/module_store_host.cpp virtual/tests/test_module_slots.cpp virtual/tests/test_packages.h
  tests/bank2/*.cpp tests/bank2/*.hpp tests/bank2/stubs/*.h
  tests/*.cpp tests/*.hpp tests/*.c tests/synth_control/*.cpp tests/messaging/*.cpp tests/aux_jack/*.cpp tests/led/*.cpp tests/motion/*.cpp tests/motion/*.hpp tests/scan_seq/*.cpp'
FILES="${FILES//$'\n'/ }"  # one line: the list goes into a bash -c command (its globs expand there)
if [ "$MODE" = --check ]; then
  in_docker bash -c "clang-format --dry-run -Werror $FILES && (cd tools && cargo fmt --all --check)"
else
  in_docker bash -c "clang-format -i $FILES && (cd tools && cargo fmt --all)"
fi
