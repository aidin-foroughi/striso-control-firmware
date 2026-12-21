// The voice keys: the settings keys that hold an engine. A voice key is a slot. It holds an
// engine's id and optionally one of its presets, by name, and it is resolved against the voice
// list (synth_voice_name: the engines linked in and the ones loaded, alike) each time it is used.
// No engine is known here: an id that isn't in the voice list makes the key "missing" (it shows
// that and does nothing), never another engine.
//
// The map is part of the general settings (config_schema.hpp kGeneral, sGv<key><part>): the id's
// characters 1-8 (part a) and 9-16 (b), the preset's 1-8 (p) and 9-16 (q). The schema has no
// default for them: a value the user's page doesn't hold is the factory layout's (factory()), which
// puts the voice list's engines on the keys in kFactoryOrder, so the board's install (which engines,
// in which slots) decides which engine lands on which key, and no engine's id is in the firmware.
// The board reads the map at boot; the console changes it (StcA) and lists it with the record edits
// a save needs to keep it (Stca: the app writes them into the config).
//
// HAL free: tests/test_voice_keys.cpp.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "config_table.hpp"

namespace voice_keys {

// the slots: the voice row of the settings card and the free keys of row 3 next to it
inline constexpr int kSlots = 12;
inline constexpr std::array<uint8_t, kSlots> kKeys = {10, 12, 13, 14, 15, 16, 18, 20, 22, 24, 26, 28};
// the factory layout: the keys in the order they take the voice list's engines (the built-in engine,
// then the slots' modules in slot order), one engine a key, on its first preset
inline constexpr std::array<uint8_t, kSlots> kFactoryOrder = {18, 20, 22, 24, 26, 28, 13, 16, 10, 12, 14, 15};
// an engine's id or a preset's name: at most 16 characters (two config values)
inline constexpr int kText = 16;
// a slot's config values: the id's two, the preset's two
inline constexpr std::array<char, 4> kParts = {'a', 'b', 'p', 'q'};

// the slot of settings key `key`, -1 if it isn't one
constexpr int slot_of(int key) {
	for (int i = 0; i < kSlots; i++)
		if (kKeys[static_cast<std::size_t>(i)] == key) return i;
	return -1;
}

// the config key of a slot's part: sGv<key><part>
constexpr settings::KeyName config_key(int slot, char part) {
	const int k = kKeys[static_cast<std::size_t>(slot)];
	return settings::KeyName::general("v10a").with(3, static_cast<char>('0' + k / 10)).with(4, static_cast<char>('0' + k % 10)).with(5, part);
}

namespace detail {
constexpr bool schema_has(const settings::KeyName& key) {
	for (const config_schema::Field& f : config_schema::kGeneral)
		if (settings::detail::field_key(f, settings::detail::Group::General) == key) return true;
	return false;
}
constexpr bool schema_has_every_slot() {
	for (int s = 0; s < kSlots; s++)
		for (char p : kParts)
			if (!schema_has(config_key(s, p))) return false;
	return true;
}
} // namespace detail
static_assert(detail::schema_has_every_slot(), "config_schema.hpp kGeneral has sGv<key>a/b/p/q for every voice key");
namespace detail {
constexpr bool factory_order_is_the_keys() {
	for (int i = 0; i < kSlots; i++) {
		int n = 0;
		for (uint8_t k : kFactoryOrder) n += k == kKeys[static_cast<std::size_t>(i)];
		if (n != 1) return false;
	}
	return true;
}
} // namespace detail
static_assert(detail::factory_order_is_the_keys(), "kFactoryOrder is every voice key once");

struct Slot {
	char engine[kText + 1]; // "" : empty
	char preset[kText + 1]; // "" : the engine's first preset

