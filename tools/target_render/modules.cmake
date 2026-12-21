# Engine modules for the board (research/board_engine_modules.md §1.4, M1), and their gate: every
# awva engine (Rust) built as a board module by cargo with its board target
# (awva/rust/.cargo/config.toml), linked by tools/module/module.ld (non-PIC, linked at 0, no
# writable data; its addresses Thumb-2 MOVW/MOVT pairs and words, which the loader relocates:
# nsc/package.h), packaged (awva's packager awva-package, rust/awva-package), then installed into a slot by the
# firmware's installer, opened in place by its loader at boot and rendered on QEMU by
# render_module.cpp. ctest -L target_module: each render must be its golden
# (tests/golden/target_renders.txt, target.<engine>...), bit for bit: its PC render (Rust never
# contracts a multiply-add, so the board's arithmetic is the PC's: awva's golden.<engine>.default).
# Included by tools/target_render/CMakeLists.txt (preset firmware). strisy is not a module: it
# stays compiled into the firmware.
#   nsc_module_<v>         build/firmware/modules/<v>.elf, <v>.nscm (the board image), <v>.awvapkg
#   target_render_module   the QEMU installer, loader and renderer
#   target_modules         all of them (also part of target_renders)

set(_mdir "${PROJECT_SOURCE_DIR}/tools/module")
# the image room module.ld links into is a slot's (module_host.hpp kSlotImage): an image over it
# fails its link, not its install
file(STRINGS "${_mdir}/module.ld" _ld_len REGEX "IMAGE \\(rx\\).*LENGTH = [0-9]+")
file(STRINGS "${PROJECT_SOURCE_DIR}/src/synth/module_host.hpp" _slot_image REGEX "constexpr uint32_t kSlotImage = [0-9]+")
string(REGEX REPLACE ".*LENGTH = ([0-9]+).*" "\\1" _ld_len "${_ld_len}")
string(REGEX REPLACE ".*kSlotImage = ([0-9]+).*" "\\1" _slot_image "${_slot_image}")
if(NOT _ld_len OR NOT _ld_len STREQUAL _slot_image)
  message(FATAL_ERROR "tools/module/module.ld's IMAGE LENGTH (${_ld_len}) is not module_host.hpp's kSlotImage (${_slot_image})")
endif()
# the packager (awva's awva_package_tool: rust/awva-package, built by cargo with the modules' own
# home in the build: a container's user may not write the image's)
set(AWVA_CARGO_ENV "CARGO_HOME=${CMAKE_BINARY_DIR}/cargo-home")
awva_package_tool()
set(_mout "${CMAKE_BINARY_DIR}/modules")
file(MAKE_DIRECTORY "${_mout}")

# the version a module reports (nsc_desc.version): awva's (its tools/commit.cmake: AWVA_VERSION when
# given, as from inside Docker a worktree's submodule has no reachable .git; else git describe of
# the awva submodule)
awva_commit(_ _mver)

set(_modules "")
set(_module_engines "")

