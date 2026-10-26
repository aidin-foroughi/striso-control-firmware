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

// Synth thread running C++ voice engines instead of the Faust generated synth.cpp.
// Select with `make SYNTH_ENGINE=strisy` (default) or `make SYNTH_ENGINE=faust`.
//
// The voice engine is chosen with `make VOICE=<name>`: strisy (default), <name> for
// dsp/include/awva/engines/<name>.h, or `all` for every engine in one firmware, switched at
// runtime with synth_select_voice() (USB console: StcW and two bytes, or 0x80 + n; 'v' lists them).
// Every engine is a awva::VoiceEngine (dsp/include/awva/engine.h, doc/engines.md)
// and this file is its host on the board: it places the engines' state and memory, maps the keys'
// signals (synth_interface) to their controls in one place (controls_vc, controls_g), and
// dispatches through an EngineSet built from the engine list (SYNTH_ENGINES).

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

#include "awva/engine_set.h"
#include "awva/effects/fx.h"
#if defined(SYNTH_VOICE_ALL)
#include "striso_dsp/engines/strisy.h"
#include "awva/engines/va.h"
#include "awva/engines/modal.h"
#include "awva/engines/bowed.h"
#include "awva/engines/wind.h"
#include "awva/engines/ep.h"
#include "awva/engines/brass.h"
#include "awva/engines/trumpet.h"
#include "awva/engines/accordion.h"
// the engines of the VOICE=all firmware, in the order of the voice list ('v', the settings keys)
#define SYNTH_ENGINES_ALL E::strisy, E::va, E::modal, E::bowed, E::wind, E::ep, E::brass, E::trumpet, E::accordion
#define SYNTH_ENGINES SYNTH_ENGINES_ALL
#define SYNTH_DEFAULT_ENGINE "va" // at power on: its first entry
#elif defined(SYNTH_ENGINE_HEADER)
#include SYNTH_ENGINE_HEADER
#define SYNTH_ENGINES E::SYNTH_VOICE_NS
#else
#include "striso_dsp/engines/strisy.h"
#define SYNTH_ENGINES E::strisy
#endif
#include "chprintf.h"
#include "synth_presets.hpp"

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>

namespace E = awva::engines;
using Engines = awva::EngineSet<SYNTH_ENGINES>;

// engines loaded at run time (synth_external.h; none on the board): engine numbers Engines::count and up
#include "synth_external.h"
[[nodiscard]] static SynthExternal* external(int k) { return k >= Engines::count ? synth_external(k - Engines::count) : nullptr; }

// full scale of the codec's 24 bit samples, and the volume smoothing (one pole per block)
static constexpr int32_t MAX_VAL = 1 << 23;
static constexpr float VOLUME_FILTER = 0.99f;

template <class... V> static constexpr bool fit_the_board() {
	return ((VOICECOUNT <= V::info.max_voices) && ...);
}
static_assert(fit_the_board<SYNTH_ENGINES>(), "too many voices for an engine");
static_assert(CHANNEL_BUFFER_SIZE == awva::BLOCK, "engine block size must match the codec buffer");

// Where the engines live: one arena per class that the running engine has (engine_set.h), each
// as large as the largest engine's: its object in DTCM (zero wait state, not shared with DMA),
// StreamMemory in AHB SRAM1/2 (ram1), BulkMemory in AXI SRAM (.bss). All zero-filled at boot; a
// switch zeroes the new engine's share and runs its init() (no constructors run). Only the running
// engine has an object (engine_live): the others' parameters read as none.
static Engines::Hot engines __attribute__((section(".ram5_clear")));
static Engines::Stream engines_fast __attribute__((section(".ram1_clear")));
static Engines::Bulk engines_large;

