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
#ifndef SYNTH_H_
#define SYNTH_H_

#include "ch.h"
#include "hal.h"

#include "config.h"
#include "midi.h"
#include "codec.h"

#define VOICECOUNT 10

typedef struct struct_synth_interface {
	float* acc_abs;
	float* acc_x;
	float* acc_y;
	float* acc_z;
	float* rot_x;
	float* rot_y;
	float* rot_z;
	float* pedal;
	float* note[MAX_VOICECOUNT];
	float* pres[MAX_VOICECOUNT];
	float* vpres[MAX_VOICECOUNT];
	float* but_y[MAX_VOICECOUNT];
	uint32_t* starts[MAX_VOICECOUNT]; // the notes started on the voice (nsc_voice.starts): +1 a new note
} synth_interface_t;

// CPU cycles available per audio block
#define SYNTH_BLOCK_CYCLES ((uint32_t)((uint64_t)STM32_SYS_CK * CHANNEL_BUFFER_SIZE / SAMPLINGFREQ))

// synth DSP load in CPU cycles, accumulated since last read (read with chSysLock held)
typedef struct struct_synth_load {
	uint64_t sum;
	uint32_t peak;
	uint32_t blocks;
} synth_load_t;

#ifdef USE_INTERNAL_SYNTH
extern synth_interface_t synth_interface;
extern volatile synth_load_t synth_load;

void start_synth_thread(void);
#endif

// print and reset the synth engine profile to a BaseSequentialStream (no-op if unsupported)
void synth_profile_print(void *chp);

// Selectable voices: engines, or presets of an engine (synth_strisy.cpp).
int synth_num_voices(void);
// engine name of voice n (NULL past the end); *preset gets the preset name or NULL
const char* synth_voice_name(int n, const char** preset);
int synth_current_voice(void);
#ifdef __cplusplus
extern "C" {
#endif
// Stce: the engines the module slots give, every slot's outcome
void synth_engines_report(void* chp);
#ifdef __cplusplus
}
#endif
// MIDI 2.0 out over USB: drops, held back behind a waiting Note Off, Note Offs that waited, waiting now
void synth_ump_out_stats(uint32_t* drops, uint32_t* held_back, uint32_t* offs_retried, int* offs_pending);
// switch to voice n at the next audio block; returns 0 if n is out of range
int synth_select_voice(int n);
// (the main thread, around writing bank 2: the preset store, presets.cpp) no module's code runs
// while on: a module runs from its slot in bank 2, and a read of a bank under an erase or a program
// stalls until it ends (the synth thread with it, the codec replaying its last block for up to
// 2.2 s). A module's voice is silent meanwhile and a switch to one waits; the built-in engine plays
// on. (A slot's erase holds the whole synth instead: module_store.hpp EraseGuard.)
void synth_bank2_writing(int on);
// the blocks the synth thread rendered since boot (silent ones too: a held synth, a module's voice
// while bank 2 is written); it goes up while the synth thread runs (app.cpp's watchdog feed)
uint32_t synth_blocks(void);
// this boot is the safe boot: no engine module is loaded (module_loader.hpp); the boot's choice
// (app.cpp), given before start_synth_thread
void synth_set_safe_boot(int safe);
// the voice entry from its preset, as its factory preset: its live edits of this session forgotten
// (synth_select_voice brings them back); 0: no such entry
int synth_open_voice(int n);
// The engine with this id in the voice list (linked in or loaded, alike): its colour (0xrrggbb)
// and its short name (at most 6 characters), from its descriptor; 0 and NULL when the voice list
// has no such engine.
uint32_t synth_engine_colour(const char* engine);
const char* synth_engine_short_name(const char* engine);
// how the engine's one voice goes note to note in mono (awva::MonoFamily: 0 glide, 1 finger, 2 struck),
// from its descriptor (nsc_desc.mono), built in or loaded alike; no such engine: 1 (finger)
int synth_engine_mono_family(const char* engine);

