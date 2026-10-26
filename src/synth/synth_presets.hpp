// The synth's side of the sound presets (src/app/presets.cpp, doc/preset_store.md): the voice
// entries as preset ids, a voice's values as a preset, a preset loaded onto its engine. Called on
// the main thread; synth_strisy.cpp has them (the Faust synth: none of it).
//
// Ids: a user preset is 1..0x7fff (the store's); a factory preset (a voice entry: an engine's
// preset, or an engine without presets) is 0x8000 + 256 x its engine number + its preset number.
#pragma once

#include <cstdint>

#include "awva/preset.h"

namespace synth_presets {

inline constexpr uint16_t kFactory = 0x8000;

// voice entry n's id, the entry of a factory id (-1: none)
[[nodiscard]] uint16_t factory_id(int n);
[[nodiscard]] int entry_of(uint16_t id);
// an engine of this board by id
[[nodiscard]] bool engine_known(const char* id);
// a factory preset's text: a compiled-in engine's file as compiled in, a loaded engine's as its
// component saves it at that preset (nullptr: an engine without presets)
[[nodiscard]] const char* factory_text(uint16_t id);

// voice entry n's values now, as preset p: the engine's id and parameter schema hash, its preset's
// heroes, every parameter by name (title, version and description left as p had them). False
// while n isn't the running voice yet (a switch under way) or for the Faust synth.
[[nodiscard]] bool save(int n, awva::preset::Preset& p);

// p (read from text) onto the board: the first entry of p's engine from a clean start, then p's
// values by name (awva/preset.h resolve: out of range clamped, unknown names skipped, the ones p
// lacks as that entry has them; a loaded engine takes the text itself, its component's
// load_preset, the same rules). In the synth thread at the next block; the voice keeps p's heroes
// (StcH, a save) until the next switch. r: what resolve did; *entry: the voice.
// 0 queued, -1 no such engine (r.refused), -2 busy (the last load not taken yet)
[[nodiscard]] int load(const awva::preset::Preset& p, const char* text, uint32_t length, awva::preset::Resolved& r, int* entry);

} // namespace synth_presets
