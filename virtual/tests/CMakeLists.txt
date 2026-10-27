# The virtual board's tests (ctest -L virtual): doctest cases on striso_virtual.
#   virtual.api.*        boot, console, voices, keys, LEDs, resets, the bootloader drive
#   virtual.render.*     every engine and preset of the firmware rendered through the board, bit
#                        for bit against the host goldens (tests/golden/renders.txt)
#   virtual.protocol.*   console sessions against transcripts (tests/transcripts)
#   virtual.midi in: *   MIDI note input through sv_midi_write (sounds, falls silent, no echo)
include("${PROJECT_SOURCE_DIR}/third_party/doctest/cmake/doctest.cmake")

add_executable(striso_virtual_tests main.cpp test_api.cpp test_message_path.cpp test_protocol.cpp test_midi_in.cpp test_midi_shell.cpp test_state.cpp test_ump_in.cpp test_usb_midi2.cpp test_external_engines.cpp test_presets.cpp test_presets_loaded.cpp test_voice_keys.cpp test_module_slots.cpp)
target_include_directories(striso_virtual_tests PRIVATE
  "${PROJECT_SOURCE_DIR}/third_party/doctest"
  "${AWVA_HARNESS_DIR}"
  "${PROJECT_SOURCE_DIR}/tools/harness"
  "${AWVA_DIR}/component/include")
target_compile_definitions(striso_virtual_tests PRIVATE
  "STRISO_GOLDEN_FILE=\"${PROJECT_SOURCE_DIR}/tests/golden/renders.txt\""
  "STRISO_KEYS_DIR=\"${STRISO_KEYS_DIR}\""
  "STRISO_TRANSCRIPTS=\"${CMAKE_CURRENT_SOURCE_DIR}/transcripts\""
  "NSC_COMPONENT_DIR=\"${AWVA_COMPONENT_DIR}\""
  "AWVA_PRESETS_DIR=\"${AWVA_DIR}/presets\"")
