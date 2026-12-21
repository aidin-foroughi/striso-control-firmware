/**
 * Copyright (C) 2019 Piers Titus van der Torren
 *
 * This file is part of Striso Control.
 *
 * Striso Control is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * Striso Control is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
 * A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * Striso Control. If not, see <http://www.gnu.org/licenses/>.
 */

// The synth thread.
//
// Every engine is an engine component (awva's nsc/nsc.h): the one built into the image, strisy,
// through the component shim (nsc/shim.h), and the engine-module slots' (module_loader.hpp: every
// awva engine, striso install-modules), loaded at boot. This file is
// their host on the board, one path for all: it places the running engine's regions in the
// board's arenas, maps the keys' signals (synth_interface) to the engines' controls in one place
// (controls_vc, controls_g) and plays the engine through its `const nsc_component*`
// (process_voices). The voice list (USB console 'v') has every engine's entries; one is selected
// with synth_select_voice() (StcW and two bytes, or 0x80 + n).

extern "C" {
#include "ch.h"
#include "hal.h"
#include "synth.h"
#include "usb_audio.h"
}

// per-section cycle counts for the 'P' console command (see synth_profile_print)
static volatile uint32_t prof[8];
static uint32_t prof_t;
static volatile uint32_t prof_blocks;
#define STRISY_PROF_START() (prof_t = DWT->CYCCNT)
#define STRISY_PROF_MARK(k) \
	do { \
		uint32_t t_ = DWT->CYCCNT; \
		prof[k] += t_ - prof_t; \
		prof_t = t_; \
	} while (0)

#include "awva_fx.h"
#include "nsc/shim.h"
// the engine built into this firmware image, strisy, as an engine component (nsc/shim.h: its
// parameters' declared defaults are its table's def). Every other engine is a module in a slot
// (awva's engines, Rust: module_loader.hpp), listed after it.
#include "striso_dsp/engines/strisy.h"
#include "chprintf.h"
#include "module_fault.hpp"
#include "module_host.hpp"
#include "module_loader.hpp"
#include "synth_presets.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace E = awva::engines;

// full scale of the codec's 24 bit samples, and the volume smoothing (one pole per block)
static constexpr int32_t MAX_VAL = 1 << 23;
static constexpr float VOLUME_FILTER = 0.99f;

static_assert(CHANNEL_BUFFER_SIZE == NSC_BLOCK, "engine block size must match the codec buffer");
static_assert(CHANNEL_BUFFER_SIZE == AWVA_FX_BLOCK, "the effects' block (awva_fx_process's frames) must match the codec buffer");
static_assert(sizeof(nsc_voice) == sizeof(awva::NoteControls) && sizeof(nsc_globals) == sizeof(awva::InstrumentControls),
    "the board's voice controls are the component ABI's");

// ---------------------------------------------------------------------------------------------
// The engines. Every one is an engine component (nsc/nsc.h), the one built in as every loaded
// one (module_loader.hpp): the synth plays them all through their `const nsc_component*`, and
// nothing below knows which is which. The built-in engines are registered first (their entry has
// nsc_entry()'s shape), then the slots' modules.

// Where the running engine lives: its three regions in the board's arenas (module_host.hpp: the
// limits every engine, built in or loaded, fits): hot in DTCM (zero wait state, not shared with
// DMA), stream in AHB SRAM1/2 (ram1), bulk in AXI SRAM (.bss). Only one engine runs at a time: a
// switch zeroes the new engine's share of each (the ABI's zero-filled regions) and runs its init().
template <uint32_t N> struct alignas(64) Arena {
	std::byte bytes[N];
};
static Arena<modules::kStateArena> engine_hot __attribute__((section(".ram5_clear")));
static Arena<modules::kFastArena> engine_fast __attribute__((section(".ram1_clear")));
static Arena<modules::kLargeArena> engine_large;

// the engine built in, strisy (its factory presets' files compiled in: synth_presets::factory_text)
using BuiltIn = nsc::Shim<E::strisy>;
static_assert(BuiltIn::desc()->hot_bytes <= modules::kStateArena && BuiltIn::desc()->stream_bytes <= modules::kFastArena &&
        BuiltIn::desc()->bulk_bytes <= modules::kLargeArena && BuiltIn::desc()->max_voices >= VOICECOUNT,
    "the built-in engine is over the board's arenas (module_host.hpp) or voices");

// an engine of the voice list
struct Engine {
	const nsc_component* c;
	int slot; // its module slot; -1: built into the firmware image
	// its parameters as the board shows them: the component's own, without its last, "output" (an
	// output level: the board has its volume), as awva::ParamDesc
	int params;
	const awva::ParamDesc* param;
	int first, count, left_out; // its voice entries: the first, how many, how many didn't fit
	// what the other threads ask of it (its id and its presets' names: synth_voice_name; and
	// synth_engine_colour, _short_name, _mono_family), copied at boot: a module's descriptor is in
	// its slot, which an erase of a neighbour's (Stcz, an install) wipes for a moment before it is
	// programmed back; a read of the slot then stalls for the erase, and reads 0xff after it
	const char* id; // (in name_pool)
	uint32_t colour;
	int32_t mono;
	char short_name[8]; // (nsc.h: 1 to 6 characters; longer is cut)
};
static constexpr int MAX_ENGINES = 1 + modules::kSlots;
static std::array<Engine, MAX_ENGINES> engines;
static int num_engines;
// the engines' parameter descriptions (filled from their descriptors at boot)
static constexpr int PARAM_POOL = E::strisy::info.num_params + modules::kSlots * awva::preset::MAX_PARAMS;
// (46 KB with 15 slots: in AHB SRAM1/2, beside the stream arena; AXI SRAM is the bulk arena's)
static std::array<awva::ParamDesc, PARAM_POOL> param_pool __attribute__((section(".ram1_clear")));
static int param_pool_used;

// selectable entries: an engine, or one preset of an engine
struct VoiceEntry {
	uint8_t engine;
	int16_t preset;          // -1: engine without presets
	const char* engine_name; // its engine's id (Engine::id)
	const char* preset_name; // (in name_pool)
};
// the console selects an entry with W and two bytes (0x80 + n reaches the first 128, console.hpp)
static constexpr int MAX_ENTRIES = 256;
static std::array<VoiceEntry, MAX_ENTRIES> entries;
static int num_entries;
// a factory preset's id holds its number in 8 bits (synth_presets::factory_id)
static_assert(MAX_ENTRIES <= 256, "an engine's presets are numbered 0..255");

