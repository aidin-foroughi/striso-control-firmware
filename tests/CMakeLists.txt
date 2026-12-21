# Host tests (ctest --preset host, or host-asan under ASan + UBSan).
#
#   unit.*      doctest cases (striso_tests): the tuning math of the StcN command (every key's
#               pitch matches its name), the config record format
#               and its schema (config_store.cpp, config_schema.hpp), the DSP headers compiling on
#               their own. The engines' and the
#               effects' contract suites (parameters, fuzz, ...) are the SDK's: contract.<name>.*
#   usb_audio_core   tools/usbaudio/test_core.c: the USB audio ring and clock servo simulation
#   striso_cli  the board tool (tools/striso, Rust): virtual/tests/CMakeLists.txt runs its tests,
#               against the virtual board too
#   analysis    the harness's measurements (tools/analysis, Rust; virtual/tests/CMakeLists.txt):
#               their output against the numpy scripts' they replaced
#   config_page     the board's information page (CONFIG.HTM): three non-empty parts, no script
#   render.<voice>[.p<preset>].<performance>   every engine and preset renders the default
#               performance and the key streams (tools/harness/keys), each as a controls file, through
#               awva's renderer (awva_render: strisy as its component library, an awva engine by name):
#               finite, peak <= 2 (the output's scale), and the golden checksum (tests/golden/renders.txt)
#               so any change of the DSP's output is caught. After an intended change: tools/update_goldens.sh

include("${PROJECT_SOURCE_DIR}/third_party/doctest/cmake/doctest.cmake")

# --- the board's MIDI 2.0 output edge (ump_out.h), the built-in engine's declared defaults ------------
# named sdk.* as when it was in awva's sdk/
add_executable(striso_board_sdk_tests main.cpp test_ump_out.cpp test_builtin_defaults.cpp)
target_include_directories(striso_board_sdk_tests PRIVATE "${PROJECT_SOURCE_DIR}/third_party/doctest" ${STRISO_DSP_INCLUDE_DIRS})
target_link_libraries(striso_board_sdk_tests PRIVATE awva::dsp awva_host_options)
doctest_discover_tests(striso_board_sdk_tests TEST_PREFIX "sdk." PROPERTIES LABELS unit)

# --- doctest unit tests ----------------------------------------------------------------------------
find_package(Threads REQUIRED)
add_executable(striso_tests
  main.cpp
  test_config_store.cpp
  test_preset_loader.cpp
  test_settings_keys.cpp
  test_voice_keys.cpp
  test_config_uf2.cpp
  test_led_view.cpp
  test_ump_stream.cpp
  test_tuning.cpp
  test_key_calibration.cpp
  test_event_queue.cpp
  test_preset_store.cpp
  config_defaults.c
  config_page.cpp
  "${PROJECT_SOURCE_DIR}/src/app/config_store.cpp"
  "${PROJECT_SOURCE_DIR}/src/drivers/key_calibration.c")
target_include_directories(striso_tests PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${AWVA_HARNESS_DIR}"
  "${PROJECT_SOURCE_DIR}/tools/harness"
  "${PROJECT_SOURCE_DIR}/src/app"
  "${PROJECT_SOURCE_DIR}/src/drivers"
  "${PROJECT_SOURCE_DIR}/src/synth")
target_compile_definitions(striso_tests PRIVATE "STRISO_KEYS_DIR=\"${STRISO_KEYS_DIR}\""
  "STRISO_GOLDEN_DIR=\"${PROJECT_SOURCE_DIR}/tests/golden\"")
target_link_libraries(striso_tests PRIVATE awva::dsp awva_host_options Threads::Threads)
# the DSP as the renderers build it (reproducible float results)
target_compile_options(striso_tests PRIVATE -O2 -ffp-contract=off)
doctest_discover_tests(striso_tests TEST_PREFIX "unit." PROPERTIES LABELS unit)

# every DSP header compiles on its own (voice_wind_tune.h is a fragment of voice_wind.h)
set(_dsp_headers "")
foreach(d IN LISTS STRISO_DSP_INCLUDE_DIRS) # the firmware's and the engines repo's
  file(GLOB _h RELATIVE "${d}" "${d}/awva/*.h" "${d}/awva/engines/*.h" "${d}/awva/effects/*.h")
  list(APPEND _dsp_headers ${_h})
