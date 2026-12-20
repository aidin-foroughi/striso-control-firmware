/*
 * The sound presets on the board (presets.h): the console's preset commands over the preset store
 * (preset_store.hpp on bank 2's sectors 0 and 1, bank2_flash.h) and the synth (synth_presets.hpp). The texts are awva-preset/1
 * (awva/preset.h): a user preset is stored as it came, checked first (it reads, and its engine is
 * on this board).
 *
 * Everything here runs on the main thread, on its 1 KB stack: the large things are static.
 */
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "chprintf.h"

extern "C" {
#include "synth.h"
#include "version.h"
}

#include "awva/preset.h"
#include "bank2_flash.h"
#include "preset_store.hpp"
#include "presets.h"
#include "synth_presets.hpp"

namespace {

// the store's two sectors: bank 2's sectors 0 and 1 (bank2_flash.h). It is there only when the
// build writes bank 2 (STRISO_BANK2_WRITES): without, it isn't even read.
struct StoreFlash {
	static constexpr uint32_t kSectorBytes = bank2::kSectorBytes;
	static constexpr bool kOn = bank2::kWrites;
	static bank2::Sector sector(int s) { return s == 0 ? bank2::Sector::presets_a : bank2::Sector::presets_b; }
	static bool read(int s, uint32_t off, void* dst, uint32_t n) { return bank2::read(sector(s), off, dst, n) == bank2::Status::ok; }
	static bool erase(int s) { return bank2::erase(sector(s)) == bank2::Status::ok; }
	static bool program(int s, uint32_t off, const void* word) {
		uint8_t w[bank2::kWord];
		std::memcpy(w, word, sizeof w);
		return bank2::program(sector(s), off, w) == bank2::Status::ok;
	}
};
using Store = preset_store::Store<StoreFlash>;

// a store operation that may erase or program: the synth runs no module's code meanwhile
// (synth_bank2_writing: a module runs from bank 2)
struct Bank2Writing {
	Bank2Writing() { synth_bank2_writing(1); }
	~Bank2Writing() { synth_bank2_writing(0); }
	Bank2Writing(const Bank2Writing&) = delete;
	Bank2Writing& operator=(const Bank2Writing&) = delete;
};
namespace preset = awva::preset;

Store store;
char text[preset_store::kMaxText + 1]; // a preset's text: an upload, a read, a save
preset::Preset parsed;                 // (static: 5 KB)
preset::Resolved resolved;             // (static: 1.4 KB)

// an upload (StcF) under way
struct Upload {
	uint8_t kind = 0;
	uint32_t len = 0, got = 0;
	const char* refused = nullptr; // set: the bytes are taken and dropped, this is the reply
	int32_t not_ascii = -1;        // the first byte >= 0x80 (on this console such a byte starts a
	                               // binary stream message: it can't be in a J or j reply)
};
Upload up;

constexpr uint32_t kMaxSave = 1024; // a save's {"title", "description"}

volatile int sound_request = 0; // a settings preset's sound, for presets_poll

BaseSequentialStream* S(void* chp) { return static_cast<BaseSequentialStream*>(chp); }

// a word of a list line: no spaces or control characters ("-" for none)
void word(BaseSequentialStream* out, const char* s) {
	if (s == nullptr || *s == 0) {
		chprintf(out, "-");
		return;
	}
	for (; *s; s++) {
		const char c = (*s <= ' ' || *s == 0x7f) ? '_' : *s;
		chprintf(out, "%c", c);
	}
}
// the rest of a line: no control characters (and, in a title, no '|': it ends the title)
void rest(BaseSequentialStream* out, const char* s, bool title = false) {
	for (; s && *s; s++) {
		const char c = *s < ' ' || *s == 0x7f ? ' ' : (title && *s == '|' ? '/' : *s);
		chprintf(out, "%c", c);
	}
}

// a text's lines, its line ends as the console's (\r\n); false if a chunk didn't read
template <class Read> bool print_text(BaseSequentialStream* out, uint32_t len, Read read) {
	char buf[preset_store::kWord];
	bool open_line = false;
	for (uint32_t pos = 0; pos < len; pos += sizeof buf) {
		const uint32_t n = len - pos < sizeof buf ? len - pos : static_cast<uint32_t>(sizeof buf);
		if (!read(pos, buf, n)) {
			if (open_line) chprintf(out, "\r\n");
			return false;
		}
		for (uint32_t i = 0; i < n; i++) {
			if (buf[i] == '\r') continue;
			if (buf[i] == '\n') {
				chprintf(out, "\r\n");
				open_line = false;
			} else {
				chprintf(out, "%c", buf[i]);
				open_line = true;
			}
		}
	}
	if (open_line) chprintf(out, "\r\n");
	return true;
}

// a save's bytes: {"title": ..., "description": ...} (other keys skipped), into p
bool save_fields(const char* s, uint32_t n, preset::Preset& p) {
	preset::detail::Reader r(s, n);
	const bool ok = preset::detail::object(r, [&p](preset::detail::Reader& rr, const preset::Str<preset::NAME>& key) {
		if (key == "title") return rr.string(&p.title);
		if (key == "description") return rr.string(&p.description);
		return rr.skip_value();
	});
	return ok && r.done();
}

// a user preset's text into `text` and parsed into `parsed`
bool read_user(const Store::Entry& e) {
	if (!store.read_text(e, 0, text, e.len)) return false;
	text[e.len] = 0;
	return preset::read(text, e.len, parsed) == preset::Error::none;
}

void names(BaseSequentialStream* out, const char* what, const preset::Str<preset::NAME>* list, int n) {
	if (n == 0) return;
	chprintf(out, "O %s", what);
	for (int i = 0; i < n && i < preset::MAX_REPORTED; i++) {
		chprintf(out, " ");
		word(out, list[i].c_str());
	}
	chprintf(out, "\r\n");
}

// the preset id as the sound; out == nullptr: quietly (a settings preset's sound)
void open(BaseSequentialStream* out, uint16_t id) {
	if (id >= synth_presets::kFactory) {
		const int n = synth_presets::entry_of(id);
		if (n < 0 || !synth_open_voice(n)) {
			if (out) chprintf(out, "O err no preset %u\r\n", static_cast<unsigned>(id));
			return;
		}
		if (out) chprintf(out, "O ok %u voice %d exact\r\n", static_cast<unsigned>(id), n);
		return;
	}
	if (!StoreFlash::kOn) {
		if (out) chprintf(out, "O err store off\r\n");
		return;
	}
	const Store::Entry* e = store.find(id);
	if (e == nullptr) {
		if (out) chprintf(out, "O err no preset %u\r\n", static_cast<unsigned>(id));
		return;
	}
	if (!read_user(*e)) {
		if (out) chprintf(out, "O err unreadable %u\r\n", static_cast<unsigned>(id));
		return;
	}
	int n = -1;
	const int r = synth_presets::load(parsed, resolved, &n);
	if (!out) return;
	if (r == -1) {
		chprintf(out, "O err engine ");
		word(out, parsed.engine.c_str());
		chprintf(out, "\r\n");
		return;
	}
	if (r == -2) {
		chprintf(out, "O err busy\r\n");
		return;
	}
	if (resolved.exact) {
		chprintf(out, "O ok %u voice %d exact\r\n", static_cast<unsigned>(id), n);
		return;
	}
	chprintf(out, "O ok %u voice %d clamped %d skipped %d missing %d\r\n", static_cast<unsigned>(id), n, resolved.num_clamped,
	    resolved.num_skipped, resolved.num_missing);
	names(out, "clamped", resolved.clamped, resolved.num_clamped);
	names(out, "skipped", resolved.skipped, resolved.num_skipped);
}

} // namespace

