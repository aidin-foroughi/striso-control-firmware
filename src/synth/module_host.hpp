// The board's limits for an engine, and the engine-module slot store of this build
// (module_store.hpp): its storage and the image it takes.
//
// The limits are the synth's arenas (synth_strisy.cpp): every engine runs in them, the one built
// in as every module: one place for an engine on the board, whatever it is. The console reports them
// (Stco's first line, "slot limits ..."), so a packager or a host reads them from the board
// instead of copying them; awva's packager (awva-package module --limits) reads them from
// board_limits.hpp in the firmware's own module build (tools/target_render/modules.cmake): a
// module over them fails its build. Every engine on the board is an embedded component (no MIDI side, no preset files: the C++
// shim's, nsc/shim.h, and an awva module's AWVA_COMPONENT_EMBEDDED profile).
//   kStateArena  the hot region (DTCM): the largest is the built-in strisy's, 19.4 KB (a module's:
//                1-10 KB)
//   kFastArena   the stream region (AHB SRAM1/2): bowed's 100 KB
//   kLargeArena  the bulk region (AXI SRAM): reed's 160 KB; it also takes an install's image while
//                it comes and stages a slot's neighbours while their sector is erased
//                (module_store.hpp EraseGuard)
//   kStackSpare  the synth thread's stack an engine's call may take: its 4 KB less the host's own
//                deepest frame and the margin, as the stack check measures them
//                (cmake/firmware_checks.cmake); a module's deepest call takes 0.1-0.7 KB
//   kSlotImage   the image a slot holds: kSlotBytes less its trailer (module_store.hpp)
#pragma once

#include "board_limits.hpp"
#include "module_store.hpp"

namespace modules {

// The board's slots: 15, three to each of bank 2's sectors 2..6, of
// 43,680 bytes (a whole number of flash words, 3 to a 128 KB sector less 32 bytes). An embedded
// engine's image (an awva module's embedded profile) is 4-31 KB; the slot's last kFaultAt bytes
// are its trailer (module_store.hpp).
constexpr uint32_t kSlotBytes = 43680;
constexpr int kSlotsPerSector = 3, kFirstSector = 2;
static_assert(kSlotBytes % kWord == 0 && kSlotsPerSector * kSlotBytes <= 128 * 1024 && kSlots % kSlotsPerSector == 0,
    "whole flash words, three to a sector, whole sectors");

#ifndef STRISO_VIRTUAL_BUILD
constexpr uint32_t kStateArena = board::kStateArena, kFastArena = board::kFastArena, kLargeArena = board::kLargeArena;
#else
// The virtual board runs awva's PC libraries, whose delay lines are sized for 96 kHz (awva-dsp's
// DELAY_RATE without its feature board, which the board's modules are built with): twice the
// board's stream and bulk
constexpr uint32_t kStateArena = board::kStateArena, kFastArena = 2 * board::kFastArena, kLargeArena = 2 * board::kLargeArena;
#endif
constexpr uint32_t kStackSpare = board::kStackSpare;
constexpr uint32_t kSlotImage = board::kSlotImage;
static_assert(kSlotImage == kSlotBytes - kFaultAt, "a slot's image: the slot less its trailer");
static_assert(kLargeArena >= kSlotImage + (kSlotsPerSector - 1) * kSlotBytes, "the bulk arena takes an install's image and stages a sector's other slots");
// the board's image section in a package (nscpkg::Target tag)
constexpr const char* kBoardTag = "armv7em-fpv5-d16-softfp";

// the slots' storage and the image this board takes (the board: module_image.cpp; the virtual
// board: virtual/board/module_store_host.cpp)
Storage& storage();
const nscpkg::Target& target();
// what an erase and an install need from the synth (the board and Virtual: synth_strisy.cpp, the
// engines held silent, the bulk arena the buffer, the slot's engine retired until the next start)
EraseGuard& erase_guard();
// an install's buffer where the bulk arena is too small for it: Virtual's (its images are PC
// libraries, up to a slot's 16 MB: module_store_host.cpp); the board's images fit the arena
// (nullptr: module_image.cpp)
uint8_t* install_buffer(uint32_t bytes);

} // namespace modules