endforeach()
list(REMOVE_ITEM _dsp_headers awva/voice_wind_tune.h)
set(_hdr_srcs "")
foreach(h IN LISTS _dsp_headers)
  string(MAKE_C_IDENTIFIER "${h}" id)
  set(src "${CMAKE_CURRENT_BINARY_DIR}/generated/header_${id}.cpp")
  file(CONFIGURE OUTPUT "${src}" CONTENT "#include \"${h}\"\n")
  list(APPEND _hdr_srcs "${src}")
endforeach()
add_library(striso_dsp_headers OBJECT ${_hdr_srcs})
target_link_libraries(striso_dsp_headers PRIVATE awva::dsp awva_host_options)
target_compile_options(striso_dsp_headers PRIVATE -Wno-unused-function -Wno-unused-variable)

# --- the key scanner (src/drivers/key_scanner*.hpp) ----------------------------------------------
# scanner.*: the KeyScanner against the original key processing (tests/ref, compiled with -fwrapv:
# the board's int32 products wrap), the raw recording format and its replay
add_executable(test_key_scanner main.cpp test_key_scanner.cpp test_scan_link.cpp ref/button_read_ref.c)
target_include_directories(test_key_scanner PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/drivers"
  "${CMAKE_CURRENT_SOURCE_DIR}/ref")
target_link_libraries(test_key_scanner PRIVATE awva_host_options)
target_compile_options(test_key_scanner PRIVATE -O2 -ffp-contract=off)
set_source_files_properties(ref/button_read_ref.c PROPERTIES COMPILE_OPTIONS "-fwrapv")
doctest_discover_tests(test_key_scanner TEST_PREFIX "scanner." PROPERTIES LABELS unit)

# --- the board's bank-2 flash driver (src/app/bank2_flash.cpp) ------------------------------------
# bank2.*: the driver against a model of the H743's flash controller (tests/bank2/flash_model.hpp):
# every register access and flash write checked as RM0433 has them, the erase's time the board's,
# the controller's refusals; bank2_off.*: built without STRISO_BANK2_WRITES, nothing written.
# Linux only: the model maps the flash at its address (0x08100000).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(_v IN ITEMS "test_bank2_flash;1;bank2." "test_bank2_flash_off;0;bank2_off.")
    list(GET _v 0 _exe)
    list(GET _v 1 _writes)
    list(GET _v 2 _prefix)
    add_executable(${_exe} main.cpp bank2/test_bank2_flash.cpp bank2/flash_model.cpp "${PROJECT_SOURCE_DIR}/src/app/bank2_flash.cpp")
    target_include_directories(${_exe} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/bank2/stubs"
      "${CMAKE_CURRENT_SOURCE_DIR}/bank2"
      "${PROJECT_SOURCE_DIR}/src/app"
      "${PROJECT_SOURCE_DIR}/third_party/doctest")
    target_compile_definitions(${_exe} PRIVATE STRISO_BANK2_WRITES=${_writes})
    target_link_libraries(${_exe} PRIVATE awva_host_options)
    doctest_discover_tests(${_exe} TEST_PREFIX "${_prefix}" PROPERTIES LABELS unit)
  endforeach()
endif()

# --- the engine-module slots' erase and inspection (src/synth/module_store.cpp) ------------------
# modules.*: on a simulated flash of three slots to an erase unit, with refused and failing erases,
# failing programs and unreadable words: what is retired, what stays whole, what a slot lists as
add_executable(test_module_store main.cpp test_module_store.cpp "${PROJECT_SOURCE_DIR}/src/synth/module_store.cpp")
target_include_directories(test_module_store PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/synth"
  "${AWVA_DIR}/component/include")
target_link_libraries(test_module_store PRIVATE awva_host_options)
doctest_discover_tests(test_module_store TEST_PREFIX "modules." PROPERTIES LABELS unit)