extern "C" {

void presets_init(void) {
	if (StoreFlash::kOn) store.mount();
}

void presets_list(void* chp) {
	BaseSequentialStream* out = S(chp);
	int count = 0;
	for (int n = 0; n < synth_num_voices(); n++) {
		const char* pname = nullptr;
		const char* engine = synth_voice_name(n, &pname);
		chprintf(out, "J %u ", static_cast<unsigned>(synth_presets::factory_id(n)));
		word(out, engine);
		chprintf(out, " - ");
		rest(out, pname ? pname : engine, true);
		chprintf(out, "|\r\n");
		count++;
	}
	if (!StoreFlash::kOn) {
		chprintf(out, "J store off\r\n");
	} else {
		for (int i = 0; i < store.count(); i++) {
			const Store::Entry& e = store.entry(i);
			chprintf(out, "J %u ", static_cast<unsigned>(e.id));
			if (read_user(e)) {
				word(out, parsed.engine.c_str());
				chprintf(out, " ");
				word(out, parsed.version.c_str());
				chprintf(out, " ");
				rest(out, parsed.title.c_str(), true);
				chprintf(out, "|");
				rest(out, parsed.description.c_str());
			} else {
				chprintf(out, "? - (unreadable)|");
			}
			chprintf(out, "\r\n");
			count++;
		}
	}
	chprintf(out, "J end %d\r\n", count);
}

void presets_print(void* chp, uint16_t id) {
	BaseSequentialStream* out = S(chp);
	if (id >= synth_presets::kFactory) {
		const bool known = synth_presets::entry_of(id) >= 0;
		const char* f = known ? synth_presets::factory_text(id) : nullptr;
		if (f == nullptr) {
			chprintf(out, known ? "j err no text %u\r\n" : "j err no preset %u\r\n", static_cast<unsigned>(id));
			return;
		}
		const uint32_t len = static_cast<uint32_t>(std::strlen(f));
		chprintf(out, "j %u %lu\r\n", static_cast<unsigned>(id), static_cast<unsigned long>(len));
		(void)print_text(out, len, [f](uint32_t pos, char* buf, uint32_t n) {
			std::memcpy(buf, f + pos, n);
			return true;
		});
		chprintf(out, "j end\r\n");
		return;
	}
	if (!StoreFlash::kOn) {
		chprintf(out, "j err store off\r\n");
		return;
	}
	const Store::Entry* e = store.find(id);
	if (e == nullptr) {
		chprintf(out, "j err no preset %u\r\n", static_cast<unsigned>(id));
		return;
	}
	chprintf(out, "j %u %lu\r\n", static_cast<unsigned>(id), static_cast<unsigned long>(e->len));
	const bool ok = print_text(out, e->len, [e](uint32_t pos, char* buf, uint32_t n) { return store.read_text(*e, pos, buf, n); });
	chprintf(out, ok ? "j end\r\n" : "j err unreadable\r\n");
}

uint32_t presets_write_begin(void* chp, uint8_t kind, uint32_t len) {
	up = Upload{kind, len, 0, nullptr};
	if (!StoreFlash::kOn) up.refused = "store off";
	else if (kind != 1 && kind != 2) up.refused = "kind";
	else if (kind == 1 && len > preset_store::kMaxText) up.refused = "too long";
	else if (kind == 2 && len > kMaxSave) up.refused = "too long";
	if (len == 0) {
		presets_write_end(chp, 1);
		return 0;
	}
	return len;
}

void presets_write_byte(uint8_t c) {
	if (c >= 0x80 && up.not_ascii < 0) up.not_ascii = static_cast<int32_t>(up.got);
	if (up.refused == nullptr && up.got < preset_store::kMaxText) text[up.got] = static_cast<char>(c);
	up.got++;
}

} // extern "C"

