# The engines' declared defaults (nsc/shim.h): their parameters' values after init(), which a
# component's descriptor states, measured on the host (awva's awva_component_defaults: the engine's
# measuring library and awva_defaults), one header per engine compiled in through the C++ shim
# (STRISO_BUILT_IN_ENGINES: strisy's):
#   <build>/generated/defaults/defaults_<engine>.h   (STRISO_DEFAULTS_DIR)
#   striso_engine_defaults                           the target that makes them
# The firmware's built-in engine (synth_strisy.cpp) and the host's tests compile them in. A host
# build makes them; the firmware's cross build has its host-tools build make them
# (cmake/StrisoFirmware.cmake).
function(striso_engine_defaults)
  set(dir "${CMAKE_BINARY_DIR}/generated/defaults")
  file(MAKE_DIRECTORY "${dir}")
  set(headers "")
  foreach(v IN LISTS STRISO_BUILT_IN_ENGINES)
    awva_component_defaults(${v} "${dir}/defaults_${v}.h")
    list(APPEND headers "${dir}/defaults_${v}.h")
  endforeach()
  add_custom_target(striso_engine_defaults DEPENDS ${headers})
  set(STRISO_DEFAULTS_DIR "${dir}" PARENT_SCOPE)
endfunction()
# (The board's engines are embedded components, no MIDI side and no preset files: the built-in one
# through the C++ shim, which makes only those, and every module, an awva engine's embedded profile,
# tools/target_render/modules.cmake. The board plays them by process_voices and loads presets by
# load_values.)
# the MIDI side's sizes of a PC package's library (awva's AWVA_PACKAGE_MIDI), for the test packages
set(STRISO_PACKAGE_MIDI AWVA_MIDI_QUEUE=256 AWVA_NOTE_IDS=16 AWVA_MIDI_STEP_QUEUE=256)