// selectable entries: an engine, or one preset of an engine
struct VoiceEntry {
	uint8_t engine;
	int8_t preset; // -1: engine without presets
	const char* engine_name;
	const char* preset_name;
};
template <class... V> static constexpr int count_entries() {
	return (0 + ... + (V::info.num_presets > 0 ? V::info.num_presets : 1));
}
#ifdef SYNTH_EXTERNAL_ENGINES
static constexpr int MAX_ENTRIES = 256; // (the loaded engines' entries after the compiled-in ones)
#else
static constexpr int MAX_ENTRIES = count_entries<SYNTH_ENGINES>();
#endif
// the console selects an entry with W and two bytes (0x80 + n reaches the first 128, console.hpp)
static_assert(count_entries<SYNTH_ENGINES>() <= MAX_ENTRIES && MAX_ENTRIES <= 0x10000);
static std::array<VoiceEntry, MAX_ENTRIES> entries;
static int num_entries;

static void build_entries(void) {
	num_entries = 0;
	for (int k = 0; k < Engines::count; k++) {
		Engines::visit(k, engines, [k](auto& e, auto) {
			const awva::EngineInfo& in = e.info;
			if (in.num_presets == 0) entries[num_entries++] = {(uint8_t)k, -1, in.name, nullptr};
			for (int i = 0; i < in.num_presets; i++)
				entries[num_entries++] = {(uint8_t)k, (int8_t)i, in.name, e.preset_name(i)};
		});
	}
#ifdef SYNTH_EXTERNAL_ENGINES
	for (int x = 0; x < synth_external_count(); x++) {
		SynthExternal& e = *synth_external(x);
		const nsc_desc& d = *e.c->desc;
		const uint8_t k = (uint8_t)(Engines::count + x);
		const int want = d.num_presets > 0 ? d.num_presets : 1;
		e.first = num_entries;
		e.count = want < MAX_ENTRIES - num_entries ? want : MAX_ENTRIES - num_entries;
		e.left_out = want - e.count;
		if (d.num_presets == 0 && e.count > 0) entries[num_entries++] = {k, -1, d.id, nullptr};
		for (int i = 0; i < d.num_presets && i < e.count; i++)
			entries[num_entries++] = {k, (int8_t)i, d.id, d.presets[i].name};
	}
#endif
}

// voice at power on: the first entry of this engine
[[nodiscard]] static constexpr bool same_name(const char* a, const char* b) {
	while (*a && *a == *b) a++, b++;
	return *a == *b;
}
template <class... V> static constexpr int engine_index(const char* name) {
	int i = 0, found = 0;
	((same_name(V::info.name, name) ? found = i : 0, i++), ...);
	return found;
}
#ifdef SYNTH_DEFAULT_ENGINE
static constexpr int DEFAULT_ENGINE = engine_index<SYNTH_ENGINES>(SYNTH_DEFAULT_ENGINE);
#else
static constexpr int DEFAULT_ENGINE = 0;
#endif

// The keys write into one shared set of controls: synth_interface points into controls_vc and
// controls_g (the one mapping of the board's key signals to the engines' controls). Every block
// the gates follow from them (a key is held while it has pressure) and the active engine gets a copy.
static awva::NoteControls controls_vc[VOICECOUNT];
static awva::InstrumentControls controls_g;
static volatile int voice_request = 0; // entry to switch to, set by synth_select_voice()
static volatile int fresh_entry = -1;  // synth_open_voice: this entry from its preset, its live edits forgotten
static int voice_current = -1;         // entry running in the synth thread
static volatile int engine_live = -1;  // the engine whose object the arena holds, -1 during a switch

// engine k takes over the arenas (in the synth thread, between blocks: the engine before it has
// stopped)
static void engine_init(int k) {
	if (auto* x = external(k)) {
		const nsc_desc& d = *x->c->desc;
		memset(x->state, 0, d.hot_bytes); // (a fresh instance, as an arena share is zeroed)
		if (d.stream_bytes) memset(x->fast, 0, d.stream_bytes);
		if (d.bulk_bytes) memset(x->large, 0, d.bulk_bytes);
		// the board's rate and voices, MIDI at the key scan's 2 ms (process_voices takes none)
		const nsc_config cfg = {SAMPLINGFREQ, 500, VOICECOUNT};
		x->c->init(x->state, x->fast, x->large, &cfg);
		return;
	}
	Engines::start(k, engines, engines_fast, engines_large,
	    [](auto& e, auto& fast, auto& large, auto) { e.init(fast, large, SAMPLINGFREQ, VOICECOUNT); });
}