// the engines' ids and the listed presets' names, copied at boot (Engine::id)
static constexpr int NAME_POOL = 8192;
static char name_pool[NAME_POOL] __attribute__((section(".ram1_clear")));
static int name_pool_used;

[[nodiscard]] static const char* keep_name(const char* s) {
	const size_t n = std::strlen(s) + 1;
	char* at = &name_pool[static_cast<size_t>(name_pool_used)];
	std::memcpy(at, s, n);
	name_pool_used += static_cast<int>(n);
	return at;
}

// engine c joins the voice list. nullptr: it did; else why nothing of it is listed ("params": its
// parameters don't fit, "names": its id and presets' names don't)
static const char* add_engine(const nsc_component* c, int slot) {
	const nsc_desc& d = *c->desc;
	int np = d.num_params;
	if (np > 0 && std::strcmp(d.params[np - 1].name, "output") == 0) np--;
	if (num_engines == MAX_ENGINES || np > awva::preset::MAX_PARAMS || np > PARAM_POOL - param_pool_used) return "params";
	const int want = d.num_presets > 0 ? d.num_presets : 1;
	const int count = want < MAX_ENTRIES - num_entries ? want : MAX_ENTRIES - num_entries;
	size_t names = std::strlen(d.id) + 1;
	for (int i = 0; i < d.num_presets && i < count; i++) names += std::strlen(d.presets[i].name) + 1;
	if (names > static_cast<size_t>(NAME_POOL - name_pool_used)) return "names";
	awva::ParamDesc* pd = &param_pool[static_cast<size_t>(param_pool_used)];
	for (int i = 0; i < np; i++) {
		const nsc_param& p = d.params[i];
		pd[i] = {p.name, p.group, p.min, p.max, static_cast<awva::ParamKind>(p.kind), p.def, p.label, p.hover, p.icon};
	}
	param_pool_used += np;
	Engine& e = engines[static_cast<size_t>(num_engines)];
	e = {c, slot, np, pd, num_entries, count, want - count, keep_name(d.id), d.colour, d.mono, {}};
	std::strncpy(e.short_name, d.short_name ? d.short_name : "", sizeof e.short_name - 1);
	const uint8_t k = static_cast<uint8_t>(num_engines++);
	if (d.num_presets == 0 && count > 0) entries[static_cast<size_t>(num_entries++)] = {k, -1, e.id, nullptr};
	for (int i = 0; i < d.num_presets && i < count; i++)
		entries[static_cast<size_t>(num_entries++)] = {k, static_cast<int16_t>(i), e.id, keep_name(d.presets[i].name)};
	return nullptr;
}

// The safe boot (module_loader.hpp): the boot's choice (app.cpp), before the synth thread starts.
static bool safe_boot = false;
void synth_set_safe_boot(int safe) { safe_boot = safe != 0; }

// the voice list: the built-in engines, then the slots' modules that run (module_loader.hpp)
static void build_entries(void) {
	num_engines = num_entries = param_pool_used = name_pool_used = 0;
	(void)add_engine(BuiltIn::get(), -1);
	const int n = modules::load_all(safe_boot);
	for (int i = 0; i < n; i++) {
		const modules::Outcome& o = modules::outcome(i);
		if (!o.c) continue;
		modules::running_enter(o.slot); // (its descriptor's names and parameters, read through its pointers)
		const char* refused = add_engine(o.c, o.slot);
		modules::running_leave();
		if (refused) {
			modules::Outcome& w = const_cast<modules::Outcome&>(o);
			w.c = nullptr;
			w.reason = refused;
		}
	}
}

// the engine of a loaded module's slot (-1: none)
static int engine_of_slot(int slot) {
	for (int k = 0; k < num_engines; k++)
		if (engines[static_cast<size_t>(k)].slot == slot) return k;
	return -1;
}

[[nodiscard]] static constexpr bool same_name(const char* a, const char* b) {
	while (*a && *a == *b) a++, b++;
	return *a == *b;
}

// The keys write into one shared set of controls: synth_interface points into controls_vc and
// controls_g (the one mapping of the board's key signals to the engines' controls). Every block
// the gates follow from them (a key is held while it has pressure) and the running engine gets them.
static awva::NoteControls controls_vc[VOICECOUNT];
static awva::InstrumentControls controls_g;
static volatile int voice_request = 0;  // entry to switch to, set by synth_select_voice()
static volatile int fresh_entry = -1;   // synth_open_voice: this entry from its preset, its live edits forgotten
static volatile int voice_current = -1; // entry running in the synth thread
static volatile int engine_live = -1;   // the engine whose instance the arenas hold, -1 during a switch (or none)

// The running engine's parameter values and its active voices as the synth thread last read them
// (after anything changed them: a switch, a preset, a write). The main thread reads these, never
// the engine: an engine's code, a module's included, runs on the synth thread only.
static float param_now[awva::preset::MAX_PARAMS];
static volatile int param_now_engine = -1; // the engine they are of, -1: none (a switch under way)
static volatile int active_now;

[[nodiscard]] static const nsc_component& component(int k) { return *engines[static_cast<size_t>(k)].c; }

// engine k's module (when it is one) is blamed for what goes wrong in the call in this scope, and
// only for that (module_fault.hpp): its slot is the running one exactly while its code is called,
// never around the host's own code between the calls
static bool retired(int k);
class ModuleCall {
public:
	explicit ModuleCall(int k) :
	    slot_(retired(k) ? -1 : engines[static_cast<size_t>(k)].slot) {
		if (slot_ >= 0) modules::running_enter(slot_);
	}
	~ModuleCall() {
		if (slot_ >= 0) modules::running_leave();
	}
	ModuleCall(const ModuleCall&) = delete;
	ModuleCall& operator=(const ModuleCall&) = delete;

private:
	int slot_;
};

