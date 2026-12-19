# The synth's DSP: the engines repository (engines/, a git submodule pinned by commit: the voice
# engines, the master effects, the engine contract, MIDI in, the voice allocator)
# and the firmware's own part here, in the same awva/ header directory:
#   striso_dsp/strisy.h, engines/strisy.h   strisy, the port of the upstream synth.dsp (GPL): the
#                                           board's default voice, first in the engine list
#   striso_dsp/fastpow.h                    the upstream copy of Paul Mineiro's fastapprox
#   striso_dsp/ump_out.h                    the board's MIDI 2.0 output edge
# awva_dsp (the INTERFACE target) sees both directories; AWVA_ENGINES and
# AWVA_ENGINE_<name>_HEADER / _PRESETS cover both (awva/dsp/CMakeLists.txt). AWVA_ENGINES is every
# engine (the host's tests, Virtual's packages, the goldens); STRISO_BUILT_IN_ENGINES what the
# firmware compiles in: strisy alone. awva's engines (Rust, AWVA_RUST_ENGINES) are board modules
# (tools/target_render/modules.cmake).
add_subdirectory("${AWVA_DIR}/dsp" "${CMAKE_BINARY_DIR}/awva/dsp")
target_include_directories(awva_dsp INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

# the engines: strisy (C++, built into the image: STRISO_BUILT_IN_ENGINES) and awva's, Rust, each a
# board module (tools/target_render/modules.cmake) and, on the PC, a component (the host's tests,
# Virtual's packages, the goldens)
set(AWVA_ENGINE_strisy_TRAITS "striso_dsp/engines/strisy.h" PARENT_SCOPE)
set(AWVA_ENGINE_strisy_HEADER strisy.h PARENT_SCOPE)
set(AWVA_ENGINE_strisy_PRESETS "" PARENT_SCOPE)
foreach(v IN LISTS AWVA_RUST_ENGINES)
  foreach(k RUST HEADER TRAITS PRESETS)
    set(AWVA_ENGINE_${v}_${k} "${AWVA_ENGINE_${v}_${k}}" PARENT_SCOPE)
  endforeach()
endforeach()
set(AWVA_ENGINES strisy ${AWVA_RUST_ENGINES} PARENT_SCOPE)
set(AWVA_RUST_ENGINES "${AWVA_RUST_ENGINES}" PARENT_SCOPE)
set(STRISO_BUILT_IN_ENGINES strisy PARENT_SCOPE)
set_property(DIRECTORY "${PROJECT_SOURCE_DIR}" APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_SOURCE_DIR}/include/striso_dsp" "${CMAKE_CURRENT_SOURCE_DIR}/include/striso_dsp/engines")
