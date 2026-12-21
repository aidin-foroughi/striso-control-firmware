// The voice keys (src/synth/voice_keys.hpp): the map of which engine is on which voice key, read
// from the settings, resolved against a voice list by the engine's id (never another engine), and
// the record edits that make the settings hold it. The board's side (StcA, Stca, StcX, the keys
// pressed) is in virtual/tests/test_voice_keys.cpp.
#include "voice_keys.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "config_page.hpp"
#include "doctest/doctest.h"

namespace {

using voice_keys::Edit;
using voice_keys::Map;
using voice_keys::State;

// a voice list: (engine, preset or nullptr)
struct List {
	std::vector<std::pair<const char*, const char*>> e;
	int count() const { return static_cast<int>(e.size()); }
	const char* engine(int n) const { return e[static_cast<size_t>(n)].first; }
	const char* preset(int n) const { return e[static_cast<size_t>(n)].second; }
};

const List kAll = {{{"strisy", nullptr}, {"va", "pad"}, {"va", "lead"}, {"reed", nullptr}, {"accordion", "musette"},
    {"accordion", "violin"}, {"brassfamily", "flugelhorn"}, {"brassfamily", "tuba"}}};


// the slot of a settings key
int slot(int key) {
	const int s = voice_keys::slot_of(key);
	REQUIRE(s >= 0);
	return s;
}

struct Edits {
	std::vector<std::string> lines;
	std::string text() const {
		std::string t;
		for (const std::string& l : lines) t += l + "; ";
		return t;
	}
	void operator()(settings::KeyName k, Edit e, std::string_view v) {
		std::string key;
		for (char c : k.chars())
			if (c != ' ') key += c;
		lines.push_back(std::string(e == Edit::set ? "set " : e == Edit::blank ? "blank " :
		                                                                         "default ") +
		    key +
		    (e == Edit::set ? " " + std::string(v) : ""));
	}
};

} // namespace

TEST_CASE("voice keys: the slots and their config keys") {
	CHECK(voice_keys::slot_of(15) >= 0);
	CHECK(voice_keys::slot_of(10) >= 0);
	CHECK(voice_keys::slot_of(17) == -1); // the threshold
	CHECK(voice_keys::slot_of(0) == -1);
	const std::array<char, 8> k = voice_keys::config_key(slot(16), 'b').chars();
	CHECK(std::string(k.data(), 8) == "sGv16b  ");
}

TEST_CASE("voice keys: the settings name no engine: their defaults are the factory layout over the voice list") {
	// no voice key value has a default in the schema (before: brass, accordion, va ... the ids of
	// awva's engines, which a rename in awva left dark)
	for (const config_schema::Field& f : config_schema::kGeneral) {
		const std::string_view name(f.name);
		if (name.size() == 4 && name[0] == 'v' && voice_keys::slot_of((name[1] - '0') * 10 + (name[2] - '0')) >= 0) {
			CAPTURE(f.name);
			CHECK(std::string_view(f.value).empty());
		}
	}
	// the board's install (strisy built in, the modules in slot order): each engine on the next key of
	// kFactoryOrder, on its first preset
	const List install = {{{"strisy", nullptr}, {"va", "classic"}, {"va", "pad"}, {"modal", "bell"}, {"bowed", "violin"},
	    {"wind", "flute"}, {"ep", "stage"}, {"brass", "harmon"}, {"brass", "trumpet"}, {"accordion", "musette"},
	    {"clarinet", "warm"}, {"reed", nullptr}, {"sine", nullptr}}};
	const Map m = voice_keys::factory(install);
	struct Card {
		int key;
		const char* engine;
	};
	const Card card[] = {{18, "strisy"}, {20, "va"}, {22, "modal"}, {24, "bowed"}, {26, "wind"}, {28, "ep"}, {13, "brass"},
	    {16, "accordion"}, {10, "clarinet"}, {12, "reed"}, {14, "sine"}, {15, ""}};
	for (const Card& c : card) {
		CAPTURE(c.key);
		CHECK(std::string(m.slot(slot(c.key)).engine) == c.engine);
		CHECK(std::string(m.slot(slot(c.key)).preset).empty());
	}
	// an id that doesn't fit a key is passed over; a board with strisy alone has one key
	const List odd = {{{"strisy", nullptr}, {"an id too long for a key", nullptr}, {"va", nullptr}}};
	CHECK(std::string(voice_keys::factory(odd).slot(slot(20)).engine) == "va");
	const Map alone = voice_keys::factory(List{{{"strisy", nullptr}}});
	for (int s = 0; s < voice_keys::kSlots; s++) CHECK(alone.slot(s).empty() == (s != slot(18)));
	// with no user records, the map is the factory layout
	Map loaded;
	loaded.load(settings::ConfigTable({}, {}), m);
	for (int s = 0; s < voice_keys::kSlots; s++) CHECK(loaded.slot(s) == m.slot(s));
}

