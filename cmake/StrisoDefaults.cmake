# The engines' declared defaults (nsc/shim.h): their parameters' values after init(), which a
# component's descriptor states, measured on the host by awva_defaults (awva's component/tools),
# one header per engine of AWVA_ENGINES (strisy's and every awva engine's):
#   <build>/generated/defaults/defaults_<engine>.h   (STRISO_DEFAULTS_DIR)
#   striso_engine_defaults                           the target that makes them
# The firmware's built-in engines (synth_strisy.cpp), its modules (tools/target_render/modules.cmake)
# and the host's tests compile them in.
#   striso_engine_defaults(<the awva_defaults program> <what it depends on>...)
function(striso_engine_defaults tool)
  set(dir "${CMAKE_BINARY_DIR}/generated/defaults")
  file(MAKE_DIRECTORY "${dir}")
  set(headers "")
  foreach(v IN LISTS AWVA_ENGINES)
    add_custom_command(OUTPUT "${dir}/defaults_${v}.h" COMMAND "${tool}" ${v} "${dir}/defaults_${v}.h"
      DEPENDS ${ARGN} VERBATIM)
    list(APPEND headers "${dir}/defaults_${v}.h")
  endforeach()
  add_custom_target(striso_engine_defaults DEPENDS ${headers})
  set(STRISO_DEFAULTS_DIR "${dir}" PARENT_SCOPE)
endfunction()
# The board's engines are embedded components (awva's AWVA_COMPONENT_EMBEDDED, nsc/shim.h: no MIDI
# side, no preset files; the board plays them by process_voices and loads presets by load_values):
# the built-in one compiled into the synth, and every module (tools/target_render/modules.cmake)
set(STRISO_BOARD_COMPONENT AWVA_COMPONENT_EMBEDDED=1)
# the MIDI side's sizes of a PC package's library (awva's AWVA_PACKAGE_MIDI), for the test packages
set(STRISO_PACKAGE_MIDI AWVA_MIDI_QUEUE=256 AWVA_NOTE_IDS=16 AWVA_MIDI_STEP_QUEUE=256)
