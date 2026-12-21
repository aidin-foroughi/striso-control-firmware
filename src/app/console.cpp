/*
 * The USB console on the board (was pconnection.c, by Johannes Taelman and Piers Titus van der
 * Torren): the bulk console's commands (the grammar and the command table: console.hpp), USB MIDI
 * in (midi_in_parser.hpp) and the USB start-up. The main thread runs it (PExReceive, every 2 ms).
 *
 * Every reply goes through one OutStream (out_stream.hpp): a wait for room in the bulk queue
 * times out, so a host that stops reading can't hold the main thread forever (B14). The reply
 * lines are a protocol (Striso Live's striso-proto, the board tool tools/striso): byte for byte as before.
 *
 * This file is part of Striso Control: free software under the GNU General Public License,
 * version 3 or later (see COPYING).
 */
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "chprintf.h"

extern "C" {
#include "bulk_usb.h"
#include "button_read.h"
#include "config.h"
#include "config_store.h"
#include "key_scanner.h"
#include "midi.h"
#include "midi_usb.h"
#include "pconnection.h"
#include "presets.h"
#include "synth.h"
#include "usb_audio.h"
#include "usbcfg.h"
#include "version.h"
}

#include "bank2_flash.h"
#include "console.hpp"
#include "messaging.hpp"
#include "module_host.hpp"
#include "midi_in_parser.hpp"
#include "out_stream.hpp"

static_assert(sizeof(systime_t) == sizeof(uint32_t), "console: system time is 32 bits (Console::feed)");
static_assert(CH_DBG_FILL_THREADS == TRUE && CH_DBG_ENABLE_STACK_CHECK == TRUE,
    "console: StcI reads the threads' stack fill and limits");