// engine k takes over the arenas (in the synth thread, between blocks: the engine before it has
// stopped): its regions' share zeroed, then its init() at the board's rate and voices, MIDI at the
// key scan's 2 ms (process_voices takes none), in the board's own floating-point mode (subnormals
// kept: the virtual board's samples are the board's, bit for bit). False: it refused (the board
// stays silent).
[[nodiscard]] static bool engine_init(int k) {
	const nsc_component& c = component(k);
	std::memset(engine_hot.bytes, 0, c.desc->hot_bytes);
	std::memset(engine_fast.bytes, 0, c.desc->stream_bytes);
	std::memset(engine_large.bytes, 0, c.desc->bulk_bytes);
	const nsc_config cfg = {SAMPLINGFREQ, 500, VOICECOUNT};
	const ModuleCall call(k);
	if (c.init(engine_hot.bytes, engine_fast.bytes, engine_large.bytes, &cfg) != 0) return false;
	(void)c.mode(engine_hot.bytes, NSC_MODE_KEEP_DENORMALS, 1);
	return true;
}

static void engine_set_preset(int k, int p) {
	if (k != engine_live) return;
	const ModuleCall call(k);
	component(k).set_preset(engine_hot.bytes, p);
}

static void engine_process(int k, float* out) {
	if (k != engine_live) {
		std::memset(out, 0, sizeof(float) * CHANNEL_BUFFER_SIZE);
		return;
	}
	for (int v = 0; v < VOICECOUNT; v++) controls_vc[v].gate = controls_vc[v].pressure > 0.0f;
	float* const outs[1] = {out};
	const ModuleCall call(k);
	component(k).process_voices(engine_hot.bytes, reinterpret_cast<const nsc_voice*>(controls_vc),
	    reinterpret_cast<const nsc_globals*>(&controls_g), outs);
}

[[nodiscard]] static int engine_active_voices(int k) { return k == engine_live ? active_now : 0; }

// master effects (awva's, Rust: awva_fx.h; mono in, stereo out), after the voice engine: state in
// DTCM, the delay line and the pre-delay in AHB SRAM1/2, the reverb ring in AXI SRAM
alignas(AWVA_FX_ALIGN) static uint8_t fx_hot[AWVA_FX_HOT_BYTES] __attribute__((section(".ram5_clear")));
alignas(AWVA_FX_ALIGN) static uint8_t fx_stream[AWVA_FX_STREAM_BYTES] __attribute__((section(".ram1_clear")));
alignas(AWVA_FX_ALIGN) static uint8_t fx_bulk[AWVA_FX_BULK_BYTES];
static_assert(SAMPLINGFREQ >= 11025 && SAMPLINGFREQ <= 192000, "the effects' rates (awva_fx_init refuses others)");
static void fx_init(void) { (void)awva_fx_init(fx_hot, fx_stream, fx_bulk, SAMPLINGFREQ); }

// ---------------------------------------------------------------------------------------------
// Live parameters: writes from the USB console are queued and applied at the start of an audio
// block in the synth thread, so they never change a value in the middle of the DSP.
// Target 0 is the current voice's engine, target 1 the master effects.

[[nodiscard]] static int engine_param_count(int k) { return engines[static_cast<size_t>(k)].params; }

[[nodiscard]] static const awva::ParamDesc* engine_param_desc(int k, int i) {
	const Engine& e = engines[static_cast<size_t>(k)];
	return i >= 0 && i < e.params ? &e.param[i] : nullptr;
}


// (synth thread) engine k's values, read
static void read_params(int k) {
	param_now_engine = -1;
	std::atomic_thread_fence(std::memory_order_seq_cst);
	{
		const ModuleCall call(k);
		for (int i = 0; i < engine_param_count(k); i++) param_now[i] = component(k).param(engine_hot.bytes, i);
	}
	std::atomic_thread_fence(std::memory_order_seq_cst); // (the values before the engine the main thread reads first)
	param_now_engine = k;
}

// parameter i's value now; false while engine k isn't running (no instance)
[[nodiscard]] static bool engine_param(int k, int i, float& v) {
	if (k != param_now_engine || i < 0 || i >= engine_param_count(k)) return false;
	v = param_now[i];
	return true;
}

static void engine_set_param(int k, int i, float v) {
	if (k != engine_live || i < 0 || i >= engine_param_count(k)) return;
	const ModuleCall call(k);
	(void)component(k).set_param(engine_hot.bytes, i, v);
}

struct ParamWrite {
	uint8_t target, index;
	int16_t entry; // (target 0) the voice entry it was written for: the voice requested then
	float value;
};
static constexpr int PARAM_QUEUE = 64;
static std::array<ParamWrite, PARAM_QUEUE> param_queue;
static volatile uint32_t param_head, param_tail; // single producer (USB), single consumer (synth)

// Live edits per voice entry, for the session: the values the live writes (synth_param_set: the
// console's Q, the dials) give a voice's parameters are kept when the voice is switched away and
// set again when it comes back. RAM only: a save writes what plays, a restart forgets them. A
// sound preset loaded onto a voice replaces its edits. All in the synth thread.
static constexpr int EDIT_PARAMS = awva::preset::MAX_PARAMS;
struct KeptEdit {
	uint16_t entry;
	uint8_t index;
	float value;
};
static constexpr int EDIT_POOL = 256; // (about 2.5 voices' worth of every parameter)
static KeptEdit edit_pool[EDIT_POOL]; // by when they were kept, oldest first
static int edit_count;
static uint32_t edited_now[(EDIT_PARAMS + 31) / 32]; // the current voice's parameters written since it came

static void mark_edited(int i) {
	if (i >= 0 && i < EDIT_PARAMS) edited_now[i / 32] |= 1u << (i % 32);
}

static void forget_edits(int entry) {
	int w = 0;
	for (int r = 0; r < edit_count; r++)
		if (edit_pool[r].entry != entry) edit_pool[w++] = edit_pool[r];
	edit_count = w;
}

// entry's parameter i set to v when it comes back (its kept value of i replaced)
static void keep_edit(int entry, int i, float v) {
	int w = 0;
	for (int r = 0; r < edit_count; r++)
		if (edit_pool[r].entry != entry || edit_pool[r].index != i) edit_pool[w++] = edit_pool[r];
	edit_count = w;
	if (edit_count == EDIT_POOL) forget_edits(edit_pool[0].entry); // full: the voice kept longest ago
	edit_pool[edit_count++] = {static_cast<uint16_t>(entry), static_cast<uint8_t>(i), v};
}

// the voice leaving: its written parameters' values as they are now (engine k is still live)
static void keep_edits(int entry, int k) {
	forget_edits(entry);
	const int count = engine_param_count(k);
	for (int i = 0; i < count && i < EDIT_PARAMS; i++) {
		if (!(edited_now[i / 32] & (1u << (i % 32)))) continue;
		float v;
		if (engine_param(k, i, v)) keep_edit(entry, i, v);
	}
	memset(edited_now, 0, sizeof edited_now);
}

