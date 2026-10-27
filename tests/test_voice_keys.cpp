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

const List kAll = {{{"strisy", nullptr}, {"va", "pad"}, {"va", "lead"}, {"trumpet", nullptr}, {"accordion", "musette"},
    {"accordion", "violin"}, {"brassfamily", "flugelhorn"}, {"brassfamily", "tuba"}}};

settings::ConfigTable defaults_only() { return {{}, settings::defaults()}; }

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

TEST_CASE("voice keys: the defaults: the built-in engine on key 18, every other key blank") {
	config_test_page = {};
	Map m;
	m.load(settings::board());
	const std::pair<int, const char*> card[] = {{13, ""}, {15, ""}, {16, ""}, {18, "strisy"}, {20, ""},
	    {22, ""}, {24, ""}, {26, ""}, {28, ""}, {10, ""}, {12, ""}, {14, ""}};
	for (const auto& [key, engine] : card) {
		CAPTURE(key);
		CHECK(std::string(m.slot(slot(key)).engine) == engine);
		CHECK(std::string(m.slot(slot(key)).preset).empty());
	}
}

TEST_CASE("voice keys: resolved by id against the voice list") {
	// a user's page: accordion on 16, trumpet on 15, wind on 26, va on 20
	const std::vector<ConfigParam> page = config_page({{"sGv16a", "accordio"}, {"sGv16b", "n"}, {"sGv15a", "trumpet"}, {"sGv26a", "wind"}, {"sGv20a", "va"}});
	config_test_page = page;
	Map m;
	m.load(settings::board());
	config_test_page = {};
	// accordion: its two entries, its first preset
	voice_keys::Found f = voice_keys::find(kAll, m.slot(slot(16)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 4);
	CHECK(f.count == 2);
	CHECK(f.preset == 0);
	// an engine without presets
	f = voice_keys::find(kAll, m.slot(slot(15)));
	CHECK(f.state == State::ok);
	CHECK(f.first == 3);
	CHECK(f.count == 1);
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
	config_test_page = {};
	Map m;
	m.load(settings::board());
	const settings::ConfigTable none({}, {});
	// the defaults need no edits
	Edits e0;
	voice_keys::edits(m, none, defaults_only(), std::ref(e0));
	CHECK(e0.lines.empty());

	// a loaded engine on key 12 at a preset, key 18 cleared, an engine on key 26
	REQUIRE(m.set(slot(12), "brassfamily", "flugelhorn"));
	m.clear(slot(18));
	REQUIRE(m.set(slot(26), "sax", nullptr));
	Edits e;
	voice_keys::edits(m, none, defaults_only(), std::ref(e));
	CHECK(e.text() == "set sGv12a brassfam; set sGv12b ily; set sGv12p flugelho; set sGv12q rn; blank sGv18a; set sGv26a sax; ");

	// those records on the page: the map reads back the same, and needs no more edits
	std::vector<std::pair<std::string, std::string>> recs;
	for (const std::string& l : e.lines) {
		const size_t a = l.find(' '), b = l.find(' ', a + 1);
		const std::string key = l.substr(a + 1, b == std::string::npos ? std::string::npos : b - a - 1);
		recs.emplace_back(key, l.rfind("set ", 0) == 0 ? l.substr(b + 1) : "");
	}
	const std::vector<ConfigParam> page = config_page(recs);
	config_test_page = page;
	Map back;
	back.load(settings::board());
	for (int s = 0; s < voice_keys::kSlots; s++) {
		CAPTURE(s);
		CHECK(std::string(back.slot(s).engine) == m.slot(s).engine);
		CHECK(std::string(back.slot(s).preset) == m.slot(s).preset);
	}
	Edits again;
	voice_keys::edits(m, settings::ConfigTable(page, {}), defaults_only(), std::ref(again));
	CHECK(again.lines.empty());

	// back to the factory layout: the user's records go (default), nothing is written
	Map factory;
	factory.load(defaults_only());
	Edits restore;
	voice_keys::edits(factory, settings::ConfigTable(page, {}), defaults_only(), std::ref(restore));
	CHECK(restore.text() == "default sGv12a; default sGv12b; default sGv12p; default sGv12q; default sGv18a; default sGv26a; ");
	// restore() puts a slot back to its default
	back.restore(slot(18), defaults_only());
	CHECK(std::string(back.slot(slot(18)).engine) == "strisy");
	config_test_page = {};
}

TEST_CASE("voice keys: a value that isn't an id is no engine") {
	const std::vector<ConfigParam> page = config_page({{"sGv15a", "two word"}, {"sGv16a", "accordio"}, {"sGv16b", ""}});
	config_test_page = page;
	Map m;
	m.load(settings::board());
	CHECK(m.slot(slot(15)).empty());                           // a space: no engine
	CHECK(std::string(m.slot(slot(16)).engine) == "accordio"); // the user's blank continuation
	CHECK(voice_keys::find(kAll, m.slot(slot(16))).state == State::missing);
	config_test_page = {};
}