	[[nodiscard]] bool empty() const { return engine[0] == '\0'; }
	bool operator==(const Slot&) const = default;
};

// the text fits a slot (at most 16 characters, printable, no space)
inline bool fits(const char* s) {
	if (s == nullptr) return true;
	std::size_t n = 0;
	for (; s[n] != '\0'; n++)
		if (n >= static_cast<std::size_t>(kText) || s[n] <= ' ' || s[n] >= 127 || s[n] == '|') return false;
	return true;
}

inline void copy_text(char (&out)[kText + 1], const char* s) {
	std::memset(out, 0, sizeof out); // (the bytes after the text too: a slot compares and hashes whole)
	std::size_t n = 0;
	for (; s != nullptr && s[n] != '\0' && n < static_cast<std::size_t>(kText); n++) out[n] = s[n];
	out[n] = '\0';
}

// the 8-character value of part `half` (0: characters 1-8, 1: 9-16) of a text, space padded
inline std::array<char, 8> value_of(const char* text, int half) {
	std::array<char, 8> v;
	v.fill(' ');
	const std::size_t len = std::strlen(text);
	for (std::size_t i = 0; i < 8; i++) {
		const std::size_t at = static_cast<std::size_t>(half) * 8 + i;
		if (at < len) v[i] = text[at];
	}
	return v;
}

// the text of a slot's two values (the first full means the second continues it): each the user's
// page's (user: the page alone), else the factory text's (factory: its 16 characters at most)
inline void read_text(const settings::ConfigTable& user, const char* factory, settings::KeyName first, settings::KeyName second,
    char (&out)[kText + 1]) {
	std::memset(out, 0, sizeof out);
	std::size_t n = 0;
	const auto half = [&](settings::KeyName key, int h) {
		const std::array<char, 8> f = value_of(factory, h);
		const std::string_view v = user.text(key).value_or(settings::trimmed(std::string_view(f.data(), 8)));
		for (char c : v)
			if (n < static_cast<std::size_t>(8 * (h + 1))) out[n++] = c;
	};
	half(first, 0);
	if (n == 8) half(second, 1);
	out[n] = '\0';
	if (!fits(out)) std::memset(out, 0, sizeof out); // (a value with a space or a control character: no engine)
}

// The voice keys as they are now
class Map {
public:
	// from the settings: the user's page (alone) over the factory layout
	void load(const settings::ConfigTable& user, const Map& factory) {
		for (int s = 0; s < kSlots; s++) {
			Slot& x = slots_[static_cast<std::size_t>(s)];
			const Slot& f = factory.slot(s);
			assigned_[s] = false;
			for (char part : kParts)
				if (user.text(config_key(s, part))) assigned_[s] = true;
			read_text(user, f.engine, config_key(s, 'a'), config_key(s, 'b'), x.engine);
			read_text(user, f.preset, config_key(s, 'p'), config_key(s, 'q'), x.preset);
			if (x.empty()) x.preset[0] = '\0';
		}
	}
	// an engine (and a preset of it, nullptr or "": its first) on slot s; false if a text doesn't fit
	bool set(int s, const char* engine, const char* preset, bool assigned = true) {
		if (s < 0 || s >= kSlots || engine == nullptr || engine[0] == '\0' || !fits(engine) || !fits(preset)) return false;
		Slot& x = slots_[static_cast<std::size_t>(s)];
		assigned_[s] = assigned;
		copy_text(x.engine, engine);
		copy_text(x.preset, preset);
		return true;
	}
	void clear(int s) {
		if (s < 0 || s >= kSlots) return;
		assigned_[s] = true;
		slots_[static_cast<std::size_t>(s)] = Slot{};
	}
	// slot s as the factory layout has it
	void restore(int s, const Map& factory) {
		if (s < 0 || s >= kSlots) return;
		assigned_[s] = false;
		slots_[static_cast<std::size_t>(s)] = factory.slot(s);
	}
	[[nodiscard]] bool assigned(int s) const { return assigned_[s]; }
	[[nodiscard]] const Slot& slot(int s) const { return slots_[static_cast<std::size_t>(s)]; }