// the voice coming (engine k just started on its preset): its kept values again
static void restore_edits(int entry, int k) {
	for (int r = 0; r < edit_count; r++) {
		if (edit_pool[r].entry != entry) continue;
		engine_set_param(k, edit_pool[r].index, edit_pool[r].value);
		mark_edited(edit_pool[r].index);
	}
}

// apply queued writes; called from the synth thread at the start of a block. True: it wrote one
[[nodiscard]] static bool apply_params(int engine) {
	bool any = false;
	while (param_tail != param_head) {
		any = true;
		const ParamWrite w = param_queue[param_tail % PARAM_QUEUE];
		// NaN ignored, clamped to [min, max], rounded unless continuous (the component's set_param)
		if (w.target == 0 && w.entry == voice_current) {
			engine_set_param(engine, w.index, w.value);
			mark_edited(w.index);
		} else if (w.target == 0) {
			keep_edit(w.entry, w.index, w.value); // (its voice switched away before the write came: kept for it)
		} else {
			(void)awva_fx_set_param(fx_hot, w.index, w.value);
		}
		param_tail = param_tail + 1;
	}
	return any;
}

// A sound preset for a voice entry (synth_presets::load, from the main thread), taken by the synth
// thread at the next block: the entry from a clean start, then the preset's values, resolved by
// the main thread (awva/preset.h resolve: by name, out of range clamped, unknown skipped, missing
// at their declared defaults), through the engine's load_values: bit for bit its load_preset of
// the same text (the component ABI). load_pending: set by the main thread after the rest, cleared
// by the synth thread when taken.
static constexpr int LOAD_PARAMS = awva::preset::MAX_PARAMS;
static volatile int load_entry = -1;
static volatile int load_pending = 0;
static float load_values[LOAD_PARAMS];
static int load_count;

// the heroes of the sound preset the current voice was loaded from (StcH, a save), until the next
// voice switch: a preset's own heroes are the ones it was made with
static awva::preset::Str<awva::preset::NAME> loaded_heroes[awva::preset::MAX_HEROES];
static int num_loaded_heroes;
static volatile int loaded_entry = -1;

static void apply_load(int k) {
	if (k != engine_live) return;
	const ModuleCall call(k);
	(void)component(k).load_values(engine_hot.bytes, load_values, load_count);
}

synth_interface_t synth_interface;
static float dump;
static uint32_t dump_starts;
float volume = 1.0f;
volatile synth_load_t synth_load;

static int32_t* outbuf;
static int32_t* inbuf;
static float output0[CHANNEL_BUFFER_SIZE];
static float out_l[CHANNEL_BUFFER_SIZE], out_r[CHANNEL_BUFFER_SIZE];

// An erase of a module's slot (module_store.hpp EraseGuard: Stcz) and an install (from its image's
// start to its slot written) hold the synth: no engine runs while flash is erased (a module runs
// from its slot, and its neighbours share the sector), and the bulk arena, idle, takes the image and
// stages the neighbours. hold_request: set and cleared by the
// main thread; held: the synth thread's answer, once no engine runs (silence meanwhile). After
// it the voice starts again from a clean state, with its live edits.
static volatile int hold_request = 0;
static volatile int held = 0;

// bank 2 is being written (synth_bank2_writing): no module's code runs. No answer is waited for: the
// main thread sets it only while the synth thread, which outranks it, waits for its next block.
static volatile int bank2_writing = 0;
// engine k runs a module's code (from its slot in bank 2)
static bool runs_module(int k);


