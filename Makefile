##############################################################################
# Thin wrapper around the CMake build (CMakeLists.txt, CMakePresets.json; see README "Building").
# Needs cmake >= 3.25, ninja and the arm-none-eabi toolchain on PATH (tools/build.sh builds in
# Docker instead and needs neither).
#
#   make                                                         firmware: build/firmware/*.uf2
#   make test                                                    host unit tests (ctest)
#   make clean | version
#   make gdb | gdb_bmp | openocd                                 debugging (an ST-Link or a Black Magic Probe)
# Flashing is the board tool's (striso flash <uf2>: tools/striso, with its backup and version checks).
#
# Every run configures from its arguments, so an option left out goes back to its default.
##############################################################################

PRESET       ?= firmware
BUILDDIR     := build/$(PRESET)
PROJECT      := striso_control
ELF          := $(BUILDDIR)/$(PROJECT).elf
CMAKE_ARGS   ?=

.PHONY: firmware configure test clean version gdb gdb_bmp openocd

firmware: configure
	cmake --build --preset $(PRESET)

configure:
	cmake --preset $(PRESET) $(CMAKE_ARGS)

test:
	cmake --preset host && cmake --build --preset host && ctest --preset host

clean:
	rm -rf $(BUILDDIR)

version: configure
	@grep -o '"[^"]*"' $(BUILDDIR)/generated/fwversion.h 2>/dev/null || cmake --build --preset $(PRESET) --target striso_fwversion

# Launch GDB via openocd debugger
gdb:
	gdb-multiarch $(ELF) -ex "tar extended-remote | openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c \"stm32h7x.cpu configure -rtos auto; gdb_port pipe; log_output openocd.log\""

gdb_bmp:
	gdb-multiarch $(ELF) \
		-ex "target extended-remote /dev/ttyACM0" \
		-ex "monitor swdp_scan" \
		-ex "attach 1"

# Start GDB server for external use (e.g. Eclipse)
openocd:
	openocd -f interface/stlink.cfg -f target/stm32h7x.cfg -c "stm32h7x.cpu configure -rtos auto;"
