# The master effects' host test (tools/harness/fx_test.sh, fx_suite.sh): fx_test.cpp with an engine
# and a performance compiled in, with the renderers' flags (-O2 -ffp-contract=off). The engine
# renders themselves are the SDK's (sdk/: awva_render, render_custom; tools/harness/render_strisy.sh).
#   fx_test        strisy, performance.h
#   fx_test_va     va, perf_fx.h
#   fx_custom      AWVA_RENDER_VOICE / _PERF / _PERF_DIR / _FLAGS (sdk/CMakeLists.txt; fx_test.sh)
#   render_wavs    a WAV of every engine's default performance: build/<preset>/renders/<engine>.wav
#   keys_ctl       a key stream as an awva_render controls file; key_ctls: every one of keys/

# striso_add_fx_test(<target> VOICE <v> PERF <header> [PERF_DIR <dir>] [OPTIONS ...])
function(striso_add_fx_test target)
  cmake_parse_arguments(PARSE_ARGV 1 A "" "VOICE;PERF" "OPTIONS;PERF_DIR")
  add_executable(${target} "${CMAKE_CURRENT_SOURCE_DIR}/fx_test.cpp")
  awva_engine_defines(defs ${A_VOICE})
  target_compile_definitions(${target} PRIVATE ${defs} "PERF_HEADER=\"${A_PERF}\"")
  target_include_directories(${target} PRIVATE ${A_PERF_DIR} "${CMAKE_CURRENT_SOURCE_DIR}" "${AWVA_HARNESS_DIR}")
  target_link_libraries(${target} PRIVATE awva::dsp awva_host_options)
  target_compile_options(${target} PRIVATE -O2 -ffp-contract=off ${A_OPTIONS})
endfunction()

striso_add_fx_test(fx_test VOICE strisy PERF performance.h)
striso_add_fx_test(fx_test_va VOICE va PERF perf_fx.h)
if(AWVA_RENDER_VOICE IN_LIST AWVA_ENGINES)
  separate_arguments(_custom_flags UNIX_COMMAND "${AWVA_RENDER_FLAGS}")
  striso_add_fx_test(fx_custom VOICE ${AWVA_RENDER_VOICE} PERF ${AWVA_RENDER_PERF}
    PERF_DIR ${AWVA_RENDER_PERF_DIR} OPTIONS ${_custom_flags})
endif()

# the key streams (keys/*.csv) as awva_render controls files, <build>/keys/<name>.ctl (keys_ctl.cpp):
# the host renders of tests/ play them with --ctl (key_stream.h's controls, as virtual_render --rec)
add_executable(keys_ctl keys_ctl.cpp)
target_link_libraries(keys_ctl PRIVATE awva_host_options)
target_compile_options(keys_ctl PRIVATE -O2 -ffp-contract=off)
set(_ctls "")
foreach(k IN LISTS STRISO_KEY_STREAMS)
  get_filename_component(kn "${k}" NAME_WE)
  set(c "${CMAKE_BINARY_DIR}/keys/${kn}.ctl")
  add_custom_command(OUTPUT "${c}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/keys"
    COMMAND keys_ctl "${k}" "${c}"
    DEPENDS keys_ctl "${k}" VERBATIM)
  list(APPEND _ctls "${c}")
endforeach()
add_custom_target(key_ctls ALL DEPENDS ${_ctls})

set(_wavs "")
foreach(v IN LISTS AWVA_ENGINES)
  set(w "${CMAKE_BINARY_DIR}/renders/${v}.wav")
  add_custom_command(OUTPUT "${w}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/renders"
    COMMAND awva_render --engine ${v} --perf default --out "${CMAKE_BINARY_DIR}/renders/${v}.f32" --wav "${w}"
    DEPENDS awva_render VERBATIM)
  list(APPEND _wavs "${w}")
endforeach()
add_custom_target(render_wavs DEPENDS ${_wavs})