// 4 KB stack in DTCM: the host's frame and an engine's call (a module's: module_host.hpp kStackSpare),
// its guard below it (module_fault.hpp stack_guard_on: 1 KB the MPU keeps no-access, set before
// the thread starts; between them the room for an overflow's exception frame): a module whose
// frame jumps the port's 32-byte guard faults there instead of writing into ram5's neighbours
// (cfg/chconf.h)
static struct alignas(modules::kStackGuardBytes) SynthStack {
	uint8_t guard[modules::kStackGuardBytes];
	uint8_t frame_room[modules::kStackFrameRoom];
	THD_WORKING_AREA(waSynthThread, 4096);
} synth_stack __attribute__((section(".ram5_clear")));
static_assert(offsetof(SynthStack, waSynthThread) == modules::kStackGuardBytes + modules::kStackFrameRoom, "the guard below the working area");
static auto& waSynthThread = synth_stack.waSynthThread;
static thread_t* pThreadDSP = 0;
static volatile uint32_t blocks_rendered = 0; // since boot (synth_blocks)
uint32_t synth_blocks(void) { return blocks_rendered; }
static void synthThread(void* arg) { // THE SYNTH THREAD
	(void)arg;
	chRegSetThreadName("SYNTH");

	int32_t tmp;
	float volume_filtered = 0.0f;

	chEvtAddEvents(1);

	fx_init();

	// the controls at rest: accelerometer at rest, pedal 3/16, note 69
	controls_g = awva::instrument_at_rest;
	controls_g.sustain = 3.0f / 16; // (the pedal input's reading with nothing plugged in, until it reads)
	for (int v = 0; v < VOICECOUNT; v++) controls_vc[v] = awva::note_at_rest;

	// voices beyond VOICECOUNT write to a dummy
	synth_interface.acc_abs = &controls_g.motion.accel_g;
	synth_interface.acc_x = &dump; // (the engines read the acceleration's magnitude, not its axes)
	synth_interface.acc_y = &dump;
	synth_interface.acc_z = &dump;
	synth_interface.rot_x = &controls_g.motion.spin[0];
	synth_interface.rot_y = &controls_g.motion.spin[1];
	synth_interface.rot_z = &controls_g.motion.spin[2];
	synth_interface.pedal = &controls_g.sustain;
	for (int v = 0; v < MAX_VOICECOUNT; v++) {
		bool used = v < VOICECOUNT;
		synth_interface.note[v] = used ? &controls_vc[v].pitch : &dump;
		synth_interface.pres[v] = used ? &controls_vc[v].pressure : &dump;
		synth_interface.vpres[v] = used ? &controls_vc[v].pressure_rate : &dump;
		synth_interface.but_y[v] = used ? &controls_vc[v].timbre : &dump;
		synth_interface.starts[v] = used ? &controls_vc[v].starts : &dump_starts;
	}

	while (true) {
		chEvtWaitOne(1);
		rtcnt_t t_start = chSysGetRealtimeCounterX();

		// The engine arenas are borrowed for flash writes. param_now stays
		// intact until we read back the first block after the hold.
		static int resume_entry = -1;
		if (hold_request) {
			if (!held) {
				resume_entry = engine_live >= 0 ? voice_current : -1;
				if (voice_current >= 0 && engine_live >= 0) keep_edits(voice_current, engine_live);
				engine_live = -1;
				param_now_engine = -1;
				voice_current = -1; // (the voice starts again after it)
				held = 1;
			}
			std::memset(output0, 0, sizeof output0);
		} else if (bank2_writing && (runs_module(engine_live) || runs_module(entries[voice_request].engine))) {
			std::memset(output0, 0, sizeof output0); // (the module's instance kept: it plays on after)
		} else {
			held = 0;
			// switch voices between blocks; the new one starts from a clean state with its live edits of
			// this session (a sound preset loaded onto it starts from one too, synth_presets::load,
			// and replaces them)
			int req = voice_request;
			const bool load = load_pending != 0 && load_entry == req;
			const bool fresh = fresh_entry == req;
			const bool switched = req != voice_current || load || fresh;
			if (switched) {
				if (voice_current >= 0 && engine_live >= 0) {
					if (req != voice_current) keep_edits(voice_current, engine_live);
					else memset(edited_now, 0, sizeof edited_now); // (a preset onto the voice that plays)
				}
				engine_live = -1;
				param_now_engine = -1;
				voice_current = req;
				if (engine_init(entries[req].engine)) {
					engine_live = entries[req].engine; // (before the preset and the load: they act on the new instance)
					if (entries[req].preset >= 0) engine_set_preset(entries[req].engine, entries[req].preset);
				}
				if (load) {
					forget_edits(req);
					apply_load(entries[req].engine);
					load_pending = 0;
				} else if (fresh) {
					forget_edits(req);
				} else {
					if (req == resume_entry && engine_live >= 0 && engine_param_count(engine_live) > 0) {
						const ModuleCall call(engine_live);
						(void)component(engine_live).load_values(engine_hot.bytes, param_now, engine_param_count(engine_live));
					}
					restore_edits(req, entries[req].engine);
				}
				resume_entry = -1;
				if (fresh) fresh_entry = -1;
			}
			const bool written = apply_params(entries[voice_current].engine);
			if ((switched || written) && engine_live >= 0) read_params(engine_live);
			engine_process(entries[voice_current].engine, output0);
			if (engine_live >= 0) {
				const ModuleCall call(engine_live);
				active_now = component(engine_live).active_voices(engine_hot.bytes);
			}
		}
		awva_fx_process(fx_hot, output0, out_l, out_r);
		// (the profile's sections are the built-in engine's: blocks only it rendered)
		if (engine_live >= 0 && engines[static_cast<size_t>(engine_live)].slot < 0) prof_blocks = prof_blocks + 1; // (C++20: no ++ on volatile)

		volume_filtered = VOLUME_FILTER * volume_filtered + (1 - VOLUME_FILTER) * volume;

		// USB audio: the same 24 bit samples (or pre-volume, see config.h), into its ring (always)
		int32_t* usb = usb_audio_write_ptr();

		// convert float to int with scale, clamp and round; left and right interleaved
		for (int n = 0; n < CHANNEL_BUFFER_SIZE; n++) {
			for (int ch = 0; ch < 2; ch++) {
				// (awva's output is x OUTPUT_SCALE of the engines' scale, the volume law's: x4 back, exact)
				const float x = (ch ? out_r[n] : out_l[n]) * (1.0f / awva::OUTPUT_SCALE);
				tmp = (int32_t)(x * volume_filtered * MAX_VAL);
				if (tmp <= -MAX_VAL) {
					tmp = -(MAX_VAL - 1);
				} else if (tmp >= MAX_VAL) {
					tmp = MAX_VAL - 1;
				}
				outbuf[2 * n + ch] = tmp * (1 << 8);
#if USB_AUDIO_PRE_VOLUME
				if (usb) {
					int32_t u = (int32_t)(x * (USB_AUDIO_GAIN * MAX_VAL));
					u = u <= -MAX_VAL ? -(MAX_VAL - 1) : (u >= MAX_VAL ? MAX_VAL - 1 : u);
					usb[2 * n + ch] = u * (1 << 8);
				}
#else
				if (usb) usb[2 * n + ch] = tmp * (1 << 8);
#endif
			}
		}
		if (usb) usb_audio_write_commit();

		rtcnt_t t_block = chSysGetRealtimeCounterX() - t_start;
		chSysLock();
		synth_load.sum += t_block;
		if (t_block > synth_load.peak) synth_load.peak = t_block;
		synth_load.blocks = synth_load.blocks + 1;
		chSysUnlock();
		blocks_rendered = blocks_rendered + 1;

		// Overload protection: the synth thread outranks buttons, USB console and LEDs. When the next
		// block's event came while this one rendered, the wait above returns at once and they get no
		// time: yield them a tick. A block that only ran long but ended before the next event leaves
		// them the rest of the period at the wait (a sleep then would make the next block start late,
		// by up to a tick, and miss it).
		if (chThdGetSelfX()->epending & 1) chThdSleep(1);

		if (chThdShouldTerminateX()) break;
	}

	pThreadDSP = NULL;
	palToggleLine(LINE_LED1);
}

// A module whose slot was erased under it (Stcz, an install over it) is retired: its engine keeps
// its place and its entries until the next start (the voice list's numbers stay), named "erased",
// and never runs again (its init refuses: a switch to it is silence). Nothing of it is read again:
// its descriptor, names, parameters and presets were in the slot. Its entries become the retired
// engine's, which has no presets (their preset -1), whatever they were.
static int32_t retired_init(void* /*state*/, void* /*stream*/, void* /*bulk*/, const nsc_config* /*config*/) { return -1; }
static const nsc_desc retired_desc = {.magic = NSC_MAGIC, .abi = NSC_ABI, .id = "erased", .uid = "", .name = "erased", .short_name = "-", .summary = "", .version = "", .schema_hash = 0, .inputs = 0, .channels = 1, .colour = 0x404040, .max_voices = 1, .cost = 0.0f, .tail_seconds = 0.0f, .min_rate = 0, .max_rate = 0, .hot_bytes = 0, .stream_bytes = 0, .bulk_bytes = 0, .num_params = 0, .num_presets = 0, .params = nullptr, .presets = nullptr, .heroes = {}, .max_events = 0, .max_note_ids = 0, .max_notes = 0, .mono = NSC_MONO_FINGER};
static const nsc_component retired_component = {.desc = &retired_desc, .init = retired_init, .reset = nullptr, .mode = nullptr, .process = nullptr, .process_voices = nullptr, .active_voices = nullptr, .ended = nullptr, .voices = nullptr, .preset = nullptr, .set_preset = nullptr, .param = nullptr, .set_param = nullptr, .param_index = nullptr, .load_preset = nullptr, .save_preset = nullptr, .load_values = nullptr};

