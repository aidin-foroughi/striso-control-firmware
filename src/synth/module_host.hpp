// The board's limits for an engine, and the engine-module slot store of this build
// (module_store.hpp): its storage and the image it takes.
//
// The limits are the synth's arenas (synth_strisy.cpp): every engine runs in them, the one built
// in as every module (research/board_engine_modules.md §2.2, decision D2). The console reports them
// (Stco's first line, "slot limits ..."), so a packager or a host reads them from the board
// instead of copying them; awva's component/tools/nsc_pack.py --limits reads these four lines in
// the firmware's own module build (tools/target_render/modules.cmake): a module over them fails its
// build.
//   kStateArena  the hot region (DTCM): the largest is the built-in strisy's, its engine with the
//                component shim's MIDI side at the board's sizes (256 / 16 / 256): 33.4 KB
//   kFastArena   the stream region (AHB SRAM1/2): bowed's 100 KB
//   kLargeArena  the bulk region (AXI SRAM): reed's 160 KB
//   kStackSpare  the synth thread's stack an engine's call may take (load_preset's included): its
//                8 KB less the host's own deepest frame and the margin, as the stack check
//                measures them (cmake/firmware_checks.cmake)
#pragma once

#include "module_store.hpp"

namespace modules {

constexpr uint32_t kStateArena = 34 * 1024, kFastArena = 100 * 1024, kLargeArena = 160 * 1024;
constexpr uint32_t kStackSpare = 6400;
// the board's image section in a package (nscpkg::Target tag)
constexpr const char* kBoardTag = "armv7em-fpv5-d16-softfp";

// the slots' storage and the image this board takes (the board: module_image.cpp; the virtual
// board: virtual/board/module_store_host.cpp)
Storage& storage();
const nscpkg::Target& target();

} // namespace modules
