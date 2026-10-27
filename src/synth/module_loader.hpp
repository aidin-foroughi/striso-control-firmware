// The engines the synth loads from its engine-module slots (module_store.hpp), next to the one it
// has built in: every engine, built in or loaded, is an engine component (awva's nsc/nsc.h) and
// the synth (synth_strisy.cpp) plays every one of them the same way, through its
// `const nsc_component*`. This is the loader's side: which slots' modules run, and why the others
// don't.
//
// At the synth's first look (its voice list, at boot) load_all() inspects every slot
// (module_store.cpp inspect(): the checks of research/board_engine_modules.md §4.4) and opens the
// image of each one that passes (open_image: the board runs it in place from its flash slot, the
// virtual board hands this PC's library to the OS loader); the component it gives must be the one
// its module header describes. Each slot with a module has an outcome: its component, or the one
// reason it doesn't run (Stce: synth_engines_report).
#pragma once

#include <stdint.h>

#include "nsc/nsc.h"
#include "nsc/package.h"

namespace modules {

struct Outcome {
	int slot = 0;
	const nsc_component* c = nullptr; // loaded; else reason (and detail) say why not
	const char* reason = nullptr;
	nscpkg::Reason detail;
};

// every slot's module, loaded where it may run (once: later calls return the same); the outcomes
// in slot order
int load_all();
int outcome_count();
const Outcome& outcome(int i);
// every loaded module closed (the virtual board's, when it is destroyed); the next load_all()
// looks again
void unload_all();

// --- per target (the board: module_image.cpp; the virtual board: virtual/board/module_image_host.cpp)
// slot k's image (its module header h) opened to run: its entry, nullptr when it can't be (o.reason
// and o.detail say why)
nsc_entry_fn open_image(int slot, const nscpkg::ModuleHeader& h, Outcome& o);
void close_image(int slot);
// a loaded module's factory preset `preset` as text, nullptr: none
const char* factory_text(int slot, int preset);

} // namespace modules