static void retire(int k) {
	Engine& e = engines[static_cast<size_t>(k)];
	e.c = &retired_component;
	e.params = 0;
	e.id = retired_desc.id;
	e.colour = retired_desc.colour;
	e.mono = retired_desc.mono;
	std::strncpy(e.short_name, retired_desc.short_name, sizeof e.short_name - 1);
	for (int n = e.first; n < e.first + e.count; n++) {
		VoiceEntry& v = entries[static_cast<size_t>(n)];
		v.engine_name = retired_desc.id;
		if (v.preset_name) v.preset_name = retired_desc.id;
		v.preset = -1;
	}
}

static bool retired(int k) { return engines[static_cast<size_t>(k)].c == &retired_component; }

static bool runs_module(int k) { return k >= 0 && engines[static_cast<size_t>(k)].slot >= 0 && !retired(k); }

void synth_bank2_writing(int on) {
	std::atomic_signal_fence(std::memory_order_seq_cst); // (in order with the writes around it)
	bank2_writing = on;
	std::atomic_signal_fence(std::memory_order_seq_cst);
}

class SynthEraseGuard final : public modules::EraseGuard {
public:
	uint8_t* hold(uint32_t bytes) override {
		// the bulk arena, idle while held; a PC's install (Virtual: its images are libraries, larger) its own
		uint8_t* buf = bytes <= sizeof engine_large.bytes ? reinterpret_cast<uint8_t*>(engine_large.bytes) : modules::install_buffer(bytes);
		if (buf == nullptr) return nullptr;
		hold_request = 1;
		// (one block, 1.3 ms; before the synth thread runs, nothing to wait for)
		for (int i = 0; i < 100 && pThreadDSP != nullptr && !held; i++) chThdSleepMilliseconds(1);
		if (pThreadDSP != nullptr && !held) {
			hold_request = 0;
			return nullptr;
		}
		return buf;
	}
	void retire(int slot) override {
		const int k = engine_of_slot(slot);
		if (k >= 0) ::retire(k);
	}
	void release() override { hold_request = 0; }
};
static SynthEraseGuard erase_guard_;
modules::EraseGuard& modules::erase_guard() { return erase_guard_; }

void start_synth_thread(void) {
	build_entries();
	voice_request = 0; // (the first entry, the built-in engine's; the settings' preset may open another: presets.cpp)
	modules::stack_guard_on(synth_stack.guard);
	pThreadDSP = chThdCreateStatic(waSynthThread, sizeof(waSynthThread), NORMALPRIO + 2, synthThread, NULL);
}

// a module call that hasn't returned for 2 s of blocks is a hang (module_fault.hpp hang_check)
static constexpr uint32_t HANG_BLOCKS = 2 * SAMPLINGFREQ / CHANNEL_BUFFER_SIZE;

extern "C" void computebufI(int32_t* inp, int32_t* outp);
void computebufI(int32_t* inp, int32_t* outp) {
	outbuf = outp;
	inbuf = inp;
	if (modules::hang_check(HANG_BLOCKS)) modules::hang(); // (records it and resets: never returns)
	if (pThreadDSP) {
		chSysLockFromISR();
		chEvtSignalI(pThreadDSP, (eventmask_t)1);
		chSysUnlockFromISR();
	} else
		// no synth yet (the DMA starts before it, with the codec unmuted): silence (D12)
		for (int i = 0; i < PLAYBACK_BUFFER_SIZE; i++) {
			outp[i] = 0;
		}
}

int synth_num_voices(void) {
	return num_entries;
}

const char* synth_voice_name(int n, const char** preset) {
	if (n < 0 || n >= num_entries) return nullptr;
	if (preset) *preset = entries[n].preset_name;
	return entries[n].engine_name;
}

int synth_current_voice(void) {
	return voice_request;
}

int synth_select_voice(int n) {
	if (n < 0 || n >= num_entries) return 0;
	loaded_entry = -1;
	// a preset load or a fresh open of another entry not taken yet is superseded: the synth thread
	// takes them only for the entry requested, so they would wait for that entry's next selection
	// (a load meanwhile "busy", and then applied over the voice's edits of then)
	if (load_entry != n) load_pending = 0;
	if (fresh_entry != n) fresh_entry = -1;
	voice_request = n;
	return 1;
}

// Console only. The synth thread outranks this thread and drains writes
// before publishing its snapshot. Wait here, never in the audio callback.
static bool edits_applied() {
	for (int i = 0; i < 100; i++) {
		if (param_tail == param_head && !load_pending && fresh_entry < 0 && voice_request == voice_current) return true;
		if (!pThreadDSP) return false;
		chThdSleepMilliseconds(1);
	}
	return false;
}

int synth_open_voice(int n) {
	if (n < 0 || n >= num_entries || retired(entries[n].engine)) return 0;
	if (param_head != param_tail && !edits_applied()) return 0;
	chSysLock();
	load_pending = 0;
	fresh_entry = n;
	const int ok = synth_select_voice(n);
	chSysUnlock();
	return ok;
}

// the engine number of the engine with this id (its first entry's), -1: not in the voice list
static int engine_of(const char* id) {
	for (int n = 0; id && n < num_entries; n++)
		if (same_name(entries[n].engine_name, id)) return entries[n].engine;
	return -1;
}

uint32_t synth_engine_colour(const char* engine) {
	const int k = engine_of(engine);
	return k >= 0 ? engines[static_cast<size_t>(k)].colour : 0;
}

const char* synth_engine_short_name(const char* engine) {
	const int k = engine_of(engine);
	return k >= 0 ? engines[static_cast<size_t>(k)].short_name : nullptr;
}