static void engine_set_preset(int k, int p) {
	if (auto* x = external(k)) return x->c->set_preset(x->state, p);
	Engines::visit(k, engines, [p](auto& e, auto) { e.set_preset(p); });
}

static void engine_process(int k, float* out) {
	for (int v = 0; v < VOICECOUNT; v++) controls_vc[v].gate = controls_vc[v].pressure > 0.0f;
	float* const outs[1] = {out};
	if (auto* x = external(k)) {
		static_assert(sizeof(nsc_voice) == sizeof(awva::NoteControls) && sizeof(nsc_globals) == sizeof(awva::InstrumentControls));
		return x->c->process_voices(x->state, reinterpret_cast<const nsc_voice*>(controls_vc),
		    reinterpret_cast<const nsc_globals*>(&controls_g), outs);
	}
	Engines::visit(k, engines, [&outs](auto& e, auto) { e.process(controls_vc, controls_g, outs); });
}

[[nodiscard]] static int engine_active_voices(int k) {
	if (auto* x = external(k)) return x->c->active_voices(x->state);
	int n = 0;
	Engines::visit(k, engines, [&n](auto& e, auto) { n = e.active_voices(); });
	return n;
}

// master effects (mono in, stereo out), after the voice engine: state in DTCM, the delay line and
// the pre-delay in AHB SRAM1/2, the reverb ring in AXI SRAM
static awva::effects::fx fx_engine __attribute__((section(".ram5_clear")));
static awva::effects::fx::StreamMemory fx_fast __attribute__((section(".ram1_clear")));
static awva::effects::fx::BulkMemory fx_large;

// ---------------------------------------------------------------------------------------------
// Live parameters: writes from the USB console are queued and applied at the start of an audio
// block in the synth thread, so they never change a value in the middle of the DSP.
// Target 0 is the current voice's engine, target 1 the master effects.

[[nodiscard]] static int engine_param_count(int k) {
	if (auto* x = external(k)) return x->c->desc->num_params;
	int n = 0;
	Engines::visit(k, engines, [&n](auto& e, auto) { n = e.num_params; });
	return n;
}

[[nodiscard]] static const awva::ParamDesc* engine_param_desc(int k, int i) {
	if (auto* x = external(k)) return i >= 0 && i < x->c->desc->num_params ? &x->params[i] : nullptr;
	const awva::ParamDesc* d = nullptr;
	Engines::visit(k, engines, [&d, i](auto& e, auto) { d = e.param_desc(i); });
	return d;
}

[[nodiscard]] static float* engine_param_ptr(int k, int i) {
	if (auto* x = external(k)) { // (a copy of the value, read now)
		if (i < 0 || i >= x->c->desc->num_params) return nullptr;
		x->values[i] = x->c->param(x->state, i);
		return &x->values[i];
	}
	if (k != engine_live) return nullptr; // (not running: no object)
	float* p = nullptr;
	Engines::visit(k, engines, [&p, i](auto& e, auto) { p = e.param(i); });
	return p;
}

static void engine_set_param(int k, int i, float v) {
	if (auto* x = external(k)) return (void)x->c->set_param(x->state, i, v);
	Engines::visit(k, engines, [i, v](auto& e, auto) { (void)e.set_param(i, v); });
}