namespace {

using Request = console::Request;
using Reply = OutStream<BulkUSBDriver>;

// a prefix or payload is dropped after 100 ms without a byte (R6); a reply waits at most 500 ms
// for the host to make room (B14), as the raw recording's dump does (key_scanner.cpp)
constexpr sysinterval_t kStale = TIME_MS2I(100);
constexpr sysinterval_t kWriteTimeout = TIME_MS2I(500);
// console bytes read per pass of the main loop (2 ms): a host that writes without a pause can't
// hold off MIDI in, synth_tick and led_tick (R27); the rest waits in the USB queue for the next
// pass. 128 KB/s, far beyond what a host sends (Striso Live's parameter writes: 60-byte batches).
constexpr int kConsoleBytesPerPass = 256;

constexpr uint32_t kBootloaderRtcSignature = 0x71a21877;

// the boot signature for the UF2 bootloader, then a reset
void reset_to_uf2_bootloader() {
	PWR->CR1 = PWR->CR1 | PWR_CR1_DBP; // the backup domain writable
	RTC->BKP0R = kBootloaderRtcSignature;
	NVIC_SystemReset();
}

// string length up to a 0 or a byte >= 0xf8 (erased flash), at most len (as pconnection.c
// counted it: a string that ends in 0xff loses its last character, B13)
int strlenmax(const unsigned char* s, int len) {
	const unsigned char* s0 = s;
	while (*s++ && *s < 0xf8 && s <= s0 + len) {
	}
	return static_cast<int>(s - s0) - 1;
}

uint32_t float_bits(float f) {
	uint32_t u;
	std::memcpy(&u, &f, sizeof u);
	return u;
}

uint32_t addr32(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

uint16_t u16(std::span<const uint8_t> p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// the console's stream (console.hpp kStreams): how many bytes follow the last upload command, and
// where they go: F a preset, i an engine package; none: a refused upload's, taken and dropped (so
// that not one of them is read as a command)
uint32_t upload_len = 0;
enum class Upload : uint8_t { none,
	preset,
	module };
Upload upload = Upload::none;

// the engine-module installer (Stci, module_store.hpp): one package at a time, fed in pieces of up
// to 256 bytes; its replies go where Stci's went
modules::Installer installer{modules::storage(), modules::target()};
uint8_t module_chunk[256];
uint32_t module_chunk_n = 0;
bool install_reported = false; // its last line printed (the rest of its bytes are dropped)
BaseSequentialStream* install_out = nullptr;

// (out of line: its frame, the installer's, stays off console_pass's, which every command runs on)
__attribute__((noinline)) void install_feed() {
	const uint32_t before = installer.received();
	const modules::Installer::Status st = installer.feed(module_chunk, module_chunk_n);
	module_chunk_n = 0;
	if (install_reported) return;
	if (st == modules::Installer::Status::failed) {
		install_reported = true;
		chprintf(install_out, "m err %s\r\n", installer.reason());
	} else if (st == modules::Installer::Status::running && installer.received() / 4096 != before / 4096) {
		chprintf(install_out, "m %lu %08lx\r\n", static_cast<unsigned long>(installer.received()), static_cast<unsigned long>(installer.running_crc()));
	} else if (st == modules::Installer::Status::verified) {
		// every byte came and was checked: now its slot is erased and written (on the board 2.2 s
		// at most for the erase, then the image)
		chprintf(install_out, "m write %d\r\n", installer.slot());
		install_reported = true;
		if (installer.commit() == modules::Installer::Status::done) {
			const nscpkg::ModuleHeader& m = installer.header();
			chprintf(install_out, "m ok %d %s %s %lu\r\n", installer.slot(), m.id, m.version, static_cast<unsigned long>(m.abi));
		} else {
			chprintf(install_out, "m err %s\r\n", installer.reason());
		}
	}
}

// Stco's first line: what an engine may take on this board (module_host.hpp: the synth's arenas,
// the stack an engine's call may take, the voices), for a packager and a host to read, not copy:
// "slot limits hot <bytes> stream <bytes> bulk <bytes> stack <bytes> voices <n> abi <n> image <bytes>"
// (image: the largest a slot holds, this board's store's)
void module_limits(BaseSequentialStream* out) {
	chprintf(out, "slot limits hot %lu stream %lu bulk %lu stack %lu voices %d abi %d image %lu\r\n",
	    static_cast<unsigned long>(modules::kStateArena), static_cast<unsigned long>(modules::kFastArena),
	    static_cast<unsigned long>(modules::kLargeArena), static_cast<unsigned long>(modules::kStackSpare), VOICECOUNT, NSC_ABI,
	    static_cast<unsigned long>(modules::storage().slot_bytes() - modules::kFaultAt));
}

// The handlers of console::kCommands. Each writes its reply to `o`.
struct BoardCommands {
	using Out = Reply;

	// V: the binary stream off; the stream data not sent yet is dropped, a packet the host
	// hasn't fetched stays (a reset under it halted the board, R1/D1)
	static void stop_stream() {
		config.send_usb_bulk = 0;
		chSysLock();
		bduDiscardOutputI(&BDU1);
		chSysUnlock();
	}

	static void dfu(Reply& o, const Request& /*r*/) {
		chprintf(o.stream(), "Resetting to DFU mode...\r\n");
		chThdSleepMilliseconds(2);
	}

	static void bootloader(Reply& o, const Request& /*r*/) {
		chprintf(o.stream(), "Resetting to UF2 bootloader mode...\r\n");
		chThdSleepMilliseconds(2);
		reset_to_uf2_bootloader();
	}

	static void stream_on(Reply& /*o*/, const Request& /*r*/) { config.send_usb_bulk = 1; }

	static void stream_off(Reply& o, const Request& /*r*/) {
		config.send_usb_bulk = 0;
		config.send_midi_monitor = false;
		chprintf(o.stream(), "Stcs\r\n");
	}

	static void monitor_on(Reply& /*o*/, const Request& /*r*/) {
		config.send_usb_bulk = 1;
		config.send_midi_monitor = true;
	}

	static void monitor_off(Reply& /*o*/, const Request& /*r*/) { config.send_midi_monitor = false; }

	// the UID and the device flash are at fixed addresses (integer to pointer casts)
	// NOLINTBEGIN(performance-no-int-to-ptr)
	static void version(Reply& o, const Request& /*r*/) {
		BaseSequentialStream* out = o.stream();
		const uint32_t* uid = reinterpret_cast<const uint32_t*>(UID_BASE);
		chprintf(out, FWVERSION " %08X%08X%08X ", uid[2], uid[1], uid[0]);
		int n = strlenmax(devspec_id->id, sizeof(devspec_id->id) + sizeof(devspec_id->model));
		if (n) o.write(devspec_id->id, n);
		chprintf(out, "\r\n");
		n = strlenmax(calib_dis_force->date, sizeof(calib_dis_force->date));
		if (n) {
			chprintf(out, "Calibration date: ");
			o.write(calib_dis_force->date, n);
			chprintf(out, "\r\n");
		}
		if (config.debug) chprintf(out, "Debug: enabled\r\n");
	}
	// NOLINTEND(performance-no-int-to-ptr)

	static void threads(Reply& o, const Request& /*r*/) {
		static const char* const states[] = {CH_STATE_NAMES};
		BaseSequentialStream* out = o.stream();
		chprintf(out, "stklimit    stack     addr   unused refs prio     state         name\r\n");
		thread_t* tp = chRegFirstThread();
		do {
			// (above its stack guard: the running thread's, this one's, is no-access, cfg/chconf.h)
			const char* stk = reinterpret_cast<const char*>(tp->wabase) + PORT_GUARD_PAGE_SIZE;
			int nfree = 0;
			while (*stk == 0x55) {
				nfree++;
				stk++;
			}
			chprintf(out, "%08lx %08lx %08lx %8lu %4lu %4lu %9s %12s\r\n", addr32(tp->wabase), addr32(tp->ctx.sp),
			    addr32(tp), nfree, static_cast<uint32_t>(tp->refs) - 1, static_cast<uint32_t>(tp->hdr.pqueue.prio),
			    states[tp->state], tp->name == nullptr ? "" : tp->name);
			tp = chRegNextThread(tp);
		} while (tp != nullptr);
	}

	// the active tuning and every key's pitch (read only, src/synth/tuning.h)
	static void tuning(Reply& o, const Request& /*r*/) { synth_tuning_print(o.stream()); }

	// the key layout and the board's face, what its control buttons do (read only,
	// synth_control.cpp synth_layout_print)
	static void layout(Reply& o, const Request& /*r*/) { synth_layout_print(o.stream()); }

	// the CONFIG UF2 for Save to Striso (read only: built, not written; synth_config_uf2_print)
	static void config_uf2(Reply& o, const Request& /*r*/) { synth_config_uf2_print(o.stream()); }

	// press a settings key (the whitelist: synth_settings_key in synth_control.cpp)
	static void settings_key(Reply& o, const Request& r) {
		const int ok = synth_settings_key(r.payload[0]);
		chprintf(o.stream(), "K %s %d\r\n", ok ? "ok" : "err", r.payload[0]);
	}

	// turn a settings dial to a value (synth_dial_set in synth_control.cpp): the dial, then the
	// value as float32 little endian
	static void set_dial(Reply& o, const Request& r) {
		const std::span<const uint8_t> p = r.payload;
		const uint32_t u = static_cast<uint32_t>(p[1]) | (static_cast<uint32_t>(p[2]) << 8) |
		    (static_cast<uint32_t>(p[3]) << 16) | (static_cast<uint32_t>(p[4]) << 24);
		float v;
		std::memcpy(&v, &u, sizeof v);
		synth_dial_set(p[0], v, o.stream());
	}

	// put an engine on a voice key: the key, the voice entry (16 bit LE; 0xFFFF none, 0xFFFE the
	// factory engine), synth_voice_key_assign in synth_control.cpp
	static void voice_key_assign(Reply& o, const Request& r) {
		synth_voice_key_assign(r.payload[0], r.payload[1] | r.payload[2] << 8, o.stream());
	}

	// the voice keys and the config edits that would keep them (read only), synth_control.cpp
	static void voice_keys(Reply& o, const Request& /*r*/) { synth_voice_keys_print(o.stream()); }

	// the settings-key layout (read only): "X keys <n>", a line per key, "X end"
	static void settings_layout(Reply& o, const Request& /*r*/) { synth_settings_keys_print(o.stream()); }

	// the board's state in one line (read only), format in synth_control.cpp
	static void state(Reply& o, const Request& /*r*/) { synth_state_print(o.stream()); }

	// the state's change counter: goes up when anything StcY or the lists show changed
	static void state_counter(Reply& o, const Request& /*r*/) {
		chprintf(o.stream(), "y %lu\r\n", static_cast<unsigned long>(synth_state_counter()));
	}

	// the synth engine's profile per section since the last read
	static void profile(Reply& o, const Request& /*r*/) { synth_profile_print(o.stream()); }

	// the current voice's live parameters (target 0), the master effects' (target 1)
	static void voice_params(Reply& o, const Request& /*r*/) { synth_params_print(o.stream(), 0); }
	static void fx_params(Reply& o, const Request& /*r*/) { synth_params_print(o.stream(), 1); }

	// the hero parameters of the current voice and of the effects
	static void heroes(Reply& o, const Request& /*r*/) { synth_heroes_print(o.stream()); }

	// the current voice's parameters for people: icon, label, hover text (awva's ParamDesc)
	static void words(Reply& o, const Request& /*r*/) { synth_words_print(o.stream()); }

	// the global touch parameters (target 2), in synth_params_print's line format: "index name
	// group min max value kind", floats as hex bits
	static void touch_params(Reply& o, const Request& /*r*/) {
		BaseSequentialStream* out = o.stream();
		chprintf(out, "params 2 touch %d\r\n", synth_touch_count());
		for (int i = 0; i < synth_touch_count(); i++) {
			float lo, hi;
			const char* name = synth_touch_info(i, &lo, &hi);
			chprintf(out, "%d %s touch %08lx %08lx %08lx 0\r\n", i, name, float_bits(lo), float_bits(hi),
			    float_bits(synth_touch_get(i)));
		}
	}

	// the per-key sensitivity factors (target 3)
	static void key_params(Reply& o, const Request& /*r*/) {
		BaseSequentialStream* out = o.stream();
		chprintf(out, "params 3 keys %d\r\n", buttonKeyCount());
		for (int n = 0; n < buttonKeyCount(); n++) {
			char name[4];
			put_button_name(n, name);
			name[3] = 0;
			chprintf(out, "%d %s keys %08lx %08lx %08lx 0\r\n", n, name, float_bits(0.1f), float_bits(10.0f),
			    float_bits(buttonGetKeyFactor(n)));
		}
	}

	// set a parameter: target, index, float32 little endian; a reply only if it was refused
	static void set_param(Reply& o, const Request& r) {
		const std::span<const uint8_t> p = r.payload;
		const uint32_t u = static_cast<uint32_t>(p[2]) | (static_cast<uint32_t>(p[3]) << 8) |
		    (static_cast<uint32_t>(p[4]) << 16) | (static_cast<uint32_t>(p[5]) << 24);
		float v;
		std::memcpy(&v, &u, sizeof v);
		int ok = 0;
		if (p[0] == 2) {
			ok = synth_touch_set(p[1], v);
		} else if (p[0] == 3) {
			ok = buttonSetKeyFactor(p[1], v);
		} else {
			ok = synth_param_set(p[0], p[1], v);
		}
		if (!ok) chprintf(o.stream(), "Q err %d %d\r\n", p[0], p[1]);
	}

	// the voices, a line each ("<'*' or ' '> <n> <engine>[:<preset>]", '*' marks the current one),
	// then "v end"
	static void voices(Reply& o, const Request& /*r*/) {
		for (int n = 0; n < synth_num_voices(); n++) {
			const char* preset;
			const char* name = synth_voice_name(n, &preset);
			chprintf(o.stream(), "%c %d %s%s%s\r\n", n == synth_current_voice() ? '*' : ' ', n, name,
			    preset ? ":" : "", preset ? preset : "");
		}
		chprintf(o.stream(), "v end\r\n");
	}

	// select voice code - 0x80 (entries 0..127)
	static void select_voice(Reply& o, const Request& r) { select(o, r.code - 0x80); }

	// select voice n, two bytes little endian (any entry: the voice list outgrew 0x80 + n)
	static void select_voice_n(Reply& o, const Request& r) { select(o, r.payload[0] | r.payload[1] << 8); }

	static void select(Reply& o, int n) {
		if (synth_select_voice(n)) {
			const char* preset;
			const char* name = synth_voice_name(n, &preset);
			chprintf(o.stream(), "voice %d %s%s%s\r\n", n, name, preset ? ":" : "", preset ? preset : "");
		} else {
			chprintf(o.stream(), "no voice %d\r\n", n);
		}
	}

	// the synth DSP's load since the last read, in CPU cycles per block
	static void load(Reply& o, const Request& /*r*/) {
		chSysLock();
		const uint64_t sum = synth_load.sum;
		const uint32_t peak = synth_load.peak;
		const uint32_t blocks = synth_load.blocks;
		synth_load.sum = 0;
		synth_load.peak = 0;
		synth_load.blocks = 0;
		chSysUnlock();
		chprintf(o.stream(), "synth blocks %lu avg %lu peak %lu budget %lu cycles\r\n", blocks,
		    blocks ? static_cast<uint32_t>(sum / blocks) : 0, peak, SYNTH_BLOCK_CYCLES);
	}

	// USB audio status and statistics since the last U
	static void audio_status(Reply& o, const Request& /*r*/) { usb_audio_print_status(o.stream()); }

	// the USB audio ring target: 3 ASCII digits, frames (49..256; 000: just report it), e.g.
	// Stct072
	static void audio_target(Reply& o, const Request& r) {
		int n = 0;
		int ok = 1;
		for (int i = 0; i < 3; i++) {
			if (r.payload[i] < '0' || r.payload[i] > '9') ok = 0;
			n = n * 10 + (r.payload[i] - '0');
		}
		if (ok && n > 0) usb_audio_set_target(n);
		chprintf(o.stream(), "usb audio target %d frames (%d us)%s\r\n", usb_audio_target(),
		    usb_audio_target() * 1000 / 48, ok ? "" : ": not 3 digits, unchanged");
	}

	// USB audio latency. '1': a marker in the next packet (usb_audio.h; the reply comes once it
	// was sent, PExReceive), else an echo ("usb audio echo: held <us> us") for the console's
	// round trip
	static void audio_latency(Reply& o, const Request& r) {
		if (r.payload[0] == '1') {
			if (!usb_audio_marker_request()) chprintf(o.stream(), "usb audio marker: busy\r\n");
		} else {
			usb_audio_echo(o.stream());
		}
	}

	// USB audio source: the test tone on or off (the jack keeps the synth)
	static void audio_tone(Reply& o, const Request& /*r*/) {
		usb_audio_set_tone(!usb_audio_tone());
		chprintf(o.stream(), "usb audio source: %s\r\n",
		    usb_audio_tone() ? "test tone (L 1 kHz, R 500 Hz, -6 dBFS)" : "synth");
	}

	// every key's calibration back to the default (prints the old values first)
	static void calibration_reset(Reply& o, const Request& /*r*/) { buttonSetCalibration(o.stream()); }

	// the key scanner's counters since boot (read only)
	static void scanner_stats(Reply& o, const Request& /*r*/) { buttonPrintStats(o.stream()); }
	// the engines the slots' modules give, every slot's outcome (striso-live docs/flows.md section 10)
	static void engines(Reply& o, const Request& /*r*/) { synth_engines_report(o.stream()); }

	// every button's zero_offset, c_force and factor (read only)
	static void scanner_keys(Reply& o, const Request& /*r*/) { buttonPrintKeys(o.stream()); }

	// the control thread's inbox, per lane (read only, R23): "q lanes <n> capacity <events>", then
	// a line per lane "q <lane> drops <refused> max <most held> <thread>", the sending thread's
	// name last (it may hold spaces), "-" for a lane not used yet; then MIDI 2.0 out over USB:
	// "q ump_out drops <n> held_back <n> note_offs_waited <n> note_offs_waiting <n>" (a Note Off
	// is never dropped: it waits for room). Counted since boot.
	static void inbox_stats(Reply& o, const Request& /*r*/) {
		static messaging::LaneStats s[messaging::kLanes]; // static: off main's stack
		messaging::lane_stats(s);
		BaseSequentialStream* out = o.stream();
		chprintf(out, "q lanes %u capacity %u\r\n", static_cast<unsigned>(messaging::kLanes),
		    static_cast<unsigned>(messaging::kLaneCapacity));
		for (std::size_t i = 0; i < messaging::kLanes; i++) {
			chprintf(out, "q %u drops %lu max %lu %s\r\n", static_cast<unsigned>(i), static_cast<unsigned long>(s[i].drops),
			    static_cast<unsigned long>(s[i].max_depth), s[i].owner != nullptr ? s[i].owner : "-");
		}
		uint32_t drops = 0, held = 0, waited = 0;
		int waiting = 0;
		synth_ump_out_stats(&drops, &held, &waited, &waiting);
		chprintf(out, "q ump_out drops %lu held_back %lu note_offs_waited %lu note_offs_waiting %d\r\n",
		    static_cast<unsigned long>(drops), static_cast<unsigned long>(held), static_cast<unsigned long>(waited), waiting);
	}

	// the sound presets (presets.h): the list, one's text, an upload (its bytes follow: the
	// console's stream), a delete, one as the sound
	static void presets_list(Reply& o, const Request& /*r*/) { ::presets_list(o.stream()); }
	static void preset_print(Reply& o, const Request& r) { ::presets_print(o.stream(), u16(r.payload)); }
	static void preset_write(Reply& o, const Request& r) {
		const std::span<const uint8_t> p = r.payload;
		const uint32_t len = static_cast<uint32_t>(p[1]) | (static_cast<uint32_t>(p[2]) << 8) | (static_cast<uint32_t>(p[3]) << 16) |
		    (static_cast<uint32_t>(p[4]) << 24);
		upload_len = ::presets_write_begin(o.stream(), p[0], len);
		upload = Upload::preset;
	}
	// the stream after F or i (console.hpp kStreams), to its upload
	static uint32_t stream_length() { return upload_len; }
	static void stream_byte(uint8_t c) {
		switch (upload) {
		case Upload::preset: ::presets_write_byte(c); break;
		case Upload::module: module_byte(c); break;
		case Upload::none: break; // (a refused upload's bytes)
		}
	}
	static void stream_end(Reply& o, bool complete) {
		if (upload == Upload::preset) ::presets_write_end(o.stream(), complete ? 1 : 0);
		if (upload == Upload::module) module_end(complete);
		upload = Upload::none;
	}
	static void preset_delete(Reply& o, const Request& r) { ::presets_delete(o.stream(), u16(r.payload)); }
	static void preset_open(Reply& o, const Request& r) { ::presets_open(o.stream(), u16(r.payload)); }
	// Stci: an engine package follows (dest 's': into a slot; length, 32 bit LE): "m begin ok
	// <image tag> <free slots>", then while it comes "m <bytes> <crc32 so far>" every 4 KB; at its
	// end, every check passed, "m write <slot>" (now the slot is erased and written: the synth is
	// held from the image's start to here) and "m ok <slot> <id> <version> <abi>"; or, at the first
	// problem, "m err <reason>" (its remaining bytes are still taken and dropped; so are a refused
	// one's; a package refused before "m write" left every slot as it was).
	// research/board_engine_modules.md section 4.2.
	static void module_install(Reply& o, const Request& r) {
		BaseSequentialStream* out = o.stream();
		const std::span<const uint8_t> p = r.payload;
		const uint32_t length = p[1] | p[2] << 8 | p[3] << 16 | static_cast<uint32_t>(p[4]) << 24;
		// the package's bytes are taken whatever the answer: refused, they are dropped
		upload_len = length;
		upload = Upload::none;
		if (p[0] != 's') {
			chprintf(out, "m err dest %c: only 's' (a slot)\r\n", p[0] >= 0x20 && p[0] < 0x7f ? p[0] : '?');
			return;
		}
		if (installer.status() == modules::Installer::Status::running) {
			chprintf(out, "m err busy\r\n");
			return;
		}
		if (!installer.begin(length, modules::erase_guard())) {
			chprintf(out, "m err %s\r\n", installer.reason());
			return;
		}
		int free = 0;
		for (int k = 0; k < modules::kSlots; k++) {
			const modules::SlotState st = modules::inspect(modules::storage(), k, modules::target()).state;
			free += st == modules::SlotState::empty || st == modules::SlotState::partial;
		}
		chprintf(out, "m begin ok %s %d\r\n", modules::target().tag, free);
		upload = Upload::module;
		module_chunk_n = 0;
		install_reported = false;
		install_out = out;
	}
	static void module_byte(uint8_t c) {
		module_chunk[module_chunk_n++] = c;
		if (module_chunk_n == sizeof module_chunk || installer.received() + module_chunk_n == installer.length()) install_feed();
	}
	// every byte came (the last piece was fed with it), or the stream stopped coming (below: it
	// says for how long)
	static void module_end(bool complete);

	// Stcb: bank 2's flash controller, read only (bank2_flash.h diag()): what an install's erase
	// and writes met on the board, and the protection and option state they depend on; nothing is
	// written. Three lines (the sr2 after "ended": when the operation ended, before its flags
	// were cleared):
	//   "bank2 writes on|off cr2 <hex> sr2 <hex> optsr <hex> wpsn2 <hex> prar2 <hex> scar2 <hex>"
	//   "bank2 erase <n> failed <n>[ last sector <k> <why> <ms> ms ended sr2 <hex>]"
	//   "bank2 program <n> failed <n>[ last sector <k> offset <hex> <why> <ms> ms ended sr2 <hex>]"
	static void bank2_state(Reply& o, const Request& /*r*/) {
		BaseSequentialStream* out = o.stream();
		static bank2::Diag d; // (off main's stack)
		bank2::diag(&d);
		const auto h = [](uint32_t v) { return static_cast<unsigned long>(v); };
		chprintf(out, "bank2 writes %s cr2 %08lx sr2 %08lx optsr %08lx wpsn2 %08lx prar2 %08lx scar2 %08lx\r\n", d.writes ? "on" : "off",
		    h(d.cr2), h(d.sr2), h(d.optsr), h(d.wpsn2), h(d.prar2), h(d.scar2));
		chprintf(out, "bank2 erase %lu failed %lu", h(d.erase.count), h(d.erase.failures));
		if (d.erase.count)
			chprintf(out, " last sector %d %s %lu ms ended sr2 %08lx", d.erase.sector, d.erase.why ? d.erase.why : "-", h(d.erase.ms),
			    h(d.erase.sr2_end));
		chprintf(out, "\r\nbank2 program %lu failed %lu", h(d.program.count), h(d.program.failures));
		if (d.program.count)
			chprintf(out, " last sector %d offset %05lx %s %lu ms ended sr2 %08lx", d.program.sector, h(d.program.offset),
			    d.program.why ? d.program.why : "-", h(d.program.ms), h(d.program.sr2_end));
		chprintf(out, "\r\n");
	}

	// Stco: the limits ("slot limits ...", module_limits), the slots, a line each, then "slot end":
	// "slot <k> empty", "slot <k> partial" (an install that didn't finish), "slot <k> <id> <version>
	// <abi> <bytes> ok" or the same with "disabled: <reason>" for one that may not run (its bytes kept)
	static void module_slots(Reply& o, const Request& /*r*/) {
		BaseSequentialStream* out = o.stream();
		module_limits(out);
		for (int k = 0; k < modules::kSlots; k++) {
			const modules::SlotInfo& in = modules::inspect(modules::storage(), k, modules::target());
			if (in.state == modules::SlotState::empty || in.state == modules::SlotState::partial) {
				chprintf(out, "slot %d %s\r\n", k, in.state == modules::SlotState::empty ? "empty" : "partial");
				continue;
			}
			const nscpkg::ModuleHeader& m = in.header;
			if (in.state == modules::SlotState::ok)
				chprintf(out, "slot %d %s %s %lu %lu ok\r\n", k, m.id, m.version, static_cast<unsigned long>(m.abi), static_cast<unsigned long>(m.image_size));
			else // (disabled: a module's header, whole, which is all inspect() sets it after)
				chprintf(out, "slot %d %s %s %lu %lu disabled: %s\r\n", k, m.id, m.version, static_cast<unsigned long>(m.abi),
				    static_cast<unsigned long>(m.image_size), in.reason.text);
		}
		chprintf(out, "slot end\r\n");
	}

	// Stcz: erase a slot (two digits, Stcz07): a line "m lost <j>" for each neighbour it lost
	// (module_store.hpp Erased), then "m erased <k>" or "m err <reason>"
	static void module_erase(Reply& o, const Request& r) {
		BaseSequentialStream* out = o.stream();
		const auto digit = [](uint8_t c) { return c >= '0' && c <= '9' ? c - '0' : -100; };
		const int k = digit(r.payload[0]) * 10 + digit(r.payload[1]);
		if (installer.status() == modules::Installer::Status::running) {
			chprintf(out, "m err busy\r\n");
		} else if (!modules::valid_slot(k)) {
			const auto shown = [](uint8_t c) { return c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?'; };
			chprintf(out, "m err no slot %c%c (slots 00..%02d)\r\n", shown(r.payload[0]), shown(r.payload[1]), modules::kSlots - 1);
		} else {
			const modules::Erased e = modules::erase_slot(modules::storage(), k, modules::erase_guard(), modules::target());
			for (int j = 0; j < modules::kSlots; j++)
				if (e.lost & (1u << j)) chprintf(out, "m lost %d\r\n", j);
			if (e.erased) chprintf(out, "m erased %d\r\n", k);
			else chprintf(out, "m err erase failed\r\n");
		}
	}

	// a raw key scan recording: 2 ASCII digits, the seconds to record (StcR05), or 00: send the
	// last recording (striso record-raw; key_scanner.h)
	static void scanner_record(Reply& o, const Request& r) {
		const std::span<const uint8_t> p = r.payload;
		if (p[0] >= '0' && p[0] <= '9' && p[1] >= '0' && p[1] <= '9') {
			ks_capture(o.stream(), (p[0] - '0') * 10 + (p[1] - '0'));
		} else {
			chprintf(o.stream(), "R err not 2 digits\r\n");
		}
	}
};

Reply reply{&BDU1, kWriteTimeout};
console::Console<BoardCommands> board_console{reply, kStale};

// a stream cut off says how long it had stopped and how far it came: "m err timeout: no byte for
// <ms> ms at <bytes> of <length>"
void BoardCommands::module_end(bool complete) {
	if (complete) return;
	const uint32_t came = installer.received() + module_chunk_n;
	installer.abandon("timeout");
	module_chunk_n = 0;
	if (!install_reported) {
		chprintf(install_out, "m err timeout: no byte for %lu ms at %lu of %lu\r\n",
		    static_cast<unsigned long>(TIME_I2MS(board_console.cut_gap())), static_cast<unsigned long>(came),
		    static_cast<unsigned long>(installer.length()));
	}
	install_reported = true;
}

} // namespace

extern "C" {

void InitPConnection(void) {
	// the descriptor strings
	init_usb_descriptor();

	mduObjectInit(&MDU1);
	mduStart(&MDU1, &midiusbcfg);
	bduObjectInit(&BDU1);
	bduStart(&BDU1, &bulkusbcfg);

	// the USB driver, then the bus pull-up on D+; the delay: no need to unplug the cable after a
	// reset
	usbDisconnectBus(midiusbcfg.usbp);
	chThdSleepMilliseconds(500);
	usbStart(midiusbcfg.usbp, &usbcfg);
	usbConnectBus(midiusbcfg.usbp);
}

// a byte, then the console's stale interval counted from when it was handled: an install's sector
// erase holds this thread for seconds, its next bytes waiting in the USB queue (console.hpp ready())
void PExReceiveByte(unsigned char c) {
	(void)board_console.feed(c, chVTGetSystemTimeX());
	board_console.ready(chVTGetSystemTimeX());
}

// PExReceive's parts, each out of line: the console's handlers run below the first (the bytes),
// and the others' frames (an upload's end, MIDI in's messages) would be on their paths of main's
// stack (1 KB) too
__attribute__((noinline)) static void console_pass() {
	// the console's bytes from the host, a bounded share a pass (the byte: static, not in the
	// frame below the handlers)
	static uint8_t c;
	for (int i = 0; i < kConsoleBytesPerPass && chnReadTimeout(&BDU1, &c, 1, TIME_IMMEDIATE); i++) {
		PExReceiveByte(c);
	}
}

__attribute__((noinline)) static void console_poll() {
	board_console.poll(chVTGetSystemTimeX()); // (an upload that stopped: its reply now)
}

__attribute__((noinline)) static void marker_pass() {
	// the reply to a latency marker, once it went out
	reply.begin();
	usb_audio_marker_poll(reply.stream());
}

__attribute__((noinline)) static void midi_in_pass() {
	// USB MIDI events from the host, a whole transfer at a time (midi_in_parser.hpp). The copy is
	// static: on main's stack (1 KB) it would add to every path below main (only main calls this).
	static uint8_t ev[MIDI_USB_BUFFERS_SIZE];
	for (;;) {
		size_t n;
		chSysLock();
		if (ibqGetFullBufferTimeoutS(&MDU1.ibqueue, TIME_IMMEDIATE) != MSG_OK) {
			chSysUnlock();
			break;
		}
		n = static_cast<size_t>(MDU1.ibqueue.top - MDU1.ibqueue.ptr);
		std::memcpy(ev, MDU1.ibqueue.ptr, n);
		ibqReleaseEmptyBufferS(&MDU1.ibqueue);
		chSysUnlock();
		if (midi_usb_ump()) {
			// USB MIDI 2.0 (alt 1): Universal MIDI Packets, little-endian words, whole in a transfer
			static uint32_t words[MIDI_USB_BUFFERS_SIZE / 4];
			const int nw = static_cast<int>(n / 4);
			for (int i = 0; i < nw; i++)
				words[i] = static_cast<uint32_t>(ev[4 * i]) | static_cast<uint32_t>(ev[4 * i + 1]) << 8 |
				    static_cast<uint32_t>(ev[4 * i + 2]) << 16 | static_cast<uint32_t>(ev[4 * i + 3]) << 24;
			(void)UmpInMsgHandler(MIDI_DEVICE_USB_DEVICE, words, nw);
		} else {
			midi_in::MidiInParser::transfer(std::span<const uint8_t>(ev, n), [](const midi_in::Event& e) {
				MidiInMsgHandler(MIDI_DEVICE_USB_DEVICE, e.port, e.status, e.data1, e.data2);
			});
		}
	}
}

void PExReceive(void) {
	console_pass();
	console_poll();
	marker_pass();
	midi_in_pass();
}

} // extern "C"