int synth_engine_mono_family(const char* engine) {
	const int k = engine_of(engine);
	return k >= 0 ? engines[static_cast<size_t>(k)].mono : static_cast<int>(NSC_MONO_FINGER); // (its descriptor's: nsc_mono_family is awva::MonoFamily)
}

// Stce: "e engines <abi> <slots>", a line per slot with a module ("e ok <first> <count> <rrggbb>
// <id> slot<k>" or "e err <reason> slot<k>|<detail>"; "e err full slot<k>|<n>" for entries that
// didn't fit the voice list), "e end" (striso-live docs/flows.md section 10)
void synth_engines_report(void* chp) {
	auto* out = static_cast<BaseSequentialStream*>(chp);
	const int n = modules::outcome_count();
	chprintf(out, "e engines %d %d\r\n", NSC_ABI, n);
	for (int i = 0; i < n; i++) {
		const modules::Outcome& o = modules::outcome(i);
		const int k = o.c ? engine_of_slot(o.slot) : -1;
		if (k < 0) {
			chprintf(out, "e err %s slot%d|%s\r\n", o.reason ? o.reason : "module", o.slot, o.detail.text);
			continue;
		}
		const Engine& e = engines[static_cast<size_t>(k)];
		if (retired(k)) {
			chprintf(out, "e err erased slot%d\r\n", o.slot);
			continue;
		}
		if (e.count > 0)
			chprintf(out, "e ok %d %d %06lx %s slot%d\r\n", e.first, e.count, static_cast<unsigned long>(e.colour & 0xffffffu), e.id, o.slot);
		if (e.left_out > 0) chprintf(out, "e err full slot%d|%d\r\n", o.slot, e.left_out);
	}
	chprintf(out, "e end\r\n");
}

void synth_profile_print(void* chp) {
	static const char* names[8] = {"global", "voice setup", "1a control", "2b lp+bp", "2a osc", "2c body", "master", "1b coefs"};
	static uint32_t p[8]; // (static: the console's, on main's stack of 1 KB)
	uint32_t blocks, total = 0;
	chSysLock();
	for (int k = 0; k < 8; k++) {
		p[k] = prof[k];
		prof[k] = 0;
		total += p[k];
	}
	blocks = prof_blocks;
	prof_blocks = 0;
	const int n = voice_current;
	chSysUnlock();
	if (!blocks || n < 0) {
		chprintf((BaseSequentialStream*)chp, "profile: none (the built-in engine hasn't played since the last)\r\n");
		return;
	}
	const VoiceEntry& en = entries[static_cast<size_t>(n)];
	int active = engine_active_voices(en.engine);
	chprintf((BaseSequentialStream*)chp, "profile over %lu blocks, voice %s%s%s, %d voices active now, cycles per block:\r\n",
	    blocks, en.engine_name, en.preset_name ? ":" : "", en.preset_name ? en.preset_name : "", active);
	for (int k = 0; k < 8; k++)
		chprintf((BaseSequentialStream*)chp, "  %-12s %6lu\r\n", names[k], p[k] / blocks);
	chprintf((BaseSequentialStream*)chp, "  %-12s %6lu of %lu\r\n", "total", total / blocks, (uint32_t)SYNTH_BLOCK_CYCLES);
}

[[nodiscard]] static constexpr uint32_t float_bits(float f) { return std::bit_cast<uint32_t>(f); }

// a parameter's line of Stcp, in two writes (its bytes as one): fewer arguments in the frame, which
// is on the console's paths of main's stack (1 KB)
// (an engine's awva::ParamDesc, the effects' nsc_param)
template <class D> static void param_line(BaseSequentialStream* out, int i, const D& d, float v) {
	chprintf(out, "%d %s %s ", i, d.name, d.group);
	chprintf(out, "%08lx %08lx %08lx %d\r\n", float_bits(d.min), float_bits(d.max), float_bits(v), static_cast<int>(d.kind));
}

void synth_params_print(void* chp, int target) {
	BaseSequentialStream* out = (BaseSequentialStream*)chp;
	if (target == 0) {
		const VoiceEntry& en = entries[voice_request];
		const int k = en.engine;
		const int count = engine_param_count(k);
		chprintf(out, "params 0 %s%s%s %d\r\n", en.engine_name, en.preset_name ? ":" : "", en.preset_name ? en.preset_name : "", count);
		for (int i = 0; i < count; i++) {
			float v = 0.0f;
			(void)engine_param(k, i, v); // (0 while it isn't running)
			param_line(out, i, *engine_param_desc(k, i), v);
		}
	} else {
		const int count = awva_fx_describe()->num_params;
		chprintf(out, "params 1 fx %d\r\n", count);
		for (int i = 0; i < count; i++) param_line(out, i, awva_fx_describe()->params[i], awva_fx_param(fx_hot, i));
	}
}

// a parameter's line of Stcw: "<index> <icon> <label>|<hover>", "-" for an icon and nothing after
// it for a parameter without its text (an engine built with AWVA_PARAM_TEXT 0); in two writes, as
// param_line
static void words_line(BaseSequentialStream* out, int i, const awva::ParamDesc* d) {
	chprintf(out, "%d %s ", i, d->icon && *d->icon ? d->icon : "-");
	chprintf(out, "%s|%s\r\n", d->label ? d->label : "", d->hover ? d->hover : "");
}

void synth_words_print(void* chp) {
	BaseSequentialStream* out = (BaseSequentialStream*)chp;
	const VoiceEntry& en = entries[voice_request];
	const int k = en.engine;
	const int count = engine_param_count(k);
	chprintf(out, "words 0 %s%s%s %d\r\n", en.engine_name, en.preset_name ? ":" : "", en.preset_name ? en.preset_name : "", count);
	for (int i = 0; i < count; i++) words_line(out, i, engine_param_desc(k, i));
	chprintf(out, "words end\r\n");
}

// voice entry n's hero parameters, by name (NULL-terminated, at most NSC_MAX_HEROES): its preset's,
// else its engine's
[[nodiscard]] static const char* const* entry_heroes(int n) {
	const VoiceEntry& en = entries[static_cast<size_t>(n)];
	const nsc_desc& d = *component(en.engine).desc;
	return en.preset >= 0 && d.presets[en.preset].heroes[0] ? d.presets[en.preset].heroes : d.heroes;
}

