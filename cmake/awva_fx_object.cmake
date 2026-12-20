# cmake -DAR=<ar> -DLIB=<libawva_fx.a> -DOUT=<awva_fx.o> -P awva_fx_object.cmake: the crate's own
# object out of cargo's static library (cmake/AwvaFx.cmake). The library also carries Rust's
# compiler_builtins, whose C symbols (sqrtf, powf, the __aeabi_ float helpers in software) would
# otherwise stand in for newlib's and libgcc's for the firmware's own C code: the crate's object
# alone needs only newlib's memory helpers.
execute_process(COMMAND "${AR}" t "${LIB}" OUTPUT_VARIABLE members RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "${AR} t ${LIB} failed")
endif()
string(REGEX MATCHALL "awva_fx-[^\n]*\\.o" own "${members}")
list(LENGTH own n)
if(NOT n EQUAL 1)
  message(FATAL_ERROR "${LIB}: not one awva_fx object in it (${own})")
endif()
get_filename_component(dir "${OUT}" DIRECTORY)
file(MAKE_DIRECTORY "${dir}/extract")
execute_process(COMMAND "${AR}" x "${LIB}" "${own}" WORKING_DIRECTORY "${dir}/extract" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "${AR} x ${LIB} ${own} failed")
endif()
file(COPY_FILE "${dir}/extract/${own}" "${OUT}" ONLY_IF_DIFFERENT)
file(REMOVE_RECURSE "${dir}/extract")