namespace {

// what a complete upload came to (store_upload): stored as `id`, or refused with `err`; `engine`:
// the error is the preset's engine (its name follows, a word)
struct Stored {
	const char* err = nullptr;
	bool engine = false;
	uint16_t id = 0;
};

// the upload, checked and stored. Out of line, and it prints nothing: the parse, the save and the
// store's frames stay off the reply's paths (presets_write_end prints; main's stack, 1 KB)
__attribute__((noinline)) Stored store_upload() {
	uint32_t len = up.len;
	if (up.kind == 1) {
		if (len == 0) return {"empty"};
		const preset::Error err = preset::read(text, len, parsed);
		if (err != preset::Error::none) return {preset::error_name(err)};
		if (!synth_presets::engine_known(parsed.engine.c_str())) return {nullptr, true};
	} else {
		// the current voice as a preset, with the bytes' title and description
		parsed.clear();
		if (!save_fields(text, len, parsed)) return {"fields"};
		parsed.version.set(FWVERSION);
		if (!synth_presets::save(synth_current_voice(), parsed)) return {"voice"};
		len = static_cast<uint32_t>(preset::write(parsed, text, sizeof text));
		if (len == 0) return {"too long"};
	}
	Stored r;
	const Bank2Writing writing;
	const preset_store::Status s = store.add(text, len, &r.id);
	if (s != preset_store::Status::ok) r.err = preset_store::status_name(s);
	return r;
}

} // namespace

extern "C" {

void presets_write_end(void* chp, int complete) {
	BaseSequentialStream* out = S(chp);
	if (!complete) {
		chprintf(out, "F err cut off\r\n");
		return;
	}
	if (up.refused != nullptr) {
		chprintf(out, "F err %s\r\n", up.refused);
		return;
	}
	if (up.not_ascii >= 0) {
		chprintf(out, "F err not ascii %ld\r\n", static_cast<long>(up.not_ascii));
		return;
	}
	const Stored r = store_upload();
	if (r.engine) {
		chprintf(out, "F err engine ");
		word(out, parsed.engine.c_str());
		chprintf(out, "\r\n");
	} else if (r.err != nullptr) {
		chprintf(out, "F err %s\r\n", r.err);
	} else {
		chprintf(out, "F ok %u\r\n", static_cast<unsigned>(r.id));
	}
}

void presets_delete(void* chp, uint16_t id) {
	BaseSequentialStream* out = S(chp);
	if (id >= synth_presets::kFactory) {
		chprintf(out, "x err factory %u\r\n", static_cast<unsigned>(id));
		return;
	}
	if (!StoreFlash::kOn) {
		chprintf(out, "x err store off\r\n");
		return;
	}
	const preset_store::Status s = [id] {
		const Bank2Writing writing;
		return store.remove(id);
	}();
	if (s == preset_store::Status::ok) chprintf(out, "x ok %u\r\n", static_cast<unsigned>(id));
	else chprintf(out, "x err %s %u\r\n", preset_store::status_name(s), static_cast<unsigned>(id));
}

void presets_open(void* chp, uint16_t id) { open(S(chp), id); }

void presets_request_sound(int id) { sound_request = id; }

void presets_poll(void) {
	const int id = sound_request;
	if (id == 0) return;
	sound_request = 0;
	if (id > 0 && id <= 0xffff) open(nullptr, static_cast<uint16_t>(id));
}

} // extern "C"