void synth_heroes_print(void* chp) {
	BaseSequentialStream* out = (BaseSequentialStream*)chp;
	const int n = voice_request;
	chprintf(out, "H %d", n);
	if (n == loaded_entry && num_loaded_heroes > 0) {
		for (int i = 0; i < num_loaded_heroes; i++) chprintf(out, " %s", loaded_heroes[i].c_str());
	} else {
		const char* const* h = entry_heroes(n);
		for (int i = 0; i < NSC_MAX_HEROES && h[i]; i++) chprintf(out, " %s", h[i]);
	}
	chprintf(out, " |");
	for (int i = 0; i < NSC_MAX_HEROES && awva_fx_describe()->heroes[i]; i++) chprintf(out, " %s", awva_fx_describe()->heroes[i]);
	chprintf(out, "\r\n");
}

uint32_t synth_params_signature(void) {
	uint32_t h = 2166136261u; // FNV-1a over 32-bit words
	const auto mix = [&h](uint32_t w) {
		for (int b = 0; b < 4; b++) h = (h ^ ((w >> (8 * b)) & 0xff)) * 16777619u;
	};
	mix(param_head);
	mix(static_cast<uint32_t>(voice_request));
	const int k = entries[voice_request].engine;
	for (int i = 0; i < engine_param_count(k); i++) {
		float v;
		mix(engine_param(k, i, v) ? float_bits(v) : 0u);
	}
	for (int i = 0; i < awva_fx_describe()->num_params; i++) mix(float_bits(awva_fx_param(fx_hot, i)));
	return h;
}

int synth_param_set(int target, int index, float value) {
	if (target < 0 || target > 1 || index < 0) return 0;
	const int voice = voice_request; // (one read: the count and the write are for the same voice)
	const int count = target == 0 ? engine_param_count(entries[voice].engine) : awva_fx_describe()->num_params;
	if (index >= count) return 0;
	if (param_head - param_tail >= (uint32_t)PARAM_QUEUE) return 0;
	param_queue[param_head % PARAM_QUEUE] = {(uint8_t)target, (uint8_t)index, static_cast<int16_t>(voice), value};
	param_head = param_head + 1;
	return 1;
}

// ---------------------------------------------------------------------------------------------
// Sound presets (synth_presets.hpp; the store and the console: src/app/presets.cpp)

namespace synth_presets {

uint16_t factory_id(int n) {
	if (n < 0 || n >= num_entries || retired(entries[n].engine)) return 0;
	const int slot = engines[entries[n].engine].slot; // (-1: built in)
	return static_cast<uint16_t>(kFactory + 256 * (slot + 1) + (entries[n].preset > 0 ? entries[n].preset : 0));
}

int entry_of(uint16_t id) {
	if (id < kFactory) return -1;
	for (int n = 0; n < num_entries; n++)
		if (factory_id(n) == id) return n;
	return -1;
}

[[nodiscard]] static int first_entry(const char* engine) {
	for (int n = 0; n < num_entries; n++)
		if (!retired(entries[n].engine) && same_name(entries[n].engine_name, engine)) return n;
	return -1;
}

bool engine_known(const char* id) { return first_entry(id) >= 0; }

const char* factory_text(uint16_t id) {
	const int n = entry_of(id);
	if (n < 0 || entries[n].preset < 0) return nullptr;
	// (a module's preset files stay in its package, not in its slot: they have no text here)
	return engines[entries[n].engine].slot < 0 ? E::strisy::factory_text(entries[n].preset) : nullptr;
}

// a preset's params_hash for engine k (awva/preset.h schema_hash, as the SDK and the component:
// the engine's parameters, without the component's output)
[[nodiscard]] static uint32_t schema_hash(int k) {
	return awva::preset::schema_hash(engine_param_count(k), [k](int i) { return engine_param_desc(k, i); });
}

bool save(int n, awva::preset::Preset& p) {
	if (n < 0 || n >= num_entries || !edits_applied() || n != voice_current || retired(entries[n].engine)) return false;
	const VoiceEntry& en = entries[n];
	const int k = en.engine;
	if (k != param_now_engine) return false; // (a switch under way: no values to read yet)
	p.engine.set(en.engine_name);
	p.params_hash = schema_hash(k);
	p.has_hash = true;
	p.num_heroes = 0;
	const char* const* h = entry_heroes(n);
	for (int i = 0; i < NSC_MAX_HEROES && h[i] && p.num_heroes < awva::preset::MAX_HEROES; i++) p.heroes[p.num_heroes++].set(h[i]);
	p.num_params = 0;
	for (int i = 0; i < engine_param_count(k); i++) {
		float v;
		if (!engine_param(k, i, v)) return false;
		(void)p.add_param(engine_param_desc(k, i)->name, v);
	}
	// a voice loaded from a preset keeps that preset's heroes
	if (n == loaded_entry && num_loaded_heroes > 0) {
		p.num_heroes = 0;
		for (int i = 0; i < num_loaded_heroes; i++) p.heroes[p.num_heroes++] = loaded_heroes[i];
	}
	return true;
}

int load(const awva::preset::Preset& p, awva::preset::Resolved& r, int* entry) {
	r.refused = r.exact = false;
	r.num_clamped = r.num_skipped = r.num_missing = 0;
	const int n = first_entry(p.engine.c_str());
	if (n < 0) {
		r.refused = true;
		return -1;
	}
	if (load_pending || (param_head != param_tail && !edits_applied())) return -2;
	const int k = entries[n].engine;
	const int count = engine_param_count(k);
	if (count > LOAD_PARAMS) {
		r.refused = true;
		return -1;
	}
	// the values, as the engine's load_preset would resolve them (awva/preset.h, against each
	// parameter's declared default: its value after init()); the synth thread loads them at once
	static float defaults[LOAD_PARAMS];
	for (int i = 0; i < count; i++) defaults[i] = component(k).desc->params[i].def;
	awva::preset::resolve(
	    p, entries[n].engine_name, schema_hash(k), count, [k](int i) { return engine_param_desc(k, i); }, defaults, load_values, r);
	load_count = count;
	num_loaded_heroes = 0;
	for (int i = 0; i < p.num_heroes && i < awva::preset::MAX_HEROES; i++) loaded_heroes[num_loaded_heroes++] = p.heroes[i];
	chSysLock();
	fresh_entry = -1;
	loaded_entry = n;
	load_entry = n;
	std::atomic_thread_fence(std::memory_order_seq_cst); // (the values before the flag the synth thread reads first)
	load_pending = 1;
	voice_request = n;
	chSysUnlock();
	*entry = n;
	return 0;
}

} // namespace synth_presets