struct ParamWrite {
	uint8_t target, index;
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

// the voice leaving: its written parameters' values as they are now (engine k is still live)
static void keep_edits(int entry, int k) {
	forget_edits(entry);
	const int count = engine_param_count(k);
	for (int i = 0; i < count && i < EDIT_PARAMS; i++) {
		if (!(edited_now[i / 32] & (1u << (i % 32)))) continue;
		const float* p = engine_param_ptr(k, i);
		if (!p) continue;
		if (edit_count == EDIT_POOL) forget_edits(edit_pool[0].entry); // full: the voice kept longest ago
		edit_pool[edit_count++] = {static_cast<uint16_t>(entry), static_cast<uint8_t>(i), *p};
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

// apply queued writes; called from the synth thread at the start of a block
static void apply_params(int engine) {
	while (param_tail != param_head) {
		const ParamWrite w = param_queue[param_tail % PARAM_QUEUE];
		// NaN ignored, clamped to [min, max], rounded unless continuous (awva::write_param)
		if (w.target == 0) {
			engine_set_param(engine, w.index, w.value);
			mark_edited(w.index);
		} else {
			(void)fx_engine.set_param(w.index, w.value);
		}
		param_tail = param_tail + 1;
	}
}

// A sound preset's values for a voice entry (synth_presets::load, from the main thread), taken by
// the synth thread at the next block: the entry from a clean start, then the values the preset
// names (load_named), the others as the entry has them. load_pending: set by the main thread
// after the rest, cleared by the synth thread when taken.
static constexpr int LOAD_PARAMS = awva::preset::MAX_PARAMS;
static float load_values[LOAD_PARAMS];
static uint8_t load_named[LOAD_PARAMS];
static volatile int load_entry = -1;
static volatile int load_pending = 0;
static constexpr uint32_t PRESET_TEXT = 8192; // a preset's text, at most (preset_store.hpp kMaxText)
#ifdef SYNTH_EXTERNAL_ENGINES
// a loaded engine takes the preset as its text (the component's load_preset)
static char load_text[PRESET_TEXT];
static uint32_t load_length;
#endif

// the heroes of the sound preset the current voice was loaded from (StcH, a save), until the next
// voice switch: a preset's own heroes are the ones it was made with
static awva::preset::Str<awva::preset::NAME> loaded_heroes[awva::preset::MAX_HEROES];
static int num_loaded_heroes;
static volatile int loaded_entry = -1;

static void apply_load(int k) {
	const int count = engine_param_count(k);
#ifdef SYNTH_EXTERNAL_ENGINES
	if (auto* x = external(k)) {
		(void)x->c->load_preset(x->state, load_text, load_length, nullptr);
		return;
	}
#endif
	static float v[LOAD_PARAMS]; // (static: off the synth thread's stack)
	for (int i = 0; i < count; i++) {
		const float* p = engine_param_ptr(k, i);
		v[i] = load_named[i] ? load_values[i] : (p ? *p : 0.0f);
	}
	Engines::visit(k, engines, [](auto& e, auto) { e.load_params(v, -1); });
}

synth_interface_t synth_interface;
static float dump;
float volume = 1.0f;
volatile synth_load_t synth_load;

static int32_t* outbuf;
static int32_t* inbuf;
static float output0[CHANNEL_BUFFER_SIZE];
static float out_l[CHANNEL_BUFFER_SIZE], out_r[CHANNEL_BUFFER_SIZE];

// 4 KB stack in DTCM (upstream's Faust synth used 1024 bytes, almost all of it)
static THD_WORKING_AREA(waSynthThread, 4096) __attribute__((section(".ram5_clear")));
static thread_t* pThreadDSP = 0;
static void synthThread(void* arg) { // THE SYNTH THREAD
	(void)arg;
	chRegSetThreadName("SYNTH");

	int32_t tmp;
	float volume_filtered = 0.0f;

	chEvtAddEvents(1);

	fx_engine.init(fx_fast, fx_large, SAMPLINGFREQ);

	// defaults as the Faust sliders: accelerometer at rest, pedal 3/16, note 69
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
	}

	while (true) {
		chEvtWaitOne(1);
		rtcnt_t t_start = chSysGetRealtimeCounterX();

		// switch voices between blocks; the new one starts from a clean state with its live edits of
		// this session (a sound preset loaded onto it starts from one too, synth_presets::load,
		// and replaces them)
		int req = voice_request;
		const bool load = load_pending != 0 && load_entry == req;
		const bool fresh = fresh_entry == req;
		if (req != voice_current || load || fresh) {
			if (voice_current >= 0 && engine_live >= 0) {
				if (req != voice_current) keep_edits(voice_current, engine_live);
				else memset(edited_now, 0, sizeof edited_now); // (a preset onto the voice that plays)
			}
			engine_live = -1;
			engine_init(entries[req].engine);
			if (entries[req].preset >= 0) engine_set_preset(entries[req].engine, entries[req].preset);
			voice_current = req;
			engine_live = entries[req].engine; // (before the load: it reads the new object's values)
			if (load) {
				forget_edits(req);
				apply_load(entries[req].engine);
				load_pending = 0;
			} else if (fresh) {
				forget_edits(req);
			} else {
				restore_edits(req, entries[req].engine);
			}
			if (fresh) fresh_entry = -1;
		}
		apply_params(entries[voice_current].engine);
		engine_process(entries[voice_current].engine, output0);
		{
			const float* const fx_in[1] = {output0};
			float* const fx_out[2] = {out_l, out_r};
			fx_engine.process(fx_in, fx_out);
		}
		prof_blocks = prof_blocks + 1; // (C++20: no ++ on volatile)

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

		// Overload protection: the synth thread outranks buttons, USB console and LEDs,
		// so a too heavy synth would starve them. Yield a tick to keep the board responsive.
		if (t_block > SYNTH_BLOCK_CYCLES / 10 * 9) {
			chThdSleep(1);
		}

		if (chThdShouldTerminateX()) break;
	}

	pThreadDSP = NULL;
	palToggleLine(LINE_LED1);
}

void start_synth_thread(void) {
	build_entries();
	for (int n = 0; n < num_entries; n++) {
		if (entries[n].engine == DEFAULT_ENGINE) {
			voice_request = n;
			break;
		}
	}
	pThreadDSP = chThdCreateStatic(waSynthThread, sizeof(waSynthThread), NORMALPRIO + 2, synthThread, NULL);
}

extern "C" void computebufI(int32_t* inp, int32_t* outp);
void computebufI(int32_t* inp, int32_t* outp) {
	outbuf = outp;
	inbuf = inp;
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
	voice_request = n;
	return 1;
}

int synth_open_voice(int n) {
	if (n < 0 || n >= num_entries) return 0;
	fresh_entry = n; // (before the request: the synth thread sees both at once)
	return synth_select_voice(n);
}

// the engine number of the engine with this id (its first entry's), -1: not in the voice list
static int engine_of(const char* id) {
	for (int n = 0; id && n < num_entries; n++)
		if (same_name(entries[n].engine_name, id)) return entries[n].engine;
	return -1;
}

uint32_t synth_engine_colour(const char* engine) {
	const int k = engine_of(engine);
	if (const auto* x = external(k)) return x->c->desc->colour;
	const awva::EngineInfo* in = Engines::info(k);
	return in ? in->led : 0;
}

const char* synth_engine_short_name(const char* engine) {
	const int k = engine_of(engine);
	if (const auto* x = external(k)) return x->c->desc->short_name;
	const awva::EngineInfo* in = Engines::info(k);
	return in ? in->short_name : nullptr;
}

int synth_engine_mono_family(const char* engine) {
	const int k = engine_of(engine);
	if (external(k)) return static_cast<int>(awva::MonoFamily::finger); // (the component ABI has no family)
	const awva::EngineInfo* in = Engines::info(k);
	return static_cast<int>(in ? in->mono : awva::MonoFamily::finger);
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
	chSysUnlock();
	if (!blocks) return;
	const VoiceEntry& en = entries[voice_current];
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
static void param_line(BaseSequentialStream* out, int i, const awva::ParamDesc* d, const float* p) {
	chprintf(out, "%d %s %s ", i, d->name, d->group);
	chprintf(out, "%08lx %08lx %08lx %d\r\n", float_bits(d->min), float_bits(d->max), float_bits(p ? *p : 0.0f), static_cast<int>(d->kind));
}

void synth_params_print(void* chp, int target) {
	BaseSequentialStream* out = (BaseSequentialStream*)chp;
	if (target == 0) {
		const VoiceEntry& en = entries[voice_request];
		const int k = en.engine;
		const int count = engine_param_count(k);
		chprintf(out, "params 0 %s%s%s %d\r\n", en.engine_name, en.preset_name ? ":" : "", en.preset_name ? en.preset_name : "", count);
		for (int i = 0; i < count; i++) {
			const awva::ParamDesc* d = engine_param_desc(k, i);
			const float* p = engine_param_ptr(k, i);
			param_line(out, i, d, p);
		}
	} else {
		const int count = fx_engine.num_params;
		chprintf(out, "params 1 fx %d\r\n", count);
		for (int i = 0; i < count; i++) {
			const awva::ParamDesc* d = fx_engine.param_desc(i);
			const float* p = fx_engine.param(i);
			param_line(out, i, d, p);
		}
	}
}

void synth_heroes_print(void* chp) {
	BaseSequentialStream* out = (BaseSequentialStream*)chp;
	const int n = voice_request;
	const VoiceEntry& en = entries[n];
	chprintf(out, "H %d", n);
	if (n == loaded_entry && num_loaded_heroes > 0) {
		for (int i = 0; i < num_loaded_heroes; i++) chprintf(out, " %s", loaded_heroes[i].c_str());
	} else if (auto* x = external(en.engine)) {
		const nsc_desc& d = *x->c->desc;
		const char* const* h = en.preset >= 0 && d.presets[en.preset].heroes[0] ? d.presets[en.preset].heroes : d.heroes;
		for (int i = 0; i < NSC_MAX_HEROES && h[i]; i++) chprintf(out, " %s", h[i]);
	} else
		Engines::visit(en.engine, engines, [&en, out](auto& e, auto) {
			for (const char* h : awva::heroes_of(e.info, en.preset_name).name)
				if (h) chprintf(out, " %s", h);
		});
	chprintf(out, " |");
	for (const char* h : fx_engine.info.heroes.name)
		if (h) chprintf(out, " %s", h);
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
		const float* p = engine_param_ptr(k, i);
		mix(p ? float_bits(*p) : 0u);
	}
	for (int i = 0; i < fx_engine.num_params; i++) {
		const float* p = fx_engine.param(i);
		mix(p ? float_bits(*p) : 0u);
	}
	return h;
}

int synth_param_set(int target, int index, float value) {
	if (target < 0 || target > 1 || index < 0) return 0;
	const int count = target == 0 ? engine_param_count(entries[voice_request].engine) : fx_engine.num_params;
	if (index >= count) return 0;
	if (param_head - param_tail >= (uint32_t)PARAM_QUEUE) return 0;
	param_queue[param_head % PARAM_QUEUE] = {(uint8_t)target, (uint8_t)index, value};
	param_head = param_head + 1;
	return 1;
}

// ---------------------------------------------------------------------------------------------
// Sound presets (synth_presets.hpp; the store and the console: src/app/presets.cpp)

namespace synth_presets {

uint16_t factory_id(int n) {
	if (n < 0 || n >= num_entries) return 0;
	return static_cast<uint16_t>(kFactory + 256 * entries[n].engine + (entries[n].preset > 0 ? entries[n].preset : 0));
}

int entry_of(uint16_t id) {
	for (int n = 0; n < num_entries; n++)
		if (factory_id(n) == id) return n;
	return -1;
}

[[nodiscard]] static int first_entry(const char* engine) {
	for (int n = 0; n < num_entries; n++)
		if (same_name(entries[n].engine_name, engine)) return n;
	return -1;
}

bool engine_known(const char* id) { return first_entry(id) >= 0; }

const char* factory_text(uint16_t id) {
	const int n = entry_of(id);
	if (n < 0 || entries[n].preset < 0) return nullptr;
#ifdef SYNTH_EXTERNAL_ENGINES
	if (external(entries[n].engine)) {
		// the component's own: a fresh instance of it at that preset, saved (synth_external.h)
		static char text[PRESET_TEXT];
		const int x = entries[n].engine - Engines::count;
		return synth_external_preset_text(x, entries[n].preset, text, sizeof text) > 0 ? text : nullptr;
	}
#endif
	const char* t = nullptr;
	Engines::visit(entries[n].engine, engines, [&t, n](auto& e, auto) { t = e.factory_text(entries[n].preset); });
	return t;
}

// engine k's parameters a preset holds: a loaded component's own last one, output, is not one of
// them (awva component: its preset_hash leaves it out too)
[[nodiscard]] static int preset_param_count(int k) {
	const int n = engine_param_count(k);
	if (external(k) && n > 0 && same_name(engine_param_desc(k, n - 1)->name, "output")) return n - 1;
	return n;
}

// a preset's params_hash for engine k (awva/preset.h schema_hash, as the SDK and the component)
[[nodiscard]] static uint32_t schema_hash(int k) {
	return awva::preset::schema_hash(preset_param_count(k), [k](int i) { return engine_param_desc(k, i); });
}

bool save(int n, awva::preset::Preset& p) {
	if (n < 0 || n >= num_entries) return false;
	const VoiceEntry& en = entries[n];
	const int k = en.engine;
#ifdef SYNTH_EXTERNAL_ENGINES
	if (auto* x = external(k)) {
		// the component's own save_preset, read back into p, which keeps its title, version and
		// description (static: 5 KB)
		static char text[PRESET_TEXT];
		static awva::preset::Preset keep;
		keep.title = p.title;
		keep.version = p.version;
		keep.description = p.description;
		const uint32_t len = x->c->save_preset(x->state, p.title.c_str(), text, sizeof text);
		if (len == 0 || awva::preset::read(text, len, p) != awva::preset::Error::none) return false;
		p.version = keep.version;
		p.description = keep.description;
	} else
#endif
	{
		if (k != engine_live) return false; // (a switch under way: no values to read yet)
		p.engine.set(en.engine_name);
		p.params_hash = schema_hash(k);
		p.has_hash = true;
		p.num_heroes = 0;
		Engines::visit(k, engines, [&en, &p](auto& e, auto) {
			for (const char* h : awva::heroes_of(e.info, en.preset_name).name)
				if (h && p.num_heroes < awva::preset::MAX_HEROES) p.heroes[p.num_heroes++].set(h);
		});
		p.num_params = 0;
		for (int i = 0; i < engine_param_count(k); i++) {
			const float* v = engine_param_ptr(k, i);
			if (v == nullptr) return false;
			(void)p.add_param(engine_param_desc(k, i)->name, *v);
		}
	}
	// a voice loaded from a preset keeps that preset's heroes
	if (n == loaded_entry && num_loaded_heroes > 0) {
		p.num_heroes = 0;
		for (int i = 0; i < num_loaded_heroes; i++) p.heroes[p.num_heroes++] = loaded_heroes[i];
	}
	return true;
}

int load(const awva::preset::Preset& p, const char* text, uint32_t length, awva::preset::Resolved& r, int* entry) {
	r.refused = r.exact = false;
	r.num_clamped = r.num_skipped = r.num_missing = 0;
	const int n = first_entry(p.engine.c_str());
	if (n < 0) {
		r.refused = true;
		return -1;
	}
	if (load_pending) return -2;
	const int k = entries[n].engine;
	const int count = preset_param_count(k);
	if (count > LOAD_PARAMS) {
		r.refused = true;
		return -1;
	}
	static float keep[LOAD_PARAMS]; // (what resolve gives a parameter p lacks: load_named says)
	auto desc = [k](int i) { return engine_param_desc(k, i); };
	awva::preset::resolve(p, entries[n].engine_name, schema_hash(k), count, desc, keep, load_values, r);
	for (int i = 0; i < LOAD_PARAMS; i++) load_named[i] = i < count && p.param(desc(i)->name) != nullptr ? 1 : 0;
#ifdef SYNTH_EXTERNAL_ENGINES
	if (external(k)) {
		if (length > sizeof load_text) {
			r.refused = true;
			return -1;
		}
		std::memcpy(load_text, text, length);
		load_length = length;
	}
#else
	(void)text;
	(void)length;
#endif
	num_loaded_heroes = 0;
	for (int i = 0; i < p.num_heroes && i < awva::preset::MAX_HEROES; i++) loaded_heroes[num_loaded_heroes++] = p.heroes[i];
	loaded_entry = n;
	load_entry = n;
	std::atomic_thread_fence(std::memory_order_seq_cst); // (the values before the flag the synth thread reads first)
	load_pending = 1;
	voice_request = n;
	*entry = n;
	return 0;
}

} // namespace synth_presets
