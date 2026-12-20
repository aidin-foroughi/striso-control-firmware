/*
 * The USB console's grammar: "Stc", a command byte, then the command's payload if it has one.
 * The protocol is the one Striso Live (striso-proto) and the board tool (tools/striso) speak; the reply lines are
 * the handlers' (console.cpp) and are byte for byte what pconnection.c printed.
 *
 * HAL free, so the grammar is tested and fuzzed on the PC (tests/test_console.cpp): the board's
 * handlers and output stream are console.cpp's, the tests bring their own.
 *
 * - kCommands<H> is the one table of commands: code, payload length, handler, flags. H gives the
 *   handlers (static functions) and their output type H::Out.
 * - Console<H>::feed() takes one byte at a time. A prefix or a payload that stops arriving for
 *   longer than the stale interval is dropped (a short command, a killed tool, a USB
 *   re-enumeration in between: R6), so it can't swallow the next command's bytes. An 'S' inside a
 *   partial prefix starts the prefix again ("SStcV": R5). Payload bytes are never read as
 *   commands, and nothing but a whole "Stc" prefix starts a command.
 * - A kStreams command (F: an upload) is followed by raw bytes: after it ran, H::stream_length()
 *   says how many it took (0: none, it refused). They go to H::stream_byte() and are never
 *   commands; after the last, H::stream_end(out, true). A stream that stops arriving for longer
 *   than the stale interval ends with H::stream_end(out, false) (at the next byte, or at poll()
 *   once the interval is over; cut_gap() says how long it had stopped), and the byte after the
 *   gap is read as a command's again.
 * - The stale interval is the host's silence, not the board's own work: it counts from ready(),
 *   which the board calls once it has handled a byte. A byte can keep the board busy for seconds
 *   (an engine install's sector erase: 1.1 to 2.2 s on the H743) while the host's next bytes
 *   wait in the USB queue; counted from the byte's arrival, that wait cut the install off ("m err
 *   timeout", the first install on the board).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace console {

enum Flags : uint8_t {
	kNone = 0,
	// Destroys state or resets the board: C (every key's calibration), B (into the UF2 bootloader),
	// D. R7 proposes a confirmation payload for them; that changes the protocol, so it is not done.
	kDangerous = 1u << 0,
	// The binary stream is turned off and its unsent output dropped before the reply (V: a host
	// that connects asks for the version first, and must not get a stream left on before it).
	kStopsStream = 1u << 1,
	// The command is every byte 0x80..0xFF, its code included in the request (voice 0x80 + n:
	// entries 0..127; W selects any entry).
	kHighBytes = 1u << 2,
	// Raw bytes follow the command (an upload): H::stream_length() of them, see above.
	kStreams = 1u << 3,
};

inline constexpr size_t kMaxPayload = 6;

struct Request {
	uint8_t code;
	std::span<const uint8_t> payload;
};

template <class Out>
struct Command {
	uint8_t code;
	uint8_t payload_len;
	void (*run)(Out&, const Request&);
	uint8_t flags;
};

// clang-format off
template <class H>
inline constexpr Command<typename H::Out> kCommands[] = {
	// code  payload  handler                  flags          reply
	{'D',    0, &H::dfu,                    kDangerous},   // "Resetting to DFU mode..." (no DFU)
	{'B',    0, &H::bootloader,             kDangerous},   // a line, then the UF2 bootloader
	{'S',    0, &H::stream_on,              kNone},        // none: the binary stream on
	{'s',    0, &H::stream_off,             kNone},        // "Stcs": the stream and the monitor off
	{'M',    0, &H::monitor_on,             kNone},        // none: the stream and the MIDI monitor on
	{'m',    0, &H::monitor_off,            kNone},        // none
	{'V',    0, &H::version,                kStopsStream}, // version, UID, id, calibration date
	{'I',    0, &H::threads,                kNone},        // the thread list
	{'N',    0, &H::tuning,                 kNone},        // the tuning and every key's pitch
	{'G',    0, &H::layout,                 kNone},        // the key layout and the board's face: "layout ...", a line per key, the face's, "layout end"
	{'c',    0, &H::config_uf2,             kNone},        // Save to Striso's CONFIG UF2: "c uf2 <bytes>", hex lines, "c end" | "c err <why>"
	{'K',    1, &H::settings_key,           kNone},        // key id: "K ok|err <id>"
	{'T',    5, &H::set_dial,               kNone},        // dial, float32 LE: "T <name> <value>" | "T err <dial>"; 255: the list
	{'X',    0, &H::settings_layout,        kNone},        // the settings-key layout
	{'A',    3, &H::voice_key_assign,       kNone},        // key, voice entry (LE): "A ok <key> <engine> <preset>" | "A err <why> <key>"
	{'a',    0, &H::voice_keys,             kNone},        // the voice keys and the config edits that keep them
	{'Y',    0, &H::state,                  kNone},        // the board's state in one line
	{'y',    0, &H::state_counter,          kNone},        // "y <n>"
	{'P',    0, &H::profile,                kNone},        // the synth's profile since the last P
	{'p',    0, &H::voice_params,           kNone},        // the current voice's parameters
	{'f',    0, &H::fx_params,              kNone},        // the effects' parameters
	{'H',    0, &H::heroes,                 kNone},        // "H <voice> <name>... | <fx name>..."
	{'w',    0, &H::words,                  kNone},        // the current voice's parameters' icon, label, hover: "words ..." lines, "words end"
	{'g',    0, &H::touch_params,           kNone},        // the touch parameters (target 2)
	{'k',    0, &H::key_params,             kNone},        // the key factors (target 3)
	{'Q',    6, &H::set_param,              kNone},        // target, index, float32 LE: "Q err" or none
	{'v',    0, &H::voices,                 kNone},        // the voices, '*' the current one
	{0x80,   0, &H::select_voice,           kHighBytes},   // "voice <n> ..." or "no voice <n>" (n < 128)
	{'W',    2, &H::select_voice_n,         kNone},        // n, 16 bit LE: the same reply, any entry
	{'L',    0, &H::load,                   kNone},        // the synth's load since the last L
	{'U',    0, &H::audio_status,           kNone},        // USB audio statistics
	{'t',    3, &H::audio_target,           kNone},        // 3 digits: "usb audio target ..."
	{'l',    1, &H::audio_latency,          kNone},        // '1' a marker, else an echo
	{'u',    0, &H::audio_tone,             kNone},        // the test tone on/off
	{'C',    0, &H::calibration_reset,      kDangerous},   // every key's calibration to the default
	{'E',    0, &H::scanner_stats,          kNone},        // the key scanner's counters
	{'Z',    0, &H::scanner_keys,           kNone},        // every button's calibration state
	{'R',    2, &H::scanner_record,         kNone},        // 2 digits: record seconds, 00 dump
	{'q',    0, &H::inbox_stats,            kNone},        // the inbox's lanes: drops, max depth (R23)
	{'J',    0, &H::presets_list,           kNone},        // the sound presets: "J <id> <engine> <version> <title>|<description>"..., "J end <n>"
	{'j',    2, &H::preset_print,           kNone},        // id (LE): its text, "j <id> <len>", the lines, "j end"
	{'F',    5, &H::preset_write,           kStreams},     // kind, length (LE), then the bytes: "F ok <id>" | "F err <why>"
	{'x',    2, &H::preset_delete,          kNone},        // id (LE): "x ok <id>" | "x err <why>"
	{'O',    2, &H::preset_open,            kNone},        // id (LE): the sound loaded, "O ok <id> ..." | "O err <why>"
	{'i',    5, &H::module_install,         kStreams},     // dest ('s' slot), length (LE), then the package: "m ..." lines
	{'o',    0, &H::module_slots,           kNone},        // the engine-module slots: "slot <k> ..." lines, "slot end"
	{'z',    2, &H::module_erase,           kDangerous},   // slot, 2 digits: "m erased <k>" | "m err <why>"
	{'e',    0, &H::engines,                kNone},        // the slots' engines: "e ..." lines, "e end"
	{'b',    0, &H::bank2_state,            kNone},        // bank 2's flash controller, read only: two "bank2 ..." lines
};
// clang-format on

template <class Out>
constexpr const Command<Out>* find(std::span<const Command<Out>> table, uint8_t c) {
	for (const Command<Out>& e : table) {
		if (c >= 0x80 ? (e.flags & kHighBytes) != 0 : e.code == c) return &e;
	}
	return nullptr;
}

// unique codes below 0x80, at most one kHighBytes entry (code 0x80), payloads that fit
template <class Out>
constexpr bool valid(std::span<const Command<Out>> table) {
	int high = 0;
	for (size_t i = 0; i < table.size(); i++) {
		const Command<Out>& e = table[i];
		if (e.run == nullptr || e.payload_len > kMaxPayload) return false;
		if ((e.flags & kHighBytes) != 0) {
			if (e.code != 0x80) return false;
			high++;
		} else if (e.code >= 0x80) {
			return false;
		}
		for (size_t j = 0; j < i; j++) {
			if (table[j].code == e.code) return false;
		}
	}
	return high <= 1;
}

template <class H>
class Console {
public:
	using Out = typename H::Out;
	using Cmd = Command<Out>;
	static constexpr std::span<const Cmd> table{kCommands<H>};
	static_assert(valid(table), "console::kCommands: duplicate code, bad payload length or flags");

	// out: where the replies go; stale: a prefix or payload is dropped after this many ticks
	// without a byte
	constexpr Console(Out& out, uint32_t stale) :
	    out_(out), stale_(stale) {}

	// One byte from the host, at time now (system ticks, free running: wraps). Returns the
	// command it completed and ran, or nullptr.
	const Cmd* feed(uint8_t c, uint32_t now) {
		if (state_ != State::idle && now - last_ > stale_) {
			if (state_ == State::stream) {
				cut_gap_ = now - last_;
				out_.begin();
				H::stream_end(out_, false);
			}
			state_ = State::idle;
		}
		last_ = now;
		switch (state_) {
		case State::idle:
			if (c == 'S') state_ = State::s;
			return nullptr;
		case State::s:
			state_ = c == 't' ? State::st : prefix_restart(c);
			return nullptr;
		case State::st:
			state_ = c == 'c' ? State::stc : prefix_restart(c);
			return nullptr;
		case State::stc: {
			state_ = State::idle;
			const Cmd* cmd = find(table, c);
			if (cmd == nullptr) return nullptr;
			code_ = c;
			if (cmd->payload_len == 0) return run(*cmd);
			pending_ = cmd;
			len_ = 0;
			state_ = State::payload;
			return nullptr;
		}
		case State::payload:
			payload_[len_++] = c;
			if (len_ < pending_->payload_len) return nullptr;
			state_ = State::idle;
			return run(*pending_);
		case State::stream:
			H::stream_byte(c);
			if (--stream_left_ == 0) {
				state_ = State::idle;
				out_.begin();
				H::stream_end(out_, true);
			}
			return nullptr;
		}
		return nullptr;
	}

	// at time now, with or without bytes: a stream that stopped arriving ends cut off
	void poll(uint32_t now) {
		if (state_ == State::stream && now - last_ > stale_) {
			cut_gap_ = now - last_;
			state_ = State::idle;
			out_.begin();
			H::stream_end(out_, false);
		}
	}

	// The bytes fed so far are handled, at time now: the stale interval counts from here, not from
	// the last byte's arrival (feed()'s now). The board calls it after every byte: the time a
	// byte's handling took (an erase of seconds) is not the host's silence.
	void ready(uint32_t now) { last_ = now; }

	// no partial prefix, payload or stream pending
	[[nodiscard]] bool idle() const { return state_ == State::idle; }

	// the ticks without a byte after which the last stream was cut off (stream_end(out, false))
	[[nodiscard]] uint32_t cut_gap() const { return cut_gap_; }

private:
	enum class State : uint8_t { idle,
		s,
		st,
		stc,
		payload,
		stream };

	static State prefix_restart(uint8_t c) { return c == 'S' ? State::s : State::idle; }

	// not inlined: the handlers are called through the table here and only here (the build's
	// stack check is told where these indirect calls go, cmake/firmware_checks.cmake)
	// The request is a member, not a temporary in run's frame: that frame is on every handler's
	// path (main's stack on the board, 1 KB), and run isn't re-entered (a handler doesn't feed).
	__attribute__((noinline)) const Cmd* run(const Cmd& cmd) {
		out_.begin();
		if ((cmd.flags & kStopsStream) != 0) H::stop_stream();
		request_ = Request{code_, std::span<const uint8_t>(payload_, cmd.payload_len)};
		cmd.run(out_, request_);
		if ((cmd.flags & kStreams) != 0) {
			stream_left_ = H::stream_length();
			if (stream_left_ > 0) state_ = State::stream;
		}
		return &cmd;
	}

	Out& out_;
	uint32_t stale_;
	uint32_t last_ = 0;
	State state_ = State::idle;
	uint8_t code_ = 0;
	uint8_t len_ = 0;
	const Cmd* pending_ = nullptr;
	uint32_t stream_left_ = 0;
	uint32_t cut_gap_ = 0;
	uint8_t payload_[kMaxPayload] = {};
	Request request_{};
};

} // namespace console