add_dependencies(striso_virtual_tests nsc_components)
target_link_libraries(striso_virtual_tests PRIVATE striso_virtual awva::dsp awva_sdk awva_performances awva_engine_strisy awva_host_options)
target_compile_options(striso_virtual_tests PRIVATE -O2 -ffp-contract=off)
target_compile_definitions(striso_virtual_tests PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
if(APPLE)
  target_compile_options(striso_virtual_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/../board/sv_macho_sections.h")
endif()
# next to the library (Windows finds DLLs there)
set_target_properties(striso_virtual_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
doctest_discover_tests(striso_virtual_tests TEST_PREFIX "virtual." PROPERTIES LABELS virtual)

# --- every engine and preset of the VOICE=all firmware, rendered through the board -------------------
# virtual.render.<golden name>: the default and recorded performances (and the two effects
# renders) through the firmware's synth thread, each bit for bit against its host golden. The
# firmware's engines: SYNTH_ENGINES_ALL, the all-voices build's list in src/synth/synth_strisy.cpp.
add_executable(virtual_render virtual_render.cpp perf_default.cpp)
target_include_directories(virtual_render PRIVATE "${AWVA_HARNESS_DIR}" "${PROJECT_SOURCE_DIR}/tools/harness")
target_link_libraries(virtual_render PRIVATE striso_virtual awva::dsp awva_host_options)
target_compile_options(virtual_render PRIVATE -O2 -ffp-contract=off)
target_compile_definitions(virtual_render PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
set_target_properties(virtual_render PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
if(APPLE)
  target_compile_options(virtual_render PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/../board/sv_macho_sections.h")
endif()

file(STRINGS "${PROJECT_SOURCE_DIR}/src/synth/synth_strisy.cpp" _vl REGEX "^#define SYNTH_ENGINES_ALL ")
list(GET _vl 0 _vl)
string(REGEX MATCHALL "E::[a-z_0-9]+" _fw_voices "${_vl}")
set(_golden_file "${PROJECT_SOURCE_DIR}/tests/golden/renders.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_golden_file}"
  "${PROJECT_SOURCE_DIR}/src/synth/synth_strisy.cpp")
file(STRINGS "${_golden_file}" _golden_lines REGEX "^[^#]")
foreach(l IN LISTS _golden_lines)
  string(REGEX MATCH "^([^ ]+) ([0-9a-f]+)$" _ "${l}")
  if(CMAKE_MATCH_1)
    set("_vgolden_${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
  endif()
endforeach()

function(_virtual_render name)
  if(NOT DEFINED "_vgolden_${name}")
    message(FATAL_ERROR "virtual.${name}: no host golden in ${_golden_file}")
  endif()
  add_test(NAME virtual.${name} COMMAND virtual_render ${ARGN} --expect "${_vgolden_${name}}")
  set_tests_properties(virtual.${name} PROPERTIES LABELS "virtual;virtual_render")
endfunction()

set(STRISO_VIRTUAL_ENGINES "")
set(_entries 0) # the voice list's entries: an engine without presets, or one preset
foreach(x IN LISTS _fw_voices)
  string(REGEX REPLACE "^E::" "" v "${x}")
  list(APPEND STRISO_VIRTUAL_ENGINES ${v})
  set(np "${AWVA_ENGINE_${v}_PRESETS}")
  if(np)
    math(EXPR _entries "${_entries} + ${np}")
  else()
    math(EXPR _entries "${_entries} + 1")
  endif()
  if(np)
    math(EXPR last "${np} - 1")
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
    _virtual_render(render.${tag}.default --voice ${v} ${parg} --perf default)
    foreach(k IN LISTS STRISO_KEY_STREAMS) # the key streams (tools/harness/keys)
      get_filename_component(kn "${k}" NAME_WE)
      _virtual_render(render.${tag}.keys_${kn} --voice ${v} ${parg} --rec "${k}")
    endforeach()
  endforeach()
endforeach()
_virtual_render(render.strisy.fx --voice strisy --perf default --fx)
_virtual_render(render.va.p5.fx --voice va --preset 5 --perf default --fx)
message(STATUS "virtual board: engines ${STRISO_VIRTUAL_ENGINES}, ${_entries} voice entries")
list(LENGTH STRISO_VIRTUAL_ENGINES _engines)
target_compile_definitions(striso_virtual_tests PRIVATE AWVA_ENGINE_ENTRIES=${_entries} AWVA_ENGINE_ENGINES=${_engines})

# voice switching: an engine renders its golden after the board ran another preset or engine
# (engine_init must leave nothing of what ran before)
foreach(sw "strisy;-1;1" "va;0;2" "va;3;1" "modal;0;10" "modal;2;33" "bowed;0;16" "bowed;3;1"
           "wind;0;25" "wind;4;47" "ep;0;34" "ep;9;15" "brass;0;48" "brass;5;24")
  list(GET sw 0 v)
  list(GET sw 1 p)
  list(GET sw 2 from)
  if(p EQUAL -1)
    set(g render.${v}.default)
    set(parg "")
  else()
    set(g render.${v}.p${p}.default)
    set(parg --preset ${p})
  endif()
  if(DEFINED "_vgolden_${g}")
    add_test(NAME virtual.switch.${v}.from${from} COMMAND virtual_render --voice ${v} ${parg} --perf default
      --switch-from ${from} --expect "${_vgolden_${g}}")
    set_tests_properties(virtual.switch.${v}.from${from} PROPERTIES LABELS "virtual;virtual_render")
  endif()
endforeach()

# --- engine packages: how every loaded engine reaches the virtual board -------------------------
# A package (awva's component/tools/nsc_pack.py, docs/packages.md there) with this PC's image, installed
# into a slot (Stci) as Striso Live installs it, under the tag the virtual board takes
# (board/module_store_host.cpp). The libraries are built with the board's MIDI sizes, as the
# board's modules are (tools/target_render/modules.cmake), so they fit the board's arenas the
# slots check (src/synth/module_host.hpp).
#   packages/<name>.awvapkg   test_module_slots.cpp, test_external_engines.cpp, test_presets_loaded.cpp,
#                         test_voice_keys.cpp (test_packages.h installs them)
if(WIN32)
  set(_os windows)
elseif(APPLE)
  set(_os macos)
else()
  set(_os linux)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(arm64|ARM64|aarch64)$")
  set(_ptag "arm64-${_os}")
else()
  set(_ptag "x86_64-${_os}")
endif()
set(_pkgdir "${CMAKE_CURRENT_BINARY_DIR}/packages")
set(_pack "${AWVA_DIR}/component/tools/nsc_pack.py")
set(_pkgs "")
set(_board_midi AWVA_MIDI_QUEUE=256 AWVA_NOTE_IDS=16 AWVA_MIDI_STEP_QUEUE=256)
# a component library as the board builds it: awva_add_component with the board's MIDI sizes
function(_test_component target engine)
  awva_add_component(${target} ${engine} SHARED)
  target_compile_definitions(${target} PRIVATE ${_board_midi})
  set_target_properties(${target} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden
    LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
  if(APPLE)
    target_link_options(${target} PRIVATE -Wl,-exported_symbol,_nsc_entry)
  endif()
endfunction()
# packages/<name>.awvapkg from library target <target>; MANIFEST <json>: a fixture's own (nsc_manifest
# can't read a library that isn't a component of this ABI), else the library's
function(_test_package name target)
  cmake_parse_arguments(PARSE_ARGV 2 A "" "MANIFEST;PRESETS" "")
  set(_m "${_pkgdir}/${name}.json")
  if(A_MANIFEST)
    set(_mk "${CMAKE_COMMAND}" -E copy "${A_MANIFEST}" "${_m}")
  else()
    set(_mk nsc_manifest "$<TARGET_FILE:${target}>" "${_m}")
  endif()
  set(_pre "")
  if(A_PRESETS)
    set(_pre --presets "${A_PRESETS}")
  endif()
  add_custom_command(OUTPUT "${_pkgdir}/${name}.awvapkg"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
    COMMAND ${_mk}
    COMMAND "${Python3_EXECUTABLE}" "${_pack}" host "$<TARGET_FILE:${target}>" "${_m}" ${_ptag}
            "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}" "${_pkgdir}/${name}.nscm"
    COMMAND "${Python3_EXECUTABLE}" "${_pack}" package "${_pkgdir}/${name}.awvapkg" --image "${_ptag}=${_pkgdir}/${name}.nscm"
            --manifest "${_m}" --label "${name}" ${_pre}
    DEPENDS ${target} nsc_manifest "${_pack}" ${A_MANIFEST} VERBATIM)
  set(_pkgs ${_pkgs} "${_pkgdir}/${name}.awvapkg" PARENT_SCOPE)
endfunction()
foreach(v accordion bowed reed va)
  _test_component(module_${v} ${v})
  set_target_properties(module_${v} PROPERTIES OUTPUT_NAME ${v})
  _test_package(${v} module_${v})
endforeach()
# a package for every target there is: a stand-in board image (this library's bytes under the
# board's tag: the virtual board must skip it), this PC's, and the engine's preset files
add_custom_command(OUTPUT "${_pkgdir}/accordion_all.awvapkg"
  COMMAND "${Python3_EXECUTABLE}" "${_pack}" host "$<TARGET_FILE:module_accordion>" "${_pkgdir}/accordion.json" armv7em
          "stand-in" "${_pkgdir}/accordion_board.nscm"
  COMMAND "${Python3_EXECUTABLE}" "${_pack}" package "${_pkgdir}/accordion_all.awvapkg" --label "accordion, every target"
          --image "armv7em-fpv5-d16-softfp=${_pkgdir}/accordion_board.nscm" --image "${_ptag}=${_pkgdir}/accordion.nscm"
          --manifest "${_pkgdir}/accordion.json" --presets "${AWVA_DIR}/presets/accordion"
  DEPENDS "${_pkgdir}/accordion.awvapkg" "${_pack}" VERBATIM)
list(APPEND _pkgs "${_pkgdir}/accordion_all.awvapkg")
# a presets-only package (new presets for a built-in engine: no image, nothing for a slot)
add_custom_command(OUTPUT "${_pkgdir}/bowed_presets.awvapkg"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
  COMMAND "${Python3_EXECUTABLE}" "${_pack}" package "${_pkgdir}/bowed_presets.awvapkg" --engine bowed
          --label "bowed presets" --presets "${AWVA_DIR}/presets/bowed"
  DEPENDS "${_pack}" VERBATIM)
list(APPEND _pkgs "${_pkgdir}/bowed_presets.awvapkg")
# a loaded engine no compiled-in one shadows, for the preset tests: modal as a component named
# modal2 (its declared defaults are modal's, measured by awva_defaults as for every component)
set(_modal2_gen "${CMAKE_CURRENT_BINARY_DIR}/modal2_generated")
file(MAKE_DIRECTORY "${_modal2_gen}")
add_custom_command(OUTPUT "${_modal2_gen}/defaults_modal.h" COMMAND awva_defaults modal "${_modal2_gen}/defaults_modal.h"
  DEPENDS awva_defaults VERBATIM)
add_library(modal2 SHARED loaded/modal2.cpp "${_modal2_gen}/defaults_modal.h")
target_link_libraries(modal2 PRIVATE nsc_options)
target_include_directories(modal2 PRIVATE "${_modal2_gen}")
target_compile_definitions(modal2 PRIVATE ${_board_midi})
set_target_properties(modal2 PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON
  LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
if(APPLE)
  target_link_options(modal2 PRIVATE -Wl,-exported_symbol,_nsc_entry)
endif()
_test_package(modal2 modal2)
# Stce's fixtures (test_external_engines.cpp): a library of another engine ABI, one without
# nsc_entry; their packages say the host's ABI (nsc.h's NSC_ABI: they install), the libraries
# refuse at the load
file(STRINGS "${AWVA_DIR}/component/include/nsc/nsc.h" _nsc_abi_line REGEX "^#define NSC_ABI [0-9]+")
string(REGEX REPLACE "^#define NSC_ABI ([0-9]+).*" "\\1" _nsc_abi "${_nsc_abi_line}")
add_library(nsc_fixture_abi99 SHARED fixtures/nsc_abi99.c)
target_include_directories(nsc_fixture_abi99 PRIVATE "${AWVA_DIR}/component/include")
add_library(nsc_fixture_noentry SHARED fixtures/nsc_noentry.c)
set_target_properties(nsc_fixture_abi99 nsc_fixture_noentry PROPERTIES PREFIX "" LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
foreach(f abi99 noentry)
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fixture_${f}.json" "{\"id\": \"${f}\", \"uid\": \"test.fixture.${f}\", \"abi\": ${_nsc_abi}, \"version\": \"fixture\", \"schema_hash\": \"00000000\", \"colour\": \"101010\", \"channels\": 1, \"max_voices\": 16, \"hot_bytes\": 0, \"stream_bytes\": 0, \"bulk_bytes\": 0}\n")
  _test_package(${f} nsc_fixture_${f} MANIFEST "${CMAKE_CURRENT_BINARY_DIR}/fixture_${f}.json")
endforeach()
# and bytes no OS loads as a library, in a package that installs (its header is fine)
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json" CONTENT "{\"id\": \"junk\", \"uid\": \"test.fixture.junk\", \"abi\": ${_nsc_abi}, \"version\": \"fixture\", \"schema_hash\": \"00000000\", \"colour\": \"101010\", \"channels\": 1, \"max_voices\": 16, \"hot_bytes\": 0, \"stream_bytes\": 0, \"bulk_bytes\": 0}
" @ONLY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.lib" "not a library")
add_custom_command(OUTPUT "${_pkgdir}/junk.awvapkg"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
  COMMAND "${Python3_EXECUTABLE}" "${_pack}" host "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.lib" "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json"
          ${_ptag} "none" "${_pkgdir}/junk.nscm"
  COMMAND "${Python3_EXECUTABLE}" "${_pack}" package "${_pkgdir}/junk.awvapkg" --image "${_ptag}=${_pkgdir}/junk.nscm"
          --manifest "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json"
  DEPENDS "${_pack}" "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json" VERBATIM) # (written when it changes: its ABI is nsc.h's)
list(APPEND _pkgs "${_pkgdir}/junk.awvapkg")
# the voice keys' engines (test_voice_keys.cpp): two that are only loaded, the reed and a fixture
# of the va under another id (fixtures/nsc_renamed.cpp: the board-sized va library's own code)
add_library(nsc_fixture_renamed SHARED fixtures/nsc_renamed.cpp)
target_include_directories(nsc_fixture_renamed PRIVATE "${AWVA_DIR}/component/include")
target_compile_definitions(nsc_fixture_renamed PRIVATE "NSC_FIXTURE_BASE=\"$<TARGET_FILE:module_va>\"")
target_link_libraries(nsc_fixture_renamed PRIVATE ${CMAKE_DL_LIBS})
add_dependencies(nsc_fixture_renamed module_va)
set_target_properties(nsc_fixture_renamed PROPERTIES PREFIX "" OUTPUT_NAME loadedva
  LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
_test_package(loadedva nsc_fixture_renamed)
add_custom_target(virtual_test_packages DEPENDS ${_pkgs})
add_dependencies(striso_virtual_tests virtual_test_packages)
target_compile_definitions(striso_virtual_tests PRIVATE "NSC_PACKAGE_DIR=\"${_pkgdir}\"" "NSC_PACKAGE_TAG=\"${_ptag}\"")
target_include_directories(striso_virtual_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/synth" "${AWVA_DIR}/component/include")