# --- the USB console's grammar and USB MIDI in (src/app/console.hpp, midi_in_parser.hpp) --------
# console.*: the command table, the parser against a reference on random streams (the fuzz), the
# MIDI event checks; the board's handlers end to end: console_sim, console_fuzz below
add_executable(test_console main.cpp test_console.cpp)
target_include_directories(test_console PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/app")
target_link_libraries(test_console PRIVATE awva_host_options)
target_compile_options(test_console PRIVATE -O2)
doctest_discover_tests(test_console TEST_PREFIX "console." PROPERTIES LABELS unit)

# scanseq.*: the key scan's sequence (src/drivers/scan_thread.cpp over scan_sequencer.hpp) against
# the old button_read.c (tests/ref/scan_seq_ref.c), call for call on a stand-in HAL (tests/scan_seq/stubs)
add_executable(test_scan_seq main.cpp scan_seq/test_scan_seq.cpp ref/scan_seq_ref.c "${PROJECT_SOURCE_DIR}/src/drivers/scan_pins.c")
target_include_directories(test_scan_seq PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/scan_seq/stubs"
  "${CMAKE_CURRENT_SOURCE_DIR}/ref"
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(test_scan_seq PRIVATE awva_host_options)
target_compile_options(test_scan_seq PRIVATE -O1 $<$<COMPILE_LANGUAGE:C>:-Wno-unused-parameter>)
doctest_discover_tests(test_scan_seq TEST_PREFIX "scanseq." PROPERTIES LABELS unit)

# scan_replay: the board's raw recordings (tests/scan/<name>.ksr, with the StcS stream recorded in
# the same session, <name>.csv: striso record-raw) replay to exactly the board's messages
add_executable(scan_replay scan_replay.cpp)
target_include_directories(scan_replay PRIVATE "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(scan_replay PRIVATE awva_host_options)
target_compile_options(scan_replay PRIVATE -O2 -ffp-contract=off)
file(GLOB _scan_recordings CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/scan/*.ksr")
list(SORT _scan_recordings)
if(NOT _scan_recordings)
  message(FATAL_ERROR "no raw recordings in ${CMAKE_CURRENT_SOURCE_DIR}/scan (scan_replay would test nothing)")
endif()
foreach(r IN LISTS _scan_recordings)
  get_filename_component(rn "${r}" NAME_WE)
  get_filename_component(rd "${r}" DIRECTORY)
  set(_stream "")
  if(EXISTS "${rd}/${rn}.csv")
    set(_stream "${rd}/${rn}.csv")
  endif()
  add_test(NAME scan_replay.${rn} COMMAND scan_replay "${r}" ${_stream})
  set_tests_properties(scan_replay.${rn} PROPERTIES LABELS unit)
endforeach()

# --- USB audio core (C) -------------------------------------------------------------------------------
add_executable(test_usb_audio_core "${PROJECT_SOURCE_DIR}/tools/usbaudio/test_core.c")
target_include_directories(test_usb_audio_core PRIVATE "${PROJECT_SOURCE_DIR}/src/usb")
target_compile_options(test_usb_audio_core PRIVATE -O2 -Werror)
target_link_libraries(test_usb_audio_core PRIVATE m awva_host_options)
add_test(NAME usb_audio_core COMMAND test_usb_audio_core)
set_tests_properties(usb_audio_core PROPERTIES LABELS unit)
# usb_audio_wrap: the ring across the wrap of its free-running 32-bit frame counters (24.85 h)
add_executable(test_ua_wrap test_ua_wrap.c)
target_include_directories(test_ua_wrap PRIVATE "${PROJECT_SOURCE_DIR}/src/usb")
target_compile_options(test_ua_wrap PRIVATE -O2 -Werror)
target_link_libraries(test_ua_wrap PRIVATE awva_host_options)
add_test(NAME usb_audio_wrap COMMAND test_ua_wrap)
set_tests_properties(usb_audio_wrap PROPERTIES LABELS unit)

# --- drivers and USB (C) ------------------------------------------------------------------------------
# usb_obq_discard: the console's 'V' drops the bulk console's pending output while an IN transfer
# may be reading it (src/usb/obq_discard.h, D1), against ChibiOS' own hal_buffers.c
if(EXISTS "${STRISO_CHIBIOS_DIR}/os/hal/src/hal_buffers.c")
  add_executable(test_obq_discard usb_queue/test_obq_discard.c "${STRISO_CHIBIOS_DIR}/os/hal/src/hal_buffers.c")
  target_include_directories(test_obq_discard PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/usb_queue/stubs"
    "${STRISO_CHIBIOS_DIR}/os/hal/include"
    "${PROJECT_SOURCE_DIR}/src/usb")
  target_link_libraries(test_obq_discard PRIVATE awva_host_options)
  target_compile_options(test_obq_discard PRIVATE -O1 -Wno-unused-parameter)
  add_test(NAME usb_obq_discard COMMAND test_obq_discard)
  set_tests_properties(usb_obq_discard PROPERTIES LABELS unit)
  # console_sim: the USB console and USB MIDI in end to end (R1, R3-R10, B14): the real console.cpp,
  # bulk_usb.c, midi_usb.c, config_store.cpp and ChibiOS hal_buffers.c/chprintf.c against a fake USB
  # controller and a host that parses like Striso Live. chprintf.c gets a larger digit buffer:
  # on the 64-bit host "%lx" of a uint32_t reads 64 bits (on the board long is 32 bits).
  # console_fuzz: the same code under random hosts (console_sim/fuzz_console_sim.c).
  set(_streams "${STRISO_CHIBIOS_DIR}/os/hal/lib/streams")
  file(READ "${_streams}/chprintf.c" _chprintf)
  string(REPLACE "#define MAX_FILLER 11" "#define MAX_FILLER 23" _chprintf "${_chprintf}")
  file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/chprintf_lp64.c" CONTENT "${_chprintf}" @ONLY)
  foreach(_t IN ITEMS "test_console_sim;console_sim/test_console_sim.c;console_sim"
                      "test_console_fuzz;console_sim/fuzz_console_sim.c;console_fuzz")
    list(GET _t 0 _exe)
    list(GET _t 1 _main)
    list(GET _t 2 _name)
    add_executable(${_exe}
      ${_main} console_sim/sim.c console_sim/messaging_stub.cpp console_sim/modules_stub.cpp config_defaults.c config_page.cpp
      "${PROJECT_SOURCE_DIR}/src/app/console.cpp"
      "${PROJECT_SOURCE_DIR}/src/synth/module_store.cpp"
      "${PROJECT_SOURCE_DIR}/src/usb/bulk_usb.c"
      "${PROJECT_SOURCE_DIR}/src/usb/midi_usb.c"
      "${PROJECT_SOURCE_DIR}/src/app/config_store.cpp"
      "${STRISO_CHIBIOS_DIR}/os/hal/src/hal_buffers.c"
      "${CMAKE_CURRENT_BINARY_DIR}/generated/chprintf_lp64.c"
      "${_streams}/memstreams.c")
    target_include_directories(${_exe} PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/console_sim/stubs"
      "${CMAKE_CURRENT_SOURCE_DIR}/console_sim"
      "${PROJECT_SOURCE_DIR}/src/app"
      "${PROJECT_SOURCE_DIR}/src/usb"
      "${PROJECT_SOURCE_DIR}/src/synth"
      "${PROJECT_SOURCE_DIR}/src/drivers"
      "${AWVA_DIR}/component/include"
      "${STRISO_CHIBIOS_DIR}/os/hal/include"
      "${_streams}")
    target_link_libraries(${_exe} PRIVATE awva_host_options)
    target_compile_options(${_exe} PRIVATE -O1 -Wno-unused-parameter -Wno-unused-function
      -Wno-sign-compare -Wno-missing-field-initializers -Wno-format -Wno-unused-but-set-variable
      -fno-strict-aliasing $<$<BOOL:${STRISO_SANITIZE}>:-fno-sanitize=alignment>)
    add_test(NAME ${_name} COMMAND ${_exe})
    set_tests_properties(${_name} PROPERTIES LABELS unit)
  endforeach()
else()
  message(WARNING "ChibiOS not found (git submodule update --init): tests usb_obq_discard, console_sim, console_fuzz skipped")
endif()

# console_stream_goldens: the console simulation's host parser (console_sim/host_parser.h) against
# the stream's one truth, console_sim/stream_goldens.txt, which striso-proto's StreamParser reads too
# (tools/striso/tests/stream_goldens.rs, in striso_cli)
add_executable(test_stream_goldens console_sim/test_stream_goldens.c)
target_include_directories(test_stream_goldens PRIVATE "${PROJECT_SOURCE_DIR}/src/app") # (striso.h)
target_link_libraries(test_stream_goldens PRIVATE awva_host_options)
add_test(NAME console_stream_goldens COMMAND test_stream_goldens "${CMAKE_CURRENT_SOURCE_DIR}/console_sim/stream_goldens.txt")
set_tests_properties(console_stream_goldens PROPERTIES LABELS unit)

# jack.*: the aux jack (src/drivers/aux_jack.cpp, its JackDetector) against the old aux_jack.c
# (tests/ref/aux_jack_ref.c), call for call on a stand-in HAL (tests/aux_jack/stubs): an electrical
# model of the jack (D3, D9), every mode's transitions, the autodetect thresholds, random runs
add_executable(test_jack_detector main.cpp aux_jack/test_jack_detector.cpp aux_jack/ref_wrap.c)
target_include_directories(test_jack_detector PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/aux_jack/stubs"
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(test_jack_detector PRIVATE awva_host_options)
target_compile_options(test_jack_detector PRIVATE -O1 -Wno-unused-parameter -Wno-unused-variable -Wno-switch)
doctest_discover_tests(test_jack_detector TEST_PREFIX "jack." PROPERTIES LABELS unit)

# led.*: the LEDs (src/drivers/led.cpp over its presenter) against the old led.c (tests/ref/led_ref.c),
# call for call on a stand-in HAL (tests/led/stubs): every gamma input, up/down state and dial
# angle, blinks around their end and the time's wrap, random calls
add_executable(test_led main.cpp led/test_led.cpp led/ref_wrap.c "${PROJECT_SOURCE_DIR}/src/drivers/led.cpp")
target_include_directories(test_led PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/led/stubs"
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(test_led PRIVATE awva_host_options)
doctest_discover_tests(test_led TEST_PREFIX "led." PROPERTIES LABELS unit)

# motion.*: the MotionFilter (src/drivers/motion_filter.hpp) against the old motion math
# (tests/ref/motion_ref.c), bit for bit (on the board's CPU too: tools/target_render, target.motion)
add_executable(test_motion_filter main.cpp motion/test_motion_filter.cpp ref/motion_ref.c)
target_include_directories(test_motion_filter PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/motion"
  "${CMAKE_CURRENT_SOURCE_DIR}/ref"
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(test_motion_filter PRIVATE awva_host_options m)
doctest_discover_tests(test_motion_filter TEST_PREFIX "motion." PROPERTIES LABELS unit)

# messaging_model[_small], messaging_threads: src/app/inbox.hpp (the control thread's event queue)
# never loses, corrupts or reorders an accepted event, never misses a wakeup, refuses only from a
# full lane and counts it (R2, B7): exhaustively on a small inbox, under key traffic on the board's,
# and on real threads
add_executable(test_messaging_model messaging/test_messaging_model.cpp)
target_include_directories(test_messaging_model PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/messaging/stubs"
  "${PROJECT_SOURCE_DIR}/src/app")
target_link_libraries(test_messaging_model PRIVATE awva_host_options Threads::Threads)
target_compile_options(test_messaging_model PRIVATE -O2)
foreach(_m IN ITEMS "messaging_model_small;small" "messaging_model;board" "messaging_threads;threads")
  list(GET _m 0 _name)
  list(GET _m 1 _part)
  add_test(NAME ${_name} COMMAND test_messaging_model ${_part})
  set_tests_properties(${_name} PROPERTIES LABELS unit)
endforeach()

# codec_linein: the codec's line-in writes (src/drivers/codec_aic3x_linein.h) open and close the
# analog path LINE2 -> ADC PGA -> line out, in a model of the TLV320AIC3104 registers (D4)
add_executable(test_codec_linein test_codec_linein.c)
target_include_directories(test_codec_linein PRIVATE "${PROJECT_SOURCE_DIR}/src/drivers")
target_link_libraries(test_codec_linein PRIVATE awva_host_options)
add_test(NAME codec_linein COMMAND test_codec_linein)
set_tests_properties(codec_linein PROPERTIES LABELS unit)

# --- the board's information page ----------------------------------------------------------------
# the board's information page (CONFIG.HTM in the bootloader's drive): three non-empty parts, no script
add_test(NAME config_page COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_config_page.py")
set_tests_properties(config_page PROPERTIES LABELS unit)

# tools/stackcheck.py (the build's thread stack check) on small hand-written disassemblies
add_test(NAME stackcheck COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_stackcheck.py")
set_tests_properties(stackcheck PROPERTIES LABELS unit)

# button_read.c source checks (the ADC interrupt can't run on the PC): S12 cache invalidate size
add_test(NAME button_read_src COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_button_read_src.py")
set_tests_properties(button_read_src PROPERTIES LABELS unit)

# striso.h: no two ids of a group share a number (B16)
add_test(NAME striso_h COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_striso_h.py")
set_tests_properties(striso_h PROPERTIES LABELS unit)
# doctest names: none contains a ';' (ctest's discovery would split it into two entries that run nothing)
add_test(NAME test_names COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_test_names.py")
set_tests_properties(test_names PROPERTIES LABELS unit)

# the key streams (tools/harness/keys) are exactly what make_keys.py writes, and only those
add_test(NAME key_streams COMMAND "${Python3_EXECUTABLE}" "${PROJECT_SOURCE_DIR}/tools/harness/make_keys.py" --check)
set_tests_properties(key_streams PROPERTIES LABELS unit)

# src/usb source checks: endpoints re-armed after a USB suspend and resume (D2), bulk_out (D16),
# GET_STATUS self powered (D18)
add_test(NAME usb_src COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_usb_src.py")
set_tests_properties(usb_src PROPERTIES LABELS unit)

# --- renders ---------------------------------------------------------------------------------------
set(_golden_file "${CMAKE_CURRENT_SOURCE_DIR}/golden/renders.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_golden_file}")
file(STRINGS "${_golden_file}" _golden_lines REGEX "^[^#]")
foreach(l IN LISTS _golden_lines)
  string(REGEX MATCH "^([^ ]+) ([0-9a-f]+)$" _ "${l}")
  if(CMAKE_MATCH_1)
    set("_golden_${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
  endif()
endforeach()

function(_render_test name)
  set(args --nv 10 --check --golden-name ${name} ${ARGN})
  if(STRISO_GOLDEN)
    if(DEFINED "_golden_${name}")
      list(APPEND args --expect "${_golden_${name}}")
    else()
      list(APPEND args --expect missing)
    endif()
  endif()
  add_test(NAME ${name} COMMAND "${AWVA_RENDER}" ${args})
  set_tests_properties(${name} PROPERTIES LABELS render)
endfunction()

foreach(v IN LISTS AWVA_ENGINES)
  # (awva's engines by name; strisy, the firmware's own, as its component library)
  if(AWVA_ENGINE_${v}_RUST)
    set(eng ${v})
  else()
    set(eng "$<TARGET_FILE:nsc_${v}>")
  endif()
  set(npresets "${AWVA_ENGINE_${v}_PRESETS}")
  if(npresets)  # (not "n": if(n) is the constant N, false)
    math(EXPR last "${npresets} - 1")
    set(presets "")
    foreach(p RANGE ${last})
      list(APPEND presets ${p})
    endforeach()
  else()
    set(presets none)
  endif()
  foreach(p IN LISTS presets)
    if(p STREQUAL "none")
      set(tag "${v}")
      set(parg "")
    else()
      set(tag "${v}.p${p}")
      set(parg --preset ${p})
    endif()
    _render_test(render.${tag}.default --engine "${eng}" --ctl "${AWVA_PERFORMANCE_DIR}/default.ctl" ${parg})
    foreach(k IN LISTS STRISO_KEY_STREAMS) # the key streams (tools/harness/keys), as controls files
      get_filename_component(kn "${k}" NAME_WE)
      _render_test(render.${tag}.keys_${kn} --engine "${eng}" ${parg} --ctl "${CMAKE_BINARY_DIR}/keys/${kn}.ctl")
    endforeach()
  endforeach()
  if(v IN_LIST AWVA_PERFORMANCES) # its own performance, awva's tools/harness/perf_<v>.h
    _render_test(render.${v}.perf --engine "${eng}" --ctl "${AWVA_PERFORMANCE_DIR}/${v}.ctl")
  endif()
endforeach()
# master effects on the default performance (stereo)
_render_test(render.strisy.fx --engine "$<TARGET_FILE:nsc_strisy>" --ctl "${AWVA_PERFORMANCE_DIR}/default.ctl" --fx)
_render_test(render.va.p5.fx --engine va --ctl "${AWVA_PERFORMANCE_DIR}/default.ctl" --preset 5 --fx)


# synth_control.cpp on the PC: review scenarios and the key streams through the message path
add_subdirectory(synth_control)
