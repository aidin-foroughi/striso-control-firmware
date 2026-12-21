# The virtual board's tests (ctest -L virtual): doctest cases on striso_virtual.
#   virtual.api.*        boot, console, voices, keys, LEDs, resets, the bootloader drive
#   virtual.render.*     every engine and preset of the firmware rendered through the board, bit
#                        for bit against the host goldens (tests/golden/renders.txt)
#   virtual.protocol.*   console sessions against transcripts (tests/transcripts)
#   virtual.midi in: *   MIDI note input through sv_midi_write (sounds, falls silent, no echo)
# The board is the image the board runs: strisy built in, every other engine a module installed
# from its package into a slot. Every board of the tests boots on a slot store: by default a copy of
# stores/factory.store, the board's own install (the awva engines in STRISO_FACTORY_MODULES' order,
# slots 0..9: the voice list strisy, va, ... as the board lists it); a test that wants another one
# makes its own (test_packages.h). The renders boot on a store of their engine alone.
include("${PROJECT_SOURCE_DIR}/third_party/doctest/cmake/doctest.cmake")

add_executable(striso_virtual_tests main.cpp test_api.cpp test_message_path.cpp test_protocol.cpp test_midi_in.cpp test_midi_controls.cpp test_state.cpp test_ump_in.cpp test_usb_midi2.cpp test_external_engines.cpp test_presets.cpp test_presets_loaded.cpp test_voice_keys.cpp test_module_slots.cpp test_module_faults.cpp test_watchdog.cpp)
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
  "AWVA_PRESETS_DIR=\"${AWVA_DIR}/presets\""
  "AWVA_PERFORMANCE_DIR=\"${AWVA_PERFORMANCE_DIR}\""
  "STRISO_KEYS_CTL_DIR=\"${CMAKE_BINARY_DIR}/keys\""
  "STRISO_MIDI_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}/midi\""
  "STRISO_MIDI_CTL_DIR=\"${CMAKE_CURRENT_BINARY_DIR}/midi\"")
