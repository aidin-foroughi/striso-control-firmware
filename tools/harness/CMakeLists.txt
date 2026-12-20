# The host harness (the engine renders themselves are the SDK's: sdk/, awva_render, render_custom;
# tools/harness/render_strisy.sh):
#   render_wavs    a WAV of every engine's default performance: build/<preset>/renders/<engine>.wav
#   keys_ctl       a key stream as an awva_render controls file; key_ctls: every one of keys/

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
