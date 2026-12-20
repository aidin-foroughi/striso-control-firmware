# The master effects (awva's rust/awva-fx, its C ABI component/include/awva_fx.h) for the board:
# the crate built by cargo for the board's CPU (awva/rust/.cargo/config.toml: thumbv7em-none-eabi,
# cortex-m7, softfp: floats in core registers, the FPU inside functions; the toolchain awva pins),
# feature board (the C ABI and a panic handler that traps). The firmware links the crate's own
# object out of cargo's static library (awva_fx_object.cmake: not Rust's compiler_builtins, whose
# software math would stand in for newlib's). Included by StrisoFirmware.cmake (the firmware and
# its target renders).
#   awva_fx     the object (an imported object library; cargo runs at every build and skips what
#               is up to date)
find_program(STRISO_CARGO cargo HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/.cargo/bin")
if(NOT STRISO_CARGO)
  message(FATAL_ERROR "no cargo: awva's master effects (Rust) are built with it (the build image has it)")
endif()
set(_fx_dir "${CMAKE_BINARY_DIR}/cargo")
set(_fx_lib "${_fx_dir}/thumbv7em-none-eabi/release/libawva_fx.a")
set(_fx_obj "${CMAKE_BINARY_DIR}/awva_fx/awva_fx.o")
# (its own home in the build: a container's user may not write the image's)
add_custom_target(awva_fx_build
  COMMAND "${CMAKE_COMMAND}" -E env "CARGO_HOME=${CMAKE_BINARY_DIR}/cargo-home"
          "${STRISO_CARGO}" rustc --quiet --release --locked --offline -p awva-fx --target thumbv7em-none-eabi
          --features board --crate-type staticlib --target-dir "${_fx_dir}" -j 4
  COMMAND "${CMAKE_COMMAND}" "-DAR=${CMAKE_AR}" "-DLIB=${_fx_lib}" "-DOUT=${_fx_obj}"
          -P "${CMAKE_CURRENT_LIST_DIR}/awva_fx_object.cmake"
  WORKING_DIRECTORY "${AWVA_DIR}/rust"
  BYPRODUCTS "${_fx_lib}" "${_fx_obj}"
  COMMENT "the master effects (awva-fx, Rust)" VERBATIM)
add_library(awva_fx OBJECT IMPORTED GLOBAL)
set_target_properties(awva_fx PROPERTIES IMPORTED_OBJECTS "${_fx_obj}")
add_dependencies(awva_fx awva_fx_build)
