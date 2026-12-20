# The host harness (the engine renders themselves are awva's: awva_render; strisy with extra compiler
# flags: render_strisy.sh):
#   render_wavs    a WAV of every engine's default performance: build/<preset>/renders/<engine>.wav
#   keys_ctl       a key stream as an awva_render controls file; key_ctls: every one of keys/
#   strisy_custom  strisy's component library built with STRISO_RENDER_FLAGS (render_strisy.sh)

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
  if(AWVA_ENGINE_${v}_RUST)
    set(eng ${v})
  else()
    set(eng "$<TARGET_FILE:nsc_${v}>")
  endif()
  set(w "${CMAKE_BINARY_DIR}/renders/${v}.wav")
  add_custom_command(OUTPUT "${w}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_BINARY_DIR}/renders"
    COMMAND "${AWVA_RENDER}" --engine "${eng}" --ctl "${AWVA_PERFORMANCE_DIR}/default.ctl" --out "${CMAKE_BINARY_DIR}/renders/${v}.f32" --wav "${w}"
    DEPENDS awva_programs awva_performance_files VERBATIM)
  list(APPEND _wavs "${w}")
endforeach()
add_custom_target(render_wavs DEPENDS ${_wavs})

# strisy with extra compiler flags, for render_strisy.sh: its component library, as the renders'
# (awva_add_component, the board's profile) with STRISO_RENDER_FLAGS on top
set(STRISO_RENDER_FLAGS "" CACHE STRING "strisy_custom: extra compiler flags (render_strisy.sh)")
if(STRISO_RENDER_FLAGS)
  separate_arguments(_flags UNIX_COMMAND "${STRISO_RENDER_FLAGS}")
  awva_add_component(strisy_custom strisy MODULE)
  target_compile_options(strisy_custom PRIVATE ${_flags})
  set_target_properties(strisy_custom PROPERTIES PREFIX "" OUTPUT_NAME strisy_custom LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
endif()