// Live parameters. target 0: the current voice's engine, target 1: the master effects.
// Print the list as lines "index name group min max value kind", min/max/value as the 8 hex digits
// of the float's bits (exact, no float printf), preceded by "params <target> <name> <count>".
void synth_params_print(void *chp, int target);
// queue a parameter write, applied at the next audio block; returns 0 if out of range or queue full
int synth_param_set(int target, int index, float value);
// The hero parameters of the current voice (its preset's, else its engine's: EngineInfo::heroes)
// and of the effects, by name, in display order: one line "H <voice> <name>... | <fx name>...".
void synth_heroes_print(void *chp);
// The current voice's parameters for people, in Stcp's order: "words 0 <name> <count>", then a line
// per parameter "<index> <icon> <label>|<hover>" (icon: an awva icon, "concept" or
// "concept+modifier"; "-" and nothing after it where the engine has no text), then "words end".
void synth_words_print(void *chp);
// a hash of the live parameters of both targets (their values) and of the writes queued so far:
// changes when a value changes or a write is queued (the change counter, Stcy)
uint32_t synth_params_signature(void);

// Global touch parameters (synth_control.cpp, parameter target 2): pressure, velocity, tilt and
// bend sensitivity and the note-on threshold. Applied immediately, not saved on the board.
int synth_touch_count(void);
const char* synth_touch_info(int i, float* lo, float* hi);
float synth_touch_get(int i);
int synth_touch_set(int i, float v);

// The active tuning and every key's pitch (console command StcN, read only; line format in
// src/synth/tuning.h) to a BaseSequentialStream.
void synth_tuning_print(void *chp);
// StcG: the key layout: every key's button, its place (the physical coordinates) and name
void synth_layout_print(void *chp);
// Stcc: the user's settings as a CONFIG UF2 with the live touch values, key factors and voice keys
// saved (Save to Striso; striso save-touch), hex lines
void synth_config_uf2_print(void *chp);

// Press settings key id (a config_but() case number) as with Settings held, from the USB console
// (StcK): queued for the key handling thread. Returns 0 if the id isn't allowed (the whitelist is
// in synth_control.cpp) or the queue is full, 1 if queued.
int synth_settings_key(int id);
// Set a settings dial from the USB console (StcT) as the dial on the instrument would, to `value`
// in the unit StcY shows it in; the dials: 0 ch, 1 voices, 2 bend, 3 vol, 4 sustain, 5 rate,
// 6 fine (synth_control.cpp, synth_dial_set). Clamped to the dial's own range, queued for the key
// handling thread, and answered with the value set ("T <name> <value>", the StcY name), or
// "T err <dial>" for no such dial or no number. Dial 255 lists the dials with their ranges.
void synth_dial_set(int dial, float value, void *chp);
// The voice keys (src/synth/voice_keys.hpp), from the USB console. StcA: put voice entry `entry`'s
// engine and preset on voice key `key` (0xFFFF: clear it, 0xFFFE: its factory engine), queued for
// the key handling thread; the reply "A ok <key> <engine|-> <preset|->" or "A err <why> <key>".
// Stca: every voice key, then the config edits that would keep the map ("a ..." lines, "a end").
void synth_voice_key_assign(int key, int entry, void *chp);
void synth_voice_keys_print(void *chp);
// The settings-key layout (console command StcX, read only): what every key does with Settings
// held, one line per key, format in synth_control.cpp (settings_key_table, settings_keys.hpp).
void synth_settings_keys_print(void *chp);
// The board's state as the console shows it (StcY, one line) and a counter that goes up whenever
// any of it, or anything else the console lists (V v p f g k N), changed since the last look (Stcy).
// Formats in synth_control.cpp (synth_state_print).
uint32_t synth_state_counter(void);
void synth_state_print(void *chp);

int synth_message(int size, int* msg);
void synth_tick(void);
void midi_config(void);
void synth_control_init(void);


extern float volume;

#endif /* SYNTH_H_ */
