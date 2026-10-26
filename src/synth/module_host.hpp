// The engine-module slot store of this build (module_store.hpp): its storage and the image it
// takes. A build with SYNTH_MODULE_STORE has one: the virtual board (a file,
// virtual/board/module_store_host.cpp); the board gets it with its bank-2 flash driver (step M4 of
// research/board_engine_modules.md). The console (Stci, Stco, Stcz) and the synth's engine list
// (the slots' modules, after the compiled-in engines) use it.
#pragma once

#include "module_store.hpp"

namespace modules {

// the board's arenas for a module's regions (research/board_engine_modules.md §2.2, decision D2):
// today's largest module's, rounded up (state 49 KB: the shim's State, mostly its MIDI side; fast
// 100 KB: bowed; large 160 KB: reed), and the synth thread's stack to spare for a module (the 4 KB
// synth stack less the host's own frame)
// (D2, decided: the state arena becomes 24 KB when the awva pin has the board's MIDI sizes, 256 /
// 16 / 256: the largest module's state is then 21.7 KB; at today's pin's sizes it is 49.6 KB.)
// tools/module/nsc_pack.py reads these four lines: a module over them fails its build.
constexpr uint32_t kStateArena = 64 * 1024, kFastArena = 100 * 1024, kLargeArena = 160 * 1024;
constexpr uint32_t kStackSpare = 3200;

Storage& storage();
const nscpkg::Target& target();

} // namespace modules