TEST_CASE("voice keys: resolved by id against the voice list") {
	Map m;
	REQUIRE(m.set(slot(16), "accordion", nullptr));
	REQUIRE(m.set(slot(15), "brass", "trumpet"));
	REQUIRE(m.set(slot(26), "wind", nullptr));
	REQUIRE(m.set(slot(20), "va", nullptr));
	// accordion: its two entries, its first preset
	voice_keys::Found f = voice_keys::find(kAll, m.slot(slot(16)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 4);
	CHECK(f.count == 2);
	CHECK(f.preset == 0);
	// an engine without presets, on a free key
	REQUIRE(m.set(slot(14), "reed", nullptr));
	f = voice_keys::find(kAll, m.slot(slot(14)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 3);
	CHECK(f.count == 1);
	// an engine at one of its presets (brass on 15, at its trumpet)
	const List board = {{{"strisy", nullptr}, {"brass", "harmon"}, {"brass", "trumpet"}}};
	f = voice_keys::find(board, m.slot(slot(15)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 1);
	CHECK(f.count == 2);
	CHECK(f.preset == 1);
	// not in the list: missing, no entries (never another engine)
	f = voice_keys::find(kAll, m.slot(slot(26)));
	CHECK(f.state == State::missing);
	CHECK(f.first == -1);
	CHECK(f.count == 0);
	// nothing on it
	CHECK(voice_keys::find(kAll, m.slot(slot(10))).state == State::empty);
	// an id listed twice (linked in, and the same engine loaded): the first of them
	const List twice = {{{"va", "pad"}, {"va", "lead"}, {"strisy", nullptr}, {"va", "pad"}, {"va", "lead"}}};
	f = voice_keys::find(twice, m.slot(slot(20)));
	CHECK(f.first == 0);
	CHECK(f.count == 2);
	// a loaded engine with a long id, on a free key, at its second preset
	REQUIRE(m.set(slot(12), "brassfamily", "tuba"));
	f = voice_keys::find(kAll, m.slot(slot(12)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 6);
	CHECK(f.preset == 1);
	// a preset the engine doesn't have: the engine's first, and the state says so
	REQUIRE(m.set(slot(12), "brassfamily", "sousaphone"));
	f = voice_keys::find(kAll, m.slot(slot(12)));
	CHECK(f.state == State::preset);
	CHECK(f.first == 6);
	CHECK(f.preset == 0);
}

TEST_CASE("voice keys: what fits a slot") {
	Map m;
	CHECK(m.set(0, "abcdefghijklmnop", "1234567890123456")); // 16 each
	CHECK_FALSE(m.set(0, "abcdefghijklmnopq", nullptr));     // 17
	CHECK_FALSE(m.set(0, "x", "abcdefghijklmnopq"));
	CHECK_FALSE(m.set(0, "two words", nullptr));
	CHECK_FALSE(m.set(0, "a|b", nullptr));
	CHECK_FALSE(m.set(0, "", nullptr));
	CHECK_FALSE(m.set(-1, "va", nullptr));
	CHECK_FALSE(m.set(voice_keys::kSlots, "va", nullptr));
	CHECK(std::string(m.slot(0).engine) == "abcdefghijklmnop"); // the refused sets changed nothing
	const uint32_t h = m.hash();
	m.clear(0);
	CHECK(m.slot(0).empty());
	CHECK(m.hash() != h);
}

TEST_CASE("voice keys: the edits that keep the map, written and read back") {
	const Map factory = voice_keys::factory(kAll); // (18 strisy, 20 va, 22 reed, 24 accordion, 26 brassfamily)
	const settings::ConfigTable none({}, {});
	Map m;
	m.load(none, factory);
	// the factory layout needs no edits
	Edits e0;
	voice_keys::edits(m, none, factory, std::ref(e0));
	CHECK(e0.lines.empty());

	// a loaded engine on key 12 at a preset, key 20 cleared, key 26 another engine
	REQUIRE(m.set(slot(12), "brassfamily", "flugelhorn"));
	m.clear(slot(20));
	REQUIRE(m.set(slot(26), "sax", nullptr));
	Edits e;
	voice_keys::edits(m, none, factory, std::ref(e));
	CHECK(e.text() == "set sGv12a brassfam; set sGv12b ily; set sGv12p flugelho; set sGv12q rn; blank sGv20a; set sGv26a sax; blank sGv26b; ");

	// those records on the page: the map reads back the same, and needs no more edits
	std::vector<std::pair<std::string, std::string>> recs;
	for (const std::string& l : e.lines) {
		const size_t a = l.find(' '), b = l.find(' ', a + 1);
		const std::string key = l.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
		recs.emplace_back(key, l.rfind("set ", 0) == 0 ? l.substr(b + 1) : "");
	}
	const std::vector<ConfigParam> page = config_page(recs);
	const settings::ConfigTable user(page, {});
	Map back;
	back.load(user, factory);
	for (int s = 0; s < voice_keys::kSlots; s++) {
		CAPTURE(s);
		CHECK(std::string(back.slot(s).engine) == m.slot(s).engine);
		CHECK(std::string(back.slot(s).preset) == m.slot(s).preset);
	}
	Edits again;
	voice_keys::edits(m, user, factory, std::ref(again));
	CHECK(again.lines.empty());

	// back to the factory layout: the user's records go (default), nothing is written
	Edits restore;
	voice_keys::edits(factory, user, factory, std::ref(restore));
	CHECK(restore.text() == "default sGv12a; default sGv12b; default sGv12p; default sGv12q; default sGv20a; default sGv26a; default sGv26b; ");
	// restore() puts a slot back to the factory layout's
	back.restore(slot(26), factory);
	CHECK(std::string(back.slot(slot(26)).engine) == "brassfamily");
}

TEST_CASE("voice keys: a value that isn't an id is no engine") {
	const std::vector<ConfigParam> page = config_page({{"sGv15a", "two word"}, {"sGv16a", "accordio"}, {"sGv16b", ""}});
	Map m;
	m.load(settings::ConfigTable(page, {}), voice_keys::factory(kAll));
	CHECK(m.slot(slot(15)).empty());                           // a space: no engine
	CHECK(std::string(m.slot(slot(16)).engine) == "accordio"); // the user's blank continuation
	CHECK(voice_keys::find(kAll, m.slot(slot(16))).state == State::missing);
}

TEST_CASE("voice keys: an assignment includes the engine and ends an eight-byte id") {
	const Map factory = voice_keys::factory(kAll);
	Map m = factory;
	REQUIRE(m.set(slot(20), "va", "lead"));
	REQUIRE(m.set(slot(22), "clarinet", nullptr));
	Edits edits;
	voice_keys::edits(m, settings::ConfigTable({}, {}), factory, std::ref(edits));
	CHECK(edits.text() == "set sGv20a va; set sGv20p lead; set sGv22a clarinet; blank sGv22b; ");
	const auto page = config_page({{"sGv20a", "va"}, {"sGv20p", "lead"}, {"sGv22a", "clarinet"}, {"sGv22b", ""}});
	Map changed;
	REQUIRE(changed.set(slot(20), "wind", nullptr));
	REQUIRE(changed.set(slot(22), "accordion", nullptr));
	Map restored;
	restored.load(settings::ConfigTable(page, {}), changed);
	CHECK(restored.slot(slot(20)) == m.slot(slot(20)));
	CHECK(restored.slot(slot(22)) == m.slot(slot(22)));
}