# the engines in Rust (awva/rust: AWVA_RUST_ENGINES): each crate as a staticlib for the board, with
# the toolchain awva pins (rust-toolchain.toml, cargo run in awva/rust), linked by module.ld with
# the toolchain's GNU ld as the C++ modules are, packed the same way
if(AWVA_RUST_ENGINES)
  find_program(STRISO_CARGO cargo HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin")
  if(NOT STRISO_CARGO)
    message(FATAL_ERROR "no cargo: awva's engines in Rust (${AWVA_RUST_ENGINES}) are built with it (the build image has it)")
  endif()
  set(_cargo "${CMAKE_BINARY_DIR}/cargo")
  foreach(v IN LISTS AWVA_RUST_ENGINES)
    set(_features module)
    if(NOT STRISO_PARAM_TEXT)
      set(_features module,no-param-text)
    endif()
    set(_lib "${_cargo}/thumbv7em-none-eabi/release/libawva_${v}.a")
    # (cargo every build: it knows what changed; its own home in the build: a container's user may
    # not write the image's)
    add_custom_target(nsc_module_${v}
      COMMAND "${CMAKE_COMMAND}" -E env "AWVA_VERSION=${_mver}" ${AWVA_CARGO_ENV}
              "${STRISO_CARGO}" rustc --quiet --release --locked --offline -p awva-${v} --target thumbv7em-none-eabi
              --features ${_features} --crate-type staticlib --target-dir "${_cargo}" -j 4
      COMMAND "${CMAKE_C_COMPILER}" ${_mcflags} -nostartfiles -nostdlib -static -Wl,-q -Wl,--gc-sections
              -Wl,--undefined=nsc_entry "-T${_mdir}/module.ld" -Wl,--no-warn-rwx-segments -o "${_mout}/${v}.elf"
              -Wl,--start-group "${_lib}" -Wl,--end-group
      COMMAND "${AWVA_PACKAGER}" module "${_mout}/${v}.elf" "${_mout}/${v}.nscm"
              --objdump "${CMAKE_OBJDUMP}" --stackcheck "${STRISO_STACKCHECK}" --python "${Python3_EXECUTABLE}"
              --limits "${PROJECT_SOURCE_DIR}/src/synth/module_host.hpp"
      COMMAND "${AWVA_PACKAGER}" package "${_mout}/${v}.awvapkg" --image "armv7em-fpv5-d16-softfp=${_mout}/${v}.nscm"
      WORKING_DIRECTORY "${AWVA_DIR}/rust"
      BYPRODUCTS "${_lib}" "${_mout}/${v}.elf" "${_mout}/${v}.nscm" "${_mout}/${v}.awvapkg"
      COMMENT "the ${v} module (Rust)" VERBATIM)
    add_dependencies(nsc_module_${v} awva_package_tool)
    list(APPEND _modules nsc_module_${v})
    list(APPEND _module_engines ${v})
  endforeach()
endif()

# the test modules that fault (tests/fault_module/fault_module.c, C: a module's rules as the Rust
# ones, module.ld): fault_init, fault_first, fault_later, fault_hang, fault_stack (FAULT_AT 0..4), for
# the fault test below; and fault_irq_hang (FAULT_AT 5: the interrupts off, a hang only the watchdog
# ends), for the board's check only (research: the flash plan's hardware checks), never on QEMU
set(_fault_src "${PROJECT_SOURCE_DIR}/tests/fault_module/fault_module.c")
set(_fault_modules "")
set(_fault_packages "")
set(_fault_at 0)
foreach(f init first later hang stack irq_hang)
  set(_fe "${_mout}/fault_${f}.elf")
  add_custom_command(OUTPUT "${_mout}/fault_${f}.awvapkg"
    COMMAND "${CMAKE_C_COMPILER}" ${_mcflags} ${_fpu} -Os -std=gnu17 -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns
            -mword-relocations -ffunction-sections -fdata-sections "-I${AWVA_DIR}/component/include"
            -DFAULT_AT=${_fault_at} "-DFAULT_ID=\"fault_${f}\"" -nostartfiles -nostdlib -static -Wl,-q -Wl,--gc-sections
            -Wl,--undefined=nsc_entry "-T${_mdir}/module.ld" -Wl,--no-warn-rwx-segments -o "${_fe}" "${_fault_src}"
    COMMAND "${AWVA_PACKAGER}" module "${_fe}" "${_mout}/fault_${f}.nscm"
            --objdump "${CMAKE_OBJDUMP}" --stackcheck "${STRISO_STACKCHECK}" --python "${Python3_EXECUTABLE}"
            --limits "${PROJECT_SOURCE_DIR}/src/synth/module_host.hpp"
    COMMAND "${AWVA_PACKAGER}" package "${_mout}/fault_${f}.awvapkg" --image "armv7em-fpv5-d16-softfp=${_mout}/fault_${f}.nscm"
    DEPENDS "${_fault_src}" "${_mdir}/module.ld" awva_package_tool "${AWVA_PACKAGER}"
    BYPRODUCTS "${_fe}" "${_mout}/fault_${f}.nscm"
    COMMENT "the fault_${f} test module" VERBATIM)
  list(APPEND _fault_packages "${_mout}/fault_${f}.awvapkg")
  math(EXPR _fault_at "${_fault_at} + 1")
endforeach()
add_custom_target(nsc_fault_modules DEPENDS ${_fault_packages})
list(REMOVE_ITEM _fault_packages "${_mout}/fault_irq_hang.awvapkg") # (the QEMU test's: the others)
list(APPEND _modules nsc_fault_modules)

# the installer, loader and renderer: no engine compiled in, the firmware's own installer and
# loader (src/synth/module_store.cpp, module_loader.cpp) over slots in RAM
add_executable(target_render_module "${_dir}/render_module.cpp" "${_dir}/startup.c"
  "${PROJECT_SOURCE_DIR}/src/synth/module_store.cpp" "${PROJECT_SOURCE_DIR}/src/synth/module_loader.cpp"
  "${PROJECT_SOURCE_DIR}/src/synth/module_fault.cpp")
target_include_directories(target_render_module PRIVATE ${STRISO_DSP_INCLUDE_DIRS} "${AWVA_HARNESS_DIR}"
  "${PROJECT_SOURCE_DIR}/tools/harness" "${PROJECT_SOURCE_DIR}/src/synth")
target_compile_options(target_render_module PRIVATE ${_tr_flags})
target_link_options(target_render_module PRIVATE ${_mcflags} ${_opt_synth} --specs=rdimon.specs -nostartfiles
  "-T${_dir}/target.ld" -Wl,--gc-sections
  $<$<VERSION_GREATER_EQUAL:${CMAKE_C_COMPILER_VERSION},12>:-Wl,--no-warn-rwx-segments>)
set_target_properties(target_render_module PROPERTIES LINKER_LANGUAGE CXX SUFFIX ".elf"
  LINK_DEPENDS "${_dir}/target.ld" EXCLUDE_FROM_ALL ON)
# a module's fault on the board's CPU (src/synth/module_fault.hpp): the fault test, with the board's
# fault handlers (module_fault_cm7.cpp)
add_executable(target_module_fault "${_dir}/module_fault.cpp" "${_dir}/startup.c"
  "${PROJECT_SOURCE_DIR}/src/synth/module_store.cpp" "${PROJECT_SOURCE_DIR}/src/synth/module_loader.cpp"
  "${PROJECT_SOURCE_DIR}/src/synth/module_fault.cpp" "${PROJECT_SOURCE_DIR}/src/synth/module_fault_cm7.cpp")
target_include_directories(target_module_fault PRIVATE ${STRISO_DSP_INCLUDE_DIRS} "${PROJECT_SOURCE_DIR}/src/synth")
target_compile_options(target_module_fault PRIVATE ${_tr_flags})
target_link_options(target_module_fault PRIVATE ${_mcflags} ${_opt_synth} --specs=rdimon.specs -nostartfiles
  "-T${_dir}/target.ld" -Wl,--gc-sections
  $<$<VERSION_GREATER_EQUAL:${CMAKE_C_COMPILER_VERSION},12>:-Wl,--no-warn-rwx-segments>)
set_target_properties(target_module_fault PROPERTIES LINKER_LANGUAGE CXX SUFFIX ".elf"
  LINK_DEPENDS "${_dir}/target.ld" EXCLUDE_FROM_ALL ON)

add_custom_target(target_modules DEPENDS target_render_module target_module_fault ${_modules})
list(APPEND _targets target_modules)

# the gate's tests: one per golden of the engine (after the target renders' golden table is read);
# and the fault test (with the sine module as the one that plays)
function(striso_module_tests)
  if("sine" IN_LIST _module_engines)
    set(_fargs "arg=module_fault,arg=${_mout}/sine.awvapkg")
    foreach(p IN LISTS _fault_packages)
      string(APPEND _fargs ",arg=${p}")
    endforeach()
    add_test(NAME module.fault COMMAND "${QEMU_SYSTEM_ARM}" -M mps2-an500 -nographic -monitor none -serial none
      -semihosting-config "enable=on,target=native,${_fargs}" -kernel "$<TARGET_FILE:target_module_fault>")
    set_tests_properties(module.fault PROPERTIES LABELS "target_module" TIMEOUT 900
      PASS_REGULAR_EXPRESSION "module fault: PASS" FAIL_REGULAR_EXPRESSION "module fault: FAIL")
  endif()
  foreach(v IN LISTS _module_engines)
    set(np "${AWVA_ENGINE_${v}_PRESETS}")
    set(presets -1)
    if(np)
      math(EXPR last "${np} - 1")
      set(presets "")
      foreach(p RANGE ${last})
        list(APPEND presets ${p})
      endforeach()
    endif()
    foreach(p IN LISTS presets)
      if(p EQUAL -1)
        set(golden "target.${v}.default")
        set(name "module.${v}.default")
      else()
        set(golden "target.${v}.p${p}.default")
        set(name "module.${v}.p${p}.default")
      endif()
      set(expect "missing")
      if(DEFINED "_tgolden_${golden}")
        set(expect "${_tgolden_${golden}}")
      endif()
      # an engine has no other render on the board: its module's render writes its golden (label
      # target_render too: update_goldens.sh)
      set(label "target_module;target_render")
      set(gname "${golden}")
      add_test(NAME ${name} COMMAND "${CMAKE_COMMAND}" "-DQEMU=${QEMU_SYSTEM_ARM}"
        "-DELF=$<TARGET_FILE:target_render_module>" "-DPACKAGE=${_mout}/${v}.awvapkg"
        "-DOUT=${CMAKE_BINARY_DIR}/target_renders/${name}.f32" "-DPRESET=${p}" "-DNAME=${gname}"
        "-DEXPECT=${expect}" -P "${_dir}/run.cmake")
      set_tests_properties(${name} PROPERTIES LABELS "${label}")
    endforeach()
  endforeach()
endfunction()
