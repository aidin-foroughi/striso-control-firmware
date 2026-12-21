# One target render on QEMU (ctest target.*, module.*): cmake -DQEMU=<qemu-system-arm> -DELF=<elf>
#   -DOUT=<out.f32> -DPRESET=<n or -1> -DNAME=<test name> -DEXPECT=<hash or missing>
#   [-DPACKAGE=<engine.awvapkg>: ELF is render_module, which loads it] -P run.cmake
# Fails on non-finite output, a peak over 8 or a hash other than EXPECT. With the environment
# variable AWVA_GOLDEN_OUT=<dir> it writes <dir>/<NAME>.hash instead of comparing.
# A module's run (PACKAGE) also fails when its voice switch, the one block in which the synth thread
# switches to the engine (render_module's switch_instr: the regions zeroed, init(), the preset and
# the first block), would take more than 70 % of the board's block budget: 266,666 cycles (480 MHz,
# 32 samples at 57.6 kHz). QEMU counts instructions (-icount shift=0), not cycles: the limit takes
# 1.95 board cycles an instruction (2026-12-21, the board's switch peaks against render_module: wind
# 1.90, reed 2.01), 0.70 * 266,666 / 1.95 = 95,726 instructions. QEMU's instructions understate
# memory-bound work: bowed's switch read about 2.9 board cycles an instruction, not 1.95, so for an
# engine like it the limit is optimistic. This gate catches a gross overrun; the board's
# `striso smoke --switch-all` stays the real check.
get_filename_component(dir "${OUT}" DIRECTORY)
file(MAKE_DIRECTORY "${dir}")
set(args "arg=render_target,arg=${OUT},arg=${PRESET},arg=10")
set(icount "")
if(PACKAGE)
  set(args "arg=render_module,arg=${OUT},arg=${PRESET},arg=10,arg=${PACKAGE}")
  set(icount -icount shift=0) # (SysTick counts instructions: the switch's cost)
endif()
execute_process(
  COMMAND "${QEMU}" -M mps2-an500 -nographic -monitor none -serial none ${icount}
          -semihosting-config "enable=on,target=native,${args}"
          -kernel "${ELF}"
  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc TIMEOUT 900)
if(NOT rc EQUAL 0 OR NOT out MATCHES "hash ([0-9a-f]+) peak ([0-9.]+) nonfinite ([0-9]+)")
  message(FATAL_ERROR "QEMU run failed (${rc}): ${out}${err}")
endif()
set(hash "${CMAKE_MATCH_1}")
set(peak "${CMAKE_MATCH_2}")
set(nonfinite "${CMAKE_MATCH_3}")
message("${NAME}: hash ${hash} peak ${peak} nonfinite ${nonfinite}")
if(NOT nonfinite EQUAL 0)
  message(FATAL_ERROR "${nonfinite} non-finite samples")
endif()
if(peak GREATER 8)
  message(FATAL_ERROR "peak ${peak} over 8")
endif()
if(PACKAGE)
  if(NOT out MATCHES "switch_instr ([0-9]+) ")
    message(FATAL_ERROR "no switch_instr in the module's run: ${out}")
  endif()
  set(sw "${CMAKE_MATCH_1}")
  set(budget 266666) # the board's cycles a block
  set(ratio_x100 195) # the board's cycles per QEMU instruction, measured (x 100)
  math(EXPR cycles "${sw} * ${ratio_x100} / 100")
  math(EXPR pct_x10 "${cycles} * 1000 / ${budget}")
  math(EXPR limit "${budget} * 70 * 100 / (100 * ${ratio_x100})")
  message("${NAME}: voice switch ${sw} instructions, about ${cycles} board cycles (${pct_x10} per mille of the block; limit ${limit} instructions, 70 %)")
  if(sw GREATER limit)
    message(FATAL_ERROR "voice switch ${sw} instructions, about ${cycles} board cycles at 1.95 an instruction: over 70 % of the board's ${budget}-cycle block (limit ${limit} instructions)")
  endif()
endif()
if(DEFINED ENV{AWVA_GOLDEN_OUT} AND NOT "$ENV{AWVA_GOLDEN_OUT}" STREQUAL "")
  file(WRITE "$ENV{AWVA_GOLDEN_OUT}/${NAME}.hash" "${NAME} ${hash}\n")
elseif(NOT hash STREQUAL EXPECT)
  message(FATAL_ERROR "target render hash ${hash}, expected ${EXPECT} (the board's arithmetic changed)")
endif()