	// FNV-1a of every slot (the state counter's: a change of the map is a change)
	[[nodiscard]] uint32_t hash() const {
		uint32_t h = 2166136261u;
		for (const Slot& x : slots_)
			for (std::size_t i = 0; i < sizeof x; i++) h = (h ^ static_cast<uint8_t>(reinterpret_cast<const char*>(&x)[i])) * 16777619u;
		for (bool assigned : assigned_) h = (h ^ static_cast<uint32_t>(assigned)) * 16777619u;
		return h;
	}

private:
	bool assigned_[kSlots]{};
	std::array<Slot, kSlots> slots_{};
};

// --- a slot in the voice list --------------------------------------------------------------------
// VoiceList: count() entries, engine(n) the engine's id of entry n, preset(n) its preset's name
// (nullptr: an engine without presets). An engine's entries are consecutive.

enum class State : uint8_t {
	ok,      // its engine is in the voice list (and its preset, if it names one)
	preset,  // its engine is, the preset it names isn't: it starts on the engine's first preset
	missing, // its engine isn't in the voice list: the key shows that and does nothing
	empty,   // no engine
};

inline const char* state_name(State s) {
	switch (s) {
	case State::ok: return "ok";
	case State::preset: return "preset";
	case State::missing: return "missing";
	case State::empty: return "empty";
	}
	return "?";
}

struct Found {
	State state = State::empty;
	int first = -1; // the engine's first entry
	int count = 0;  // its entries
	int preset = 0; // the slot's preset: its offset from first (0: the first preset)
};

inline bool same(const char* a, const char* b) { return a != nullptr && b != nullptr && std::strcmp(a, b) == 0; }

// The factory layout over a voice list: its engines, in their order, on the keys of kFactoryOrder
// (an engine whose id doesn't fit a key is passed over; engines past the last key have none)
template <class VoiceList>
Map factory(const VoiceList& list) {
	Map m;
	std::size_t next = 0;
	for (int n = 0; n < list.count() && next < kFactoryOrder.size(); n++) {
		const char* e = list.engine(n);
		if (n > 0 && same(list.engine(n - 1), e)) continue; // (an engine's entries are consecutive)
		if (m.set(slot_of(kFactoryOrder[next]), e, nullptr, false)) next++;
	}
	return m;
}

template <class VoiceList>
Found find(const VoiceList& list, const Slot& x) {
	Found f;
	if (x.empty()) return f;
	f.state = State::missing;
	// its first entry, and the entries in a row from there (an id listed twice, an engine linked in
	// and the same loaded, is the first of them)
	for (int n = 0; n < list.count() && f.first < 0; n++)
		if (same(list.engine(n), x.engine)) f.first = n;
	if (f.first < 0) return f;
	while (f.first + f.count < list.count() && same(list.engine(f.first + f.count), x.engine)) f.count++;
	f.state = State::ok;
	if (x.preset[0] != '\0') {
		f.state = State::preset;
		for (int i = 0; i < f.count; i++) {
			if (same(list.preset(f.first + i), x.preset)) {
				f.preset = i;
				f.state = State::ok;
				break;
			}
		}
	}
	return f;
}

// --- the record edits that make the settings hold the map ----------------------------------------

enum class Edit : uint8_t {
	set,     // write this value
	blank,   // write a blank value (the user cleared it: not the default)
	restore, // drop the user's record (the value is the default)
};

// Slot s's part p (kParts): the edit that makes the user's page hold the map's value, if the page
// doesn't yet. want: the value's 8 characters (the edit's value is them trimmed). user: the
// user's page alone; factory: the factory layout.
inline std::optional<Edit> edit_of(const Map& map, const settings::ConfigTable& user, const Map& factory, int s, std::size_t p,
    std::array<char, 8>& want) {
	const Slot& x = map.slot(s);
	const settings::KeyName key = config_key(s, kParts[p]);
	want = value_of(p < 2 ? x.engine : x.preset, static_cast<int>(p % 2));
	const std::string_view w = settings::trimmed(std::string_view(want.data(), 8));
	const Slot& f = factory.slot(s);
	const std::array<char, 8> dv = value_of(p < 2 ? f.engine : f.preset, static_cast<int>(p % 2));
	const std::string_view d = settings::trimmed(std::string_view(dv.data(), 8));
	const auto u = user.text(key);
	// A user assignment owns the id even when it matches today's layout.
	// Pin the continuation too when an eight-character prefix could inherit
	// a suffix from a different factory engine after a module change.
	const bool required = p == 0 || (p == 1 && std::strlen(x.engine) >= 8);
	if (!map.assigned(s) || (w == d && w.empty() && !required)) return u ? std::optional<Edit>(Edit::restore) : std::nullopt;
	if (!u || *u != w) return w.empty() ? Edit::blank : Edit::set;
	return std::nullopt;
}

// For every value of the map that the user's page doesn't hold yet: emit(key, edit, value).
template <class Emit>
void edits(const Map& map, const settings::ConfigTable& user, const Map& factory, Emit emit) {
	for (int s = 0; s < kSlots; s++) {
		for (std::size_t p = 0; p < kParts.size(); p++) {
			std::array<char, 8> want;
			if (const std::optional<Edit> e = edit_of(map, user, factory, s, p, want))
				emit(config_key(s, kParts[p]), *e, settings::trimmed(std::string_view(want.data(), 8)));
		}
	}
}

} // namespace voice_keys
