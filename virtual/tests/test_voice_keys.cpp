// The voice keys on the virtual board (src/synth/voice_keys.hpp, StcA, Stca): the factory layout
// over the voice list (StcX as before: virtual/tests/transcripts/settings_layout.txt); the board's
// install (strisy built in, every awva engine a module in its slot: the factory store) playing strisy
// at power on, the factory keys selecting the engines in slot order, and the layout following the
// install; an engine that is only loaded put
// on a key, played from it, nudged through its presets, kept in the settings (the bootloader
// drive, as Save to Striso writes them) and there after a restart; a key whose engine isn't loaded
// shows that and plays nothing, never another engine.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "board.h"
#include "doctest/doctest.h"
#include "test_packages.h"

using vt::Board;
using vt::lines;
namespace fs = std::filesystem;

namespace {

constexpr int IDC_ALT = 3; // striso.h

std::string assign(int key, int entry) {
	std::string s = "StcA";
	s += static_cast<char>(key);
	s += static_cast<char>(entry & 0xff);
	s += static_cast<char>((entry >> 8) & 0xff);
	return s;
}

// the voice entries (Stcv) of an engine
std::vector<int> entries_of(Board& bd, const std::string& engine) {
	std::vector<int> e;
	for (const std::string& l : lines(bd.cmd("v", 40))) {
		if (l.size() < 4) continue;
		const std::string name = l.substr(l.find(' ', 2) + 1);
		if (name.substr(0, name.find(':')) == engine) e.push_back(std::atoi(l.c_str() + 2));
	}
	return e;
}

// the Stca line of a key ("a <key> ...")
std::string slot_line(Board& bd, int key) {
	const std::string head = "a " + std::to_string(key) + " ";
	for (const std::string& l : lines(bd.cmd("a", 40)))
		if (l.rfind(head, 0) == 0) return l;
	return "";
}

// word i of a line (space separated)
std::string word(const std::string& l, int i) {
	size_t p = 0;
	for (int k = 0; k < i && p != std::string::npos; k++) p = l.find(' ', p) == std::string::npos ? std::string::npos : l.find(' ', p) + 1;
	if (p == std::string::npos) return "";
	return l.substr(p, l.find(' ', p) == std::string::npos ? std::string::npos : l.find(' ', p) - p);
}

// the StcX line of a key, "" if the layout leaves it out
std::string layout_line(Board& bd, int key) {
	const std::string head = "X " + std::to_string(key) + " ";
	for (const std::string& l : lines(bd.cmd("X", 40)))
		if (l.rfind(head, 0) == 0) return l;
	return "";
}

sv_state state(Board& bd) {
	sv_state st{};
	st.size = sizeof st;
	sv_get_state(bd.b, &st);
	return st;
}

sv_leds leds(Board& bd) {
	sv_leds l{};
	sv_get_leds(bd.b, &l);
	return l;
}

// Settings held, key pressed: what config_but shows; y: a tilt while held (8191 = 1.0)
void settings_press(Board& bd, int key) {
	sv_inject_control(bd.b, IDC_ALT, 1);
	bd.run_ms(10);
	sv_inject_key(bd.b, 0, key, 3000, 2000, 0, 0);
	bd.run_ms(10);
}
void settings_release(Board& bd, int key) {
	sv_inject_key(bd.b, 0, key, 0, 0, 0, 0);
	bd.run_ms(10);
	sv_inject_control(bd.b, IDC_ALT, 0);
	bd.run_ms(10);
}
// a nudge of the held key: tilted forward, then back to the middle
void nudge(Board& bd, int key, int y) {
	sv_inject_key(bd.b, 0, key, 3000, 0, 0, y);
	bd.run_ms(10);
	sv_inject_key(bd.b, 0, key, 3000, 0, 0, 0);
	bd.run_ms(10);
}

// the board's audio for a held note (key 30), RMS
double note_rms(Board& bd) {
	sv_inject_key(bd.b, 0, 30, 5000, 3000, 0, 0);
	std::vector<float> out(4800 * 2);
	REQUIRE(sv_render(bd.b, out.data(), 4800) == 4800);
	sv_inject_key(bd.b, 0, 30, 0, 0, 0, 0);
	std::vector<float> tail(48000 * 2);
	sv_render(bd.b, tail.data(), 48000);
	double s = 0;
	for (float v : out) s += static_cast<double>(v) * v;
	return std::sqrt(s / static_cast<double>(out.size()));
}

// Save to Striso as the app does it: Stca's record edits into a config written on the bootloader's
// drive (the board restarts with it)
void save(Board& bd) {
	std::vector<std::pair<std::string, std::string>> recs;
	for (const std::string& l : lines(bd.cmd("a", 40))) {
		const std::vector<std::string> w = [&] {
			std::vector<std::string> v;
			size_t p = 0;
			while (p <= l.size()) {
				const size_t e = l.find(' ', p);
				v.push_back(l.substr(p, e == std::string::npos ? std::string::npos : e - p));
				if (e == std::string::npos) break;
				p = e + 1;
			}
			return v;
		}();
		if (w.size() == 4 && w[1] == "set") recs.emplace_back(w[2], w[3]);
		if (w.size() == 3 && w[1] == "blank") recs.emplace_back(w[2], "");
		// (a default: the record isn't written; the page starts empty here)
	}
	REQUIRE(!recs.empty());
	bd.cmd("B", 50);
	REQUIRE(sv_usb_state(bd.b) == SV_USB_BOOTLOADER);
	char path[1024];
	REQUIRE(sv_drive_path(bd.b, path, sizeof path) > 0);
	const std::vector<uint8_t> uf2 = vt::config_uf2(recs);
	{
		std::ofstream f(fs::path(path) / "NEWCFG.UF2", std::ios::binary);
		f.write(reinterpret_cast<const char*>(uf2.data()), static_cast<std::streamsize>(uf2.size()));
	}
	bd.run_ms(300);
	bd.run_ms(1000);
	REQUIRE(sv_usb_state(bd.b) == SV_USB_ATTACHED);
}

} // namespace

