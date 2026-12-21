# The board's factory install: awva's engines as modules, in slot order (slots 0..9 of an empty
# board, after the built-in strisy in the voice list). The one list of awva engine ids in the
# firmware: Virtual's factory store (virtual/tests) and its tests take it. An id awva doesn't have
# (an engine renamed or removed) fails the configure, never a voice that quietly goes missing.
# Included after dsp/ (AWVA_RUST_ENGINES: awva's engines).
set(STRISO_FACTORY_MODULES va modal bowed wind ep brass accordion clarinet reed sine)
foreach(v IN LISTS STRISO_FACTORY_MODULES)
  if(NOT v IN_LIST AWVA_RUST_ENGINES)
    message(FATAL_ERROR "cmake/factory.cmake: the factory install names ${v}, which awva doesn't have (its engines: ${AWVA_RUST_ENGINES})")
  endif()
endforeach()