add_dependencies(striso_virtual_tests nsc_components awva_performance_files key_ctls striso_midi_controls)
target_link_libraries(striso_virtual_tests PRIVATE striso_virtual awva::dsp awva_host_options ${CMAKE_DL_LIBS})
target_compile_options(striso_virtual_tests PRIVATE -O2 -ffp-contract=off)
target_compile_definitions(striso_virtual_tests PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
if(APPLE)
  target_compile_options(striso_virtual_tests PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/../board/sv_macho_sections.h")
endif()
# next to the library (Windows finds DLLs there)
set_target_properties(striso_virtual_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
# The tests that count on the wall clock (the board's real time, sv_realtime_start, against
# std::chrono: doctest's test suite wall_clock) each run alone: under a busy ctest -j the others
# starved them (the board rendered 0.4 s of audio in their 5 s: GitHub's host job, 2026-12-21).
# Selected by their suite, not by copies of their names (TEST_SPEC: the test cases, every one, then
# the suite's filter: doctest.cmake passes the first as --test-case=, the rest as they are).
doctest_discover_tests(striso_virtual_tests TEST_PREFIX "virtual." TEST_SPEC "*" --test-suite-exclude=wall_clock
  PROPERTIES LABELS virtual)
doctest_discover_tests(striso_virtual_tests TEST_PREFIX "virtual." TEST_SPEC "*" --test-suite=wall_clock
  PROPERTIES LABELS virtual RUN_SERIAL TRUE)

# the MIDI performances' controls by awva's MIDI side (test_midi_controls.cpp): awva_controls at the
# board's scan (500 Hz), 10 voices, of midi/<name>.ump into midi/<name>.ctl; made again whenever
# awva_controls changes (its file: awva_programs is a cargo target, so naming it orders the build
# but doesn't remake the .ctl; a kept build of another awva commit compared against stale controls)
set(_midi_ctls "")
foreach(m expressive crowded)
  set(_c "${CMAKE_CURRENT_BINARY_DIR}/midi/${m}.ctl")
  add_custom_command(OUTPUT "${_c}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/midi"
    COMMAND "${AWVA_CONTROLS}" --ump "${CMAKE_CURRENT_SOURCE_DIR}/midi/${m}.ump" --control-hz 500 --nv 10 --out "${_c}"
    DEPENDS awva_programs "${AWVA_CONTROLS}" "${CMAKE_CURRENT_SOURCE_DIR}/midi/${m}.ump" VERBATIM)
  list(APPEND _midi_ctls "${_c}")
endforeach()
add_custom_target(striso_midi_controls DEPENDS ${_midi_ctls})

# the renderer of virtual.render.* and virtual.switch.* (below, after the packages)
add_executable(virtual_render virtual_render.cpp perf_default.cpp)
target_include_directories(virtual_render PRIVATE "${AWVA_HARNESS_DIR}" "${PROJECT_SOURCE_DIR}/tools/harness")
target_link_libraries(virtual_render PRIVATE striso_virtual awva::dsp awva_host_options)
target_compile_options(virtual_render PRIVATE -O2 -ffp-contract=off)
target_compile_definitions(virtual_render PRIVATE _USE_MATH_DEFINES _CRT_SECURE_NO_WARNINGS)
set_target_properties(virtual_render PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
if(APPLE)
  target_compile_options(virtual_render PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/../board/sv_macho_sections.h")
endif()

# --- engine packages: how every loaded engine reaches the virtual board -------------------------
# A package (awva's packager awva-package, docs/packages.md there) with this PC's image, installed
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
# every image tag a library of this build serves: a universal macOS build's libraries are both
# (the x86_64 slice's tests run under Rosetta: tools/ctest_arch.py)
set(_ptags "${_ptag}")
if(APPLE AND "arm64" IN_LIST CMAKE_OSX_ARCHITECTURES AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
  set(_ptags arm64-macos x86_64-macos)
endif()
set(_pkgdir "${CMAKE_CURRENT_BINARY_DIR}/packages")
awva_package_tool()
set(_pkgs "")
set(_board_midi ${STRISO_PACKAGE_MIDI})
# packages/<name>.awvapkg from library target <target>; MANIFEST <json>: a fixture's own (nsc_manifest
# can't read a library that isn't a component of this ABI), else the library's
function(_test_package name target)
  cmake_parse_arguments(PARSE_ARGV 2 A "" "MANIFEST;PRESETS" "")
  set(_m "${_pkgdir}/${name}.json")
  if(A_MANIFEST)
    set(_mk "${CMAKE_COMMAND}" -E copy "${A_MANIFEST}" "${_m}")
  else()
    set(_mk "${AWVA_MANIFEST}" "$<TARGET_FILE:${target}>" "${_m}")
  endif()
  set(_pre "")
  if(A_PRESETS)
    set(_pre --presets "${A_PRESETS}")
  endif()
  set(_host "")
  set(_images "")
  foreach(t IN LISTS _ptags)
    list(APPEND _host COMMAND "${AWVA_PACKAGER}" host "$<TARGET_FILE:${target}>" "${_m}" ${t}
            "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}" "${_pkgdir}/${name}.${t}.nscm")
    list(APPEND _images --image "${t}=${_pkgdir}/${name}.${t}.nscm")
  endforeach()
  add_custom_command(OUTPUT "${_pkgdir}/${name}.awvapkg"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
    COMMAND ${_mk}
    ${_host}
    COMMAND "${AWVA_PACKAGER}" package "${_pkgdir}/${name}.awvapkg" ${_images}
            --manifest "${_m}" --label "${name}" ${_pre}
    DEPENDS ${target} awva_programs awva_package_tool "${AWVA_PACKAGER}" ${A_MANIFEST} VERBATIM)
  set(_pkgs ${_pkgs} "${_pkgdir}/${name}.awvapkg" PARENT_SCOPE)
endfunction()
# the board's factory install (cmake/factory.cmake), in its slot order: every module rendered through
# the board (virtual.render.*), each from awva's package library (awva_add_package_library: the MIDI
# sizes packages are built with, the board's)
foreach(v IN LISTS STRISO_FACTORY_MODULES)
  if(EXISTS "${AWVA_DIR}/presets/${v}")
    _test_package(${v} package_lib_${v} PRESETS "${AWVA_DIR}/presets/${v}") # (its preset files, into the slot)
  else()
    _test_package(${v} package_lib_${v})
  endif()
endforeach()
# a package for every target there is: a stand-in board image (this library's bytes under the
# board's tag: the virtual board must skip it), this PC's, and the engine's preset files
set(_all_images "")
foreach(t IN LISTS _ptags)
  list(APPEND _all_images --image "${t}=${_pkgdir}/accordion.${t}.nscm")
endforeach()
add_custom_command(OUTPUT "${_pkgdir}/accordion_all.awvapkg"
  COMMAND "${AWVA_PACKAGER}" host "$<TARGET_FILE:package_lib_accordion>" "${_pkgdir}/accordion.json" armv7em
          "stand-in" "${_pkgdir}/accordion_board.nscm"
  COMMAND "${AWVA_PACKAGER}" package "${_pkgdir}/accordion_all.awvapkg" --label "accordion, every target"
          --image "armv7em-fpv5-d16-softfp=${_pkgdir}/accordion_board.nscm" ${_all_images}
          --manifest "${_pkgdir}/accordion.json" --presets "${AWVA_DIR}/presets/accordion"
  DEPENDS "${_pkgdir}/accordion.awvapkg" awva_package_tool "${AWVA_PACKAGER}" VERBATIM)
list(APPEND _pkgs "${_pkgdir}/accordion_all.awvapkg")
# a presets-only package (new presets for a built-in engine: no image, nothing for a slot)
add_custom_command(OUTPUT "${_pkgdir}/bowed_presets.awvapkg"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
  COMMAND "${AWVA_PACKAGER}" package "${_pkgdir}/bowed_presets.awvapkg" --engine bowed
          --label "bowed presets" --presets "${AWVA_DIR}/presets/bowed"
  DEPENDS awva_package_tool "${AWVA_PACKAGER}" VERBATIM)
list(APPEND _pkgs "${_pkgdir}/bowed_presets.awvapkg")
# the fixtures under another id (fixtures/nsc_renamed.cpp: the base library's own code): modal2, a
# modal no other engine shadows, for the preset tests; loadedva, the va's, for the voice-key tests
function(_renamed name base id title short colour)
  add_library(${name} SHARED fixtures/nsc_renamed.cpp)
  target_include_directories(${name} PRIVATE "${AWVA_DIR}/component/include")
  target_compile_definitions(${name} PRIVATE "NSC_FIXTURE_BASE=\"$<TARGET_FILE:${base}>\"" "NSC_FIXTURE_ID=\"${id}\""
    "NSC_FIXTURE_NAME=\"${title}\"" "NSC_FIXTURE_SHORT=\"${short}\"" NSC_FIXTURE_COLOUR=${colour})
  target_link_libraries(${name} PRIVATE ${CMAKE_DL_LIBS})
  add_dependencies(${name} ${base})
  set_target_properties(${name} PROPERTIES PREFIX "" OUTPUT_NAME ${id}
    LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
endfunction()
_renamed(nsc_fixture_modal2 package_lib_modal modal2 "Modal (loaded)" mdl2 0x001840)
_test_package(modal2 nsc_fixture_modal2)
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
set(_junk_host "")
set(_junk_images "")
foreach(t IN LISTS _ptags)
  list(APPEND _junk_host COMMAND "${AWVA_PACKAGER}" host "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.lib"
       "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json" ${t} "none" "${_pkgdir}/junk.${t}.nscm")
  list(APPEND _junk_images --image "${t}=${_pkgdir}/junk.${t}.nscm")
endforeach()
add_custom_command(OUTPUT "${_pkgdir}/junk.awvapkg"
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_pkgdir}"
  ${_junk_host}
  COMMAND "${AWVA_PACKAGER}" package "${_pkgdir}/junk.awvapkg" ${_junk_images}
          --manifest "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json"
  DEPENDS awva_package_tool "${AWVA_PACKAGER}" "${CMAKE_CURRENT_BINARY_DIR}/fixture_junk.json" VERBATIM) # (written when it changes: its ABI is nsc.h's)
list(APPEND _pkgs "${_pkgdir}/junk.awvapkg")
_renamed(nsc_fixture_renamed package_lib_va loadedva "Loaded VA" ldva 0x103040)
_test_package(loadedva nsc_fixture_renamed)
# the test modules that fault (tests/fault_module/fault_module.c, test_module_faults.cpp): at init,
# in their first block, in their 100th; and va_fault, one with the va's id that faults at init
function(_fault_package name at id)
  add_library(nsc_fixture_${name} SHARED "${PROJECT_SOURCE_DIR}/tests/fault_module/fault_module.c")
  target_include_directories(nsc_fixture_${name} PRIVATE "${AWVA_DIR}/component/include")
  target_compile_definitions(nsc_fixture_${name} PRIVATE FAULT_AT=${at} "FAULT_ID=\"${id}\"")
  set_target_properties(nsc_fixture_${name} PROPERTIES PREFIX "" OUTPUT_NAME ${name}
    LIBRARY_OUTPUT_DIRECTORY "${_pkgdir}/lib" RUNTIME_OUTPUT_DIRECTORY "${_pkgdir}/lib")
  _test_package(${name} nsc_fixture_${name})
  set(_pkgs ${_pkgs} PARENT_SCOPE)
endfunction()
_fault_package(fault_init 0 fault_init)
_fault_package(fault_first 1 fault_first)
_fault_package(fault_later 2 fault_later)
_fault_package(va_fault 0 va)
add_custom_target(virtual_test_packages ALL DEPENDS ${_pkgs})
add_dependencies(striso_virtual_tests virtual_test_packages)
target_compile_definitions(striso_virtual_tests PRIVATE "NSC_PACKAGE_DIR=\"${_pkgdir}\"") # (the tag: test_packages.h)
target_include_directories(striso_virtual_tests PRIVATE "${PROJECT_SOURCE_DIR}/src/synth" "${AWVA_DIR}/component/include")

# --- every engine and preset rendered through the board ----------------------------------------
# virtual.render.<golden name>: the default performance and the key streams (and the two effects
# renders) through the firmware's synth thread, each bit for bit against its host golden. Every
# engine but strisy is a module: its package installed into a slot store (stores/<engine>.store,
# virtual_store: as Striso Live installs it) the board boots on (virtual_render --store), so it
# plays as the board plays it.
add_executable(virtual_store virtual_store.cpp)
target_link_libraries(virtual_store PRIVATE striso_virtual awva_host_options)
set_target_properties(virtual_store PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/..")
if(APPLE)
  target_compile_options(virtual_store PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/../board/sv_macho_sections.h")
endif()
set(_stores "${CMAKE_CURRENT_BINARY_DIR}/stores")
set(_store_files "")
set(_store_names "")
# a universal macOS build: a slot holds a library of one architecture, so each store is made once
# per slice (<name>.store.arm64, <name>.store.x86_64, each by that slice of virtual_store: its own
# image installed), and the tests take their own (store_arch.h)
set(_stores_per_arch OFF)
if(APPLE AND "arm64" IN_LIST CMAKE_OSX_ARCHITECTURES AND "x86_64" IN_LIST CMAKE_OSX_ARCHITECTURES)
  set(_stores_per_arch ON)
endif()
# stores/<name>.store with these engines' packages installed, in order
function(_virtual_store name)
  set(pkgs "")
  foreach(e IN LISTS ARGN)
    list(APPEND pkgs "${_pkgdir}/${e}.awvapkg")
  endforeach()
  set(out "${_stores}/${name}.store")
  if(_stores_per_arch)
    add_custom_command(OUTPUT "${out}.arm64" "${out}.x86_64"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${_stores}"
      COMMAND arch -arm64 "$<TARGET_FILE:virtual_store>" "${out}.arm64" ${pkgs}
      COMMAND arch -x86_64 "$<TARGET_FILE:virtual_store>" "${out}.x86_64" ${pkgs}
      DEPENDS virtual_store striso_virtual ${pkgs} VERBATIM)
    set(_store_files ${_store_files} "${out}.arm64" "${out}.x86_64" PARENT_SCOPE)
  else()
    add_custom_command(OUTPUT "${out}"
      COMMAND "${CMAKE_COMMAND}" -E make_directory "${_stores}"
      COMMAND virtual_store "${out}" ${pkgs}
      DEPENDS virtual_store striso_virtual ${pkgs} VERBATIM)
    set(_store_files ${_store_files} "${out}" PARENT_SCOPE)
  endif()
  set(_store_names ${_store_names} ${name} PARENT_SCOPE)
endfunction()

set(_golden_file "${PROJECT_SOURCE_DIR}/tests/golden/renders.txt")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_golden_file}")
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

set(_entries 0) # the voice entries of the engines rendered: an engine without presets, or one preset
foreach(v strisy ${STRISO_FACTORY_MODULES})
  set(st "")
  if(NOT v STREQUAL "strisy")
    _virtual_store(${v} ${v})
    set(st --store "${_stores}/${v}.store")
  endif()
  set(np "${AWVA_ENGINE_${v}_PRESETS}")
  if(np)
    math(EXPR _entries "${_entries} + ${np}")
    math(EXPR last "${np} - 1")
    set(presets "")
    foreach(p RANGE ${last})
      list(APPEND presets ${p})
    endforeach()
  else()
    math(EXPR _entries "${_entries} + 1")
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
    _virtual_render(render.${tag}.default --voice ${v} ${parg} --perf default ${st})
    foreach(k IN LISTS STRISO_KEY_STREAMS) # the key streams (tools/harness/keys)
      get_filename_component(kn "${k}" NAME_WE)
      _virtual_render(render.${tag}.keys_${kn} --voice ${v} ${parg} --rec "${k}" ${st})
    endforeach()
  endforeach()
endforeach()
_virtual_render(render.strisy.fx --voice strisy --perf default --fx)
_virtual_render(render.va.p5.fx --voice va --preset 5 --perf default --fx --store "${_stores}/va.store")
message(STATUS "virtual board: strisy built in, modules ${STRISO_FACTORY_MODULES}: ${_entries} voice entries rendered")

# voice switching: an engine renders its golden after the board ran another preset or engine in
# the same arenas (engine_init must leave nothing of what ran before), a module after a module
foreach(sw "strisy;-1;va;0" "va;0;va;1" "va;3;va;0" "modal;0;modal;1" "modal;2;ep;0" "bowed;0;bowed;1" "bowed;3;va;0"
           "wind;0;wind;1" "wind;4;brass;0" "ep;0;ep;1" "ep;9;bowed;0" "brass;0;brass;1" "brass;5;wind;0" "va;0;strisy;-1")
  list(GET sw 0 v)
  list(GET sw 1 p)
  list(GET sw 2 fv)
  list(GET sw 3 fp)
  if(p EQUAL -1)
    set(g render.${v}.default)
    set(parg "")
  else()
    set(g render.${v}.p${p}.default)
    set(parg --preset ${p})
  endif()
  set(from ${fv})
  if(NOT fp EQUAL -1)
    set(from ${fv}:${fp})
  endif()
  set(es "")
  foreach(e ${v} ${fv})
    if(NOT e STREQUAL "strisy" AND NOT e IN_LIST es)
      list(APPEND es ${e})
    endif()
  endforeach()
  string(REPLACE ";" "_" sname "${es}")
  if(NOT sname IN_LIST _store_names)
    _virtual_store(${sname} ${es})
  endif()
  set(st --store "${_stores}/${sname}.store")
  string(REPLACE ":" "_p" fname "${from}")
  if(DEFINED "_vgolden_${g}")
    add_test(NAME virtual.switch.${v}.p${p}.from_${fname} COMMAND virtual_render --voice ${v} ${parg} --perf default
      --switch-from ${from} ${st} --expect "${_vgolden_${g}}")
    set_tests_properties(virtual.switch.${v}.p${p}.from_${fname} PROPERTIES LABELS "virtual;virtual_render")
  endif()
endforeach()
# the factory store: the board's install, every module in STRISO_FACTORY_MODULES' order (slots 0..9)
_virtual_store(factory ${STRISO_FACTORY_MODULES})
add_custom_target(virtual_stores ALL DEPENDS ${_store_files})
add_dependencies(striso_virtual_tests virtual_stores)
if(_stores_per_arch)
  target_compile_definitions(striso_virtual_tests PRIVATE STRISO_STORES_PER_ARCH)
  target_compile_definitions(virtual_render PRIVATE STRISO_STORES_PER_ARCH)
endif()
# the board's voice list with the factory store (test_api, test_state): strisy, then every module's
list(LENGTH STRISO_FACTORY_MODULES _engines)
math(EXPR _engines "${_engines} + 1")
target_compile_definitions(striso_virtual_tests PRIVATE AWVA_ENGINE_ENTRIES=${_entries} AWVA_ENGINE_ENGINES=${_engines}
  "STRISO_FACTORY_STORE=\"${_stores}/factory.store\"")

# --- the Rust tools (tools/: the board tool, tools/striso; the harness's analysis) ------------------
# striso_cli: its tests (cargo test): the fake consoles' (the flash's and the install's guards and
# stops, the smoke test, the scanner check, save-touch's config checks) and against this build's
# virtual board (tests/virtual.rs: the reading commands, an install and its verify, a faulted module,
# save-touch through the bootloader's drive, a flash and its health check), on the factory store and
# the packages above. Not under the sanitizers: a program without them can't load their library.
if(NOT STRISO_SANITIZE)
  find_program(STRISO_CLI_CARGO cargo HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
  if(NOT STRISO_CLI_CARGO)
    message(FATAL_ERROR "no cargo: the board tool's tests (tools/striso) need it (rustup.rs)")
  endif()
  set(_factory "${_stores}/factory.store")
  if(_stores_per_arch)
    if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(arm64|aarch64)$")
      string(APPEND _factory ".arm64")
    else()
      string(APPEND _factory ".x86_64")
    endif()
  endif()
  set(_cargo_env "")
  if(DEFINED ENV{STRISO_IN_IMAGE})
    set(_cargo_env "CARGO_HOME=${CMAKE_BINARY_DIR}/cargo-home") # (a container's user may not write the image's)
  endif()
  set(_cli_env "STRISO_VIRTUAL_LIB=$<TARGET_FILE:striso_virtual>" "STRISO_FACTORY_STORE=${_factory}"
    "STRISO_TEST_PACKAGES=${_pkgdir}" STRISO_REQUIRE_VIRTUAL=1 ${_cargo_env})
  # (rustup takes the toolchain of tools/rust-toolchain.toml)
  add_test(NAME striso_cli
    COMMAND "${CMAKE_COMMAND}" -E env ${_cli_env}
            "${STRISO_CLI_CARGO}" test --locked --target-dir "${CMAKE_BINARY_DIR}/striso-cli"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tools/striso")
  set_tests_properties(striso_cli PROPERTIES LABELS "virtual;tools" TIMEOUT 1800)
  # analysis: the harness's measurements (tools/analysis, the same workspace; no board): its
  # commands on synthetic renders and recordings against their goldens. Its own build directory: cargo holds a build directory's lock while its tests run.
  add_test(NAME analysis
    COMMAND "${CMAKE_COMMAND}" -E env ${_cargo_env}
            "${STRISO_CLI_CARGO}" test --locked -p analysis --target-dir "${CMAKE_BINARY_DIR}/analysis"
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/tools/analysis")
  set_tests_properties(analysis PROPERTIES LABELS "tools" TIMEOUT 1200)
endif()