TEST_CASE("voice keys: the factory layout, StcA's answers and errors, Stca's edits") {
	Board bd;
	vt::Board& b = bd;
	std::string text;
	auto cmd = [&](const std::string& bytes, int ms = 40) {
		text += "> " + (bytes.rfind("StcA", 0) == 0 ? "StcA " + std::to_string(static_cast<uint8_t>(bytes[4])) + " " +
		                                                 std::to_string(static_cast<uint8_t>(bytes[5]) | static_cast<uint8_t>(bytes[6]) << 8)
		                                           : bytes) + "\n";
		std::string r = b.send(bytes, ms);
		for (const std::string& l : lines(r))
			if (!l.empty()) text += l + "\n";
	};
	cmd("Stca");
	const std::vector<int> cello = entries_of(bd, "bowed");
	REQUIRE(cello.size() > 2);
	cmd(assign(17, 0));          // the threshold: no voice key
	cmd(assign(12, 0x7fff));     // no such entry
	cmd(assign(12, cello[2]));   // bowed's third preset on a free key
	cmd(assign(24, 0xffff));     // the bowed key cleared
	cmd("Stca");
	cmd("StcX");
	cmd(assign(24, 0xfffe));     // back to its factory engine
	cmd(assign(12, 0xffff));     // and the free key cleared
	cmd("Stca");
	cmd("StcX");
	// the transcript, against virtual/tests/transcripts/voice_keys.txt
	const char* upd = std::getenv("SV_UPDATE_TRANSCRIPTS");
	const std::string path = std::string(STRISO_TRANSCRIPTS) + "/voice_keys.txt";
	if (upd && *upd == '1') {
		std::ofstream(path, std::ios::binary) << text;
		MESSAGE("wrote " << path);
		return;
	}
	std::ifstream f(path, std::ios::binary);
	REQUIRE_MESSAGE(f.good(), "no transcript " << path << " (SV_UPDATE_TRANSCRIPTS=1 writes it)");
	std::string want((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
	want.erase(std::remove(want.begin(), want.end(), '\r'), want.end());
	const std::vector<std::string> a = lines(want), c = lines(text);
	for (size_t i = 0; i < a.size() || i < c.size(); i++) {
		CAPTURE(i + 1);
		REQUIRE((i < a.size() ? a[i] : "<end>") == (i < c.size() ? c[i] : "<end>"));
	}
}

TEST_CASE("voice keys: Stcy goes up when the map changes") {
	Board bd;
	const std::string y0 = bd.cmd("y");
	bd.send(assign(10, entries_of(bd, "modal").at(0)), 40);
	const std::string y1 = bd.cmd("y");
	CHECK(y0 != y1);
	CHECK(bd.cmd("y") == y1); // nothing else changed
}

TEST_CASE("voice keys: a loaded engine on a key, played from it, nudged through its presets, kept after a restart") {
	// the va and the ep, then two engines no factory key names: a va under another id and the
	// reed, in slots 2 and 3
	const test_packages::Store st{"va", "ep", "loadedva", "reed"};
	const sv_options o = st.options();
	Board bd(&o);
	const std::vector<int> ld = entries_of(bd, "loadedva"), reed = entries_of(bd, "reed");
	REQUIRE(ld.size() > 3);
	REQUIRE(reed.size() == 1);
	REQUIRE(!entries_of(bd, "ep").empty());
	CHECK(ld[0] > entries_of(bd, "ep").back()); // after the slots before it

	// the loaded va at its second preset on key 12, the reed on key 10
	const std::string ok12 = bd.send(assign(12, ld[1]), 40);
	CHECK(ok12.rfind("A ok 12 loadedva ", 0) == 0);
	CHECK(bd.send(assign(10, reed[0]), 40) == "A ok 10 reed -\r\n");
	// the layout shows them in their descriptors' colour and short name
	CHECK(layout_line(bd, 12) == "X 12 switch voice - loadedva 103040 k ldva|Voice: loadedva|step through its presets (the up/down leds show which)");
	CHECK(layout_line(bd, 10).rfind("X 10 switch voice - reed 203000 k reed|Voice: reed|", 0) == 0);
	CHECK(slot_line(bd, 12).rfind("a 12 ok 103040 loadedva ", 0) == 0);

	// Settings + key 12: the loaded engine at the key's preset, its colour, the preset dial
	settings_press(bd, 12);
	CHECK(state(bd).voice == ld[1]);
	sv_leds l = leds(bd);
	CHECK(l.rgb[0] == 0x10);
	CHECK(l.rgb[1] == 0x30);
	CHECK(l.rgb[2] == 0x40);
	CHECK(l.updown[0] + l.updown[1] + l.updown[2] + l.updown[3] > 0);
	// nudged: one preset each way, within the engine
	nudge(bd, 12, 6000);
	const int up = state(bd).voice;
	CHECK(std::abs(up - ld[1]) == 1);
	nudge(bd, 12, 6000);
	const int up2 = state(bd).voice;
	CHECK(up2 - up == up - ld[1]);
	nudge(bd, 12, -6000);
	CHECK(state(bd).voice == up);
	settings_release(bd, 12);
	// played from the key: it sounds
	CHECK(note_rms(bd) > 1e-4);

	// another key, then back: the key kept its preset
	settings_press(bd, 20); // va (its factory key)
	settings_release(bd, 20);
	CHECK(state(bd).voice != up);
	settings_press(bd, 12);
	CHECK(state(bd).voice == up);
	settings_release(bd, 12);

	// the reed from key 10 sounds too
	settings_press(bd, 10);
	CHECK(state(bd).voice == reed[0]);
	settings_release(bd, 10);
	CHECK(note_rms(bd) > 1e-4);

	// Save to Striso, the board restarts with the settings: the keys are as they were put, at
	// the preset they were put on (a nudge isn't kept)
	const std::string preset = word(slot_line(bd, 12), 5);
	CHECK(!preset.empty());
	CHECK(preset != "-");
	save(bd);
	CHECK(slot_line(bd, 12).rfind("a 12 ok 103040 loadedva " + preset + " ", 0) == 0);
	CHECK(slot_line(bd, 10).rfind("a 10 ok 203000 reed - ", 0) == 0);
	settings_press(bd, 12);
	CHECK(state(bd).voice == ld[1]);
	settings_release(bd, 12);
	// and nothing more to write
	for (const std::string& line : lines(bd.cmd("a", 40))) CHECK(line.rfind("a set", 0) != 0);

	// the same settings on a board without those engines (no module installed): the keys are
	// missing, dark, no fallback
	std::vector<uint8_t> flash(SV_FLASH_SIZE);
	REQUIRE(sv_get_flash(bd.b, flash.data(), SV_FLASH_SIZE) == SV_FLASH_SIZE);
	const test_packages::Store none{};
	sv_options o2 = none.options();
	o2.flash = flash.data();
	o2.flash_len = SV_FLASH_SIZE;
	Board bare(&o2);
	CHECK(slot_line(bare, 12) == "a 12 missing - loadedva " + preset + " - - - -");
	CHECK(layout_line(bare, 12).empty());
	CHECK(layout_line(bare, 10).empty());
	const int voice = state(bare).voice;
	settings_press(bare, 12);
	l = leds(bare);
	CHECK(l.rgb[0] == 0x40); // led_view::kNoEngine
	CHECK(l.rgb[1] == 0);
	CHECK(l.rgb[2] == 0);
	CHECK(state(bare).voice == voice); // the voice didn't change
	settings_release(bare, 12);
	CHECK(bare.cmd("K\x0c") == "K err 12\r\n"); // StcK refuses it
	// the engine loaded again: the key works, nothing reassigned
	sv_options o3 = o2;
	o3.module_store = st.file.c_str();
	Board back(&o3);
	settings_press(back, 12);
	CHECK(state(back).voice == ld[1]);
	settings_release(back, 12);
}

namespace {
// the engine and preset of voice entry n (Stcv: "  <n> <engine>:<preset>...")
std::string entry_name(Board& bd, int n) {
	for (const std::string& l : lines(bd.cmd("v", 40))) {
		if (l.size() < 4 || l[2] < '0' || l[2] > '9' || std::atoi(l.c_str() + 2) != n) continue;
		const size_t sp = l.find(' ', 2);
		if (sp != std::string::npos) return l.substr(sp + 1);
	}
	return "";
}
std::string engine_at(Board& bd, int n) {
	const std::string name = entry_name(bd, n);
	return name.substr(0, name.find(':'));
}
// the factory voice keys (config_schema.hpp kGeneral, sGv<key>a)
// the factory layout over the factory store (voice_keys::kFactoryOrder: strisy, then the modules in
// slot order)
const std::vector<std::pair<int, std::string>> kFactoryKeys = {{18, "strisy"}, {20, "va"}, {22, "modal"}, {24, "bowed"},
    {26, "wind"}, {28, "ep"}, {13, "brass"}, {16, "accordion"}, {10, "clarinet"}, {12, "reed"}, {14, "sine"}};
} // namespace

TEST_CASE("voice keys: the board's install: power-on plays strisy, the factory layout's keys select the engines in slot order") {
	Board bd; // (on the factory store: every awva engine a module, in the install's slot order)
	CHECK(lines(bd.cmd("o", 40)).size() > 10);
	CHECK(state(bd).voice == 0); // (the built-in engine's first entry: the settings name no other)
	CHECK(engine_at(bd, 0) == "strisy");
	CHECK(note_rms(bd) > 1e-4);
	CHECK(slot_line(bd, 15) == "a 15 empty - - - - - - -"); // (eleven engines, twelve keys)
	for (const auto& [key, engine] : kFactoryKeys) {
		CAPTURE(key);
		CHECK(slot_line(bd, key).rfind("a " + std::to_string(key) + " ok ", 0) == 0);
		CHECK(!layout_line(bd, key).empty());
		settings_press(bd, key);
		const int v = state(bd).voice;
		settings_release(bd, key);
		CHECK(engine_at(bd, v) == engine);
		CHECK(v == entries_of(bd, engine).at(0)); // (on its first preset)
		CHECK(note_rms(bd) > 1e-4);
	}
}

TEST_CASE("voice keys: the factory layout follows the install: a module left out moves the next ones up, none leaves strisy alone") {
	// every awva engine but the wind
	const test_packages::Store st{"va", "modal", "bowed", "ep", "brass", "accordion", "clarinet", "reed", "sine"};
	const sv_options o = st.options();
	Board bd(&o);
	CHECK(entries_of(bd, "wind").empty());
	const std::vector<std::pair<int, std::string>> keys = {{18, "strisy"}, {20, "va"}, {22, "modal"}, {24, "bowed"}, {26, "ep"},
	    {28, "brass"}, {13, "accordion"}, {16, "clarinet"}, {10, "reed"}, {12, "sine"}};
	for (const auto& [key, engine] : keys) {
		CAPTURE(key);
		settings_press(bd, key);
		const int v = state(bd).voice;
		settings_release(bd, key);
		CHECK(engine_at(bd, v) == engine);
	}
	// a key the layout leaves without an engine: dark, left out of StcX, does nothing
	CHECK(slot_line(bd, 14) == "a 14 empty - - - - - - -");
	CHECK(layout_line(bd, 14).empty());
	const int voice = state(bd).voice;
	settings_press(bd, 14);
	settings_release(bd, 14);
	CHECK(state(bd).voice == voice);
	CHECK(bd.cmd("K\x0e") == "K err 14\r\n"); // StcK refuses it
	// nothing installed: strisy at power on, every key but strisy's dark
	const test_packages::Store none{};
	const sv_options o2 = none.options();
	Board bare(&o2);
	CHECK(state(bare).voice == 0);
	CHECK(engine_at(bare, 0) == "strisy");
	CHECK(note_rms(bare) > 1e-4);
	for (const auto& [key, engine] : kFactoryKeys) {
		CAPTURE(key);
		CHECK(slot_line(bare, key).rfind("a " + std::to_string(key) + (engine == "strisy" ? " ok " : " empty "), 0) == 0);
		CHECK(layout_line(bare, key).empty() == (engine != "strisy"));
	}
}
