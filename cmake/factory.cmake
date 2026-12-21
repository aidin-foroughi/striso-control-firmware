# The board's factory install: the awva engines it has as modules, in the order an install puts them
# into an empty board's slots (and so the voice list's, after the built-in strisy). The one list:
# the board's packages' order.txt (tools/target_render/modules.cmake, read by striso install-modules)
# and Virtual's factory store are made from it. Every id must be one of awva's engines
# (AWVA_RUST_ENGINES, awva/rust/awva_rust.cmake): an engine awva renames or drops fails the configure.
set(STRISO_FACTORY_MODULES va modal bowed wind ep brass accordion clarinet reed sine)
if(NOT DEFINED AWVA_RUST_ENGINES)
  message(FATAL_ERROR "cmake/factory.cmake: include it after awva's engines are known (AWVA_RUST_ENGINES)")
endif()
foreach(_v IN LISTS STRISO_FACTORY_MODULES)
  if(NOT _v IN_LIST AWVA_RUST_ENGINES)
    message(FATAL_ERROR "cmake/factory.cmake: '${_v}' is not one of awva's engines (${AWVA_RUST_ENGINES})")
  endif()
endforeach()
