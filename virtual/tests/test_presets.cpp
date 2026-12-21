// The sound presets on the virtual board (src/app/presets.cpp, doc/preset_store.md): the console's
// J j F x O, the store in the board's flash (RAM here, with the board's rules and power cuts:
// virtual/board/bank2_flash_host.cpp), a settings preset's sound.
//
// A factory preset file of the engines repository, uploaded and opened, gives the engine exactly
// the values and the sound of its factory voice; a saved voice comes back after a reset; a preset
// of another version of the engine loads by name with the report; and a power cut at any flash
// write leaves the store as it was before the write or after it, and working.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <regex>
#include <string>
#include <tuple>
#include <vector>

#include "board.h"
#include "doctest/doctest.h"

namespace {

std::string file(const std::string& rel) {
	std::ifstream f(std::filesystem::path(AWVA_PRESETS_DIR) / rel, std::ios::binary);
	REQUIRE_MESSAGE(f.good(), "no " << rel);
	std::stringstream ss;
	ss << f.rdbuf();
	return ss.str();
}

std::string le16(uint16_t v) { return {static_cast<char>(v & 0xff), static_cast<char>(v >> 8)}; }

std::string upload(uint8_t kind, const std::string& body) {
	const auto n = static_cast<uint32_t>(body.size());
	std::string s = "StcF";
	s += static_cast<char>(kind);
	for (int i = 0; i < 4; i++) s += static_cast<char>((n >> (8 * i)) & 0xff);
	return s + body;
}

std::vector<std::string> lines(const std::string& r) {
	std::vector<std::string> l = vt::lines(r);
	while (!l.empty() && l.back().empty()) l.pop_back();
	return l;
}

// a J line's fields: id, engine, version, title, description
struct Listed {
	unsigned id = 0;
	std::string engine, version, title, description;
};
std::vector<Listed> listed(vt::Board& b) {
	std::vector<Listed> out;
	for (const std::string& l : lines(b.cmd("J", 60))) {
		std::istringstream in(l);
		std::string j;
		Listed e;
		if (!(in >> j >> e.id >> e.engine >> e.version) || j != "J") continue;
		std::string rest;
		std::getline(in, rest);
		if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
		const size_t bar = rest.find('|');
		REQUIRE_MESSAGE(bar != std::string::npos, l);
		e.title = rest.substr(0, bar);
		e.description = rest.substr(bar + 1);
		out.push_back(e);
	}
	return out;
}
// the id of the factory preset titled `title` of `engine` (0: none)
uint16_t id_of(vt::Board& b, const std::string& engine, const std::string& title) {
	for (const Listed& e : listed(b))
		if (e.id >= 0x8000 && e.engine == engine && e.title == title) return static_cast<uint16_t>(e.id);
	return 0;
}
// the id of the user preset titled `title` of `engine` (0: none)
uint16_t user_id(vt::Board& b, const std::string& engine, const std::string& title) {
	for (const Listed& e : listed(b))
		if (e.id < 0x8000 && e.engine == engine && e.title == title) return static_cast<uint16_t>(e.id);
	return 0;
}
// a save's bytes (F kind 2)
std::string save(const std::string& title, const std::string& description = "") {
	return "{\"title\": \"" + title + "\", \"description\": \"" + description + "\"}";
}

// the current voice's parameter values (StcP's lines without the header)
std::vector<std::string> values(vt::Board& b) {
	std::vector<std::string> l = lines(b.cmd("p", 60));
	REQUIRE(!l.empty());
	return {l.begin() + 1, l.end()};
}

int voice_of(vt::Board& b) {
	sv_state s{};
	s.size = sizeof s;
	sv_get_state(b.b, &s);
	return s.voice;
}

// a note held for half a second: the engine's output
std::vector<float> play(vt::Board& b) {
	sv_test(b.b, SV_TEST_MOTION_OFF, 0);
	sv_test(b.b, SV_TEST_FX_INIT, 0);
	b.run_ms(20);
	sv_inject_key(b.b, 0, 30, 6000, 3000, 0, 0);
	std::vector<float> e(24000);
	sv_render_taps(b.b, 24000, nullptr, e.data(), nullptr);
	sv_inject_key(b.b, 0, 30, 0, 0, 0, 0);
	return e;
}

bool same(const std::vector<float>& a, const std::vector<float>& b) {
	return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

std::string config(const std::vector<std::pair<std::string, std::string>>& recs) {
	std::string data;
	auto field = [&](std::string s) {
		s.resize(8, ' ');
		data += s;
	};
	field("MConfig ");
	field("v1.0");
	for (const auto& [k, v] : recs) {
		field(k);
		field(v);
	}
	field("MCfgEnd ");
	field("");
	return data;
}

} // namespace

TEST_CASE("presets: StcJ lists every voice as a factory preset, then the store's (none yet)") {
	vt::Board b;
	const std::vector<std::string> l = lines(b.cmd("J", 60));
	const std::vector<std::string> v = lines(b.cmd("v", 60));
	REQUIRE(!v.empty());
	CHECK(v.back() == "v end");
	REQUIRE(l.size() == v.size()); // (a line per voice and the end line, each)
	CHECK(l.back() == "J end " + std::to_string(v.size() - 1));
	CHECK(id_of(b, "va", "pad") == 0x8000 + 256 * 1 + 1); // (va in slot 0, pad its preset 1)
	CHECK(lines(b.cmd("j" + le16(1))) == std::vector<std::string>{"j err no preset 1"});
	// a module's factory preset has no text, as on the board (its preset files stay in its package)
	CHECK(lines(b.cmd("j" + le16(0x8101))) == std::vector<std::string>{"j err no text 33025"});
	CHECK(lines(b.cmd("j" + le16(0x8000))) == std::vector<std::string>{"j err no text 32768"}); // (strisy: no presets)
	CHECK(lines(b.cmd("j" + le16(0xfff0))) == std::vector<std::string>{"j err no preset 65520"});
	for (const Listed& e : listed(b)) CHECK(e.description.empty());
	CHECK(lines(b.cmd("O" + le16(5))) == std::vector<std::string>{"O err no preset 5"});
}

TEST_CASE("presets: the exported byte count describes LF text even for a CRLF upload") {
	vt::Board b;
	const std::string text = file("va/01-pad.preset.json");
	std::string windows;
	for (const char c : text) {
		if (c == '\n') windows += '\r';
		windows += c;
	}
	REQUIRE(windows.size() > text.size());
	REQUIRE(lines(b.send(upload(1, windows), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const auto back = lines(b.cmd("j" + le16(1), 60));
	REQUIRE(back.size() >= 3);
	CHECK(back.front() == "j 1 " + std::to_string(text.size()));
	CHECK(back.back() == "j end");
}

TEST_CASE("presets: a factory preset file uploaded and opened is its factory voice, values and sound") {
	for (const auto& [engine, rel, title] : {std::tuple{"va", "va/01-pad.preset.json", "pad"}, std::tuple{"wind", "wind/03-alto-sax.preset.json", "alto sax"},
	         std::tuple{"modal", "modal/05-wine-glass.preset.json", "wine glass"}, std::tuple{"accordion", "accordion/04-musette.preset.json", "musette"}}) {
		CAPTURE(rel);
		const std::string text = file(rel);
		vt::Board a;
		CHECK(lines(a.send(upload(1, text), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
		// its text back as it went in
		std::vector<std::string> back = lines(a.cmd("j" + le16(1), 60));
		REQUIRE(back.size() >= 3);
		CHECK(back.front() == "j 1 " + std::to_string(text.size()));
		CHECK(back.back() == "j end");
		std::string joined;
		for (size_t i = 1; i + 1 < back.size(); i++) joined += back[i] + "\n";
		CHECK(joined == text);
		CHECK(user_id(a, engine, title) == 1);
		// opened: the engine's first voice from a clean start, then the file's values
		const std::vector<std::string> o = lines(a.cmd("O" + le16(1), 60));
		REQUIRE(o.size() == 1);
		CHECK(o[0].rfind("O ok 1 voice ", 0) == 0);
		CHECK(o[0].substr(o[0].size() - 6) == " exact");
		// the factory voice on another board
		vt::Board f;
		const uint16_t fid = id_of(f, engine, title);
		REQUIRE(fid != 0);
		CHECK(lines(f.cmd("O" + le16(fid), 60)).at(0).rfind("O ok " + std::to_string(fid) + " voice ", 0) == 0);
		CHECK(values(a) == values(f));
		CHECK(same(play(a), play(f)));
	}
}

TEST_CASE("presets: a preset of another version of its engine loads by name, with the report") {
	std::string text = file("va/01-pad.preset.json");
	// a value out of today's range, a parameter this version doesn't have, one it lacks
	auto set = [&](const std::string& name, const std::string& v) {
		const size_t p = text.find("\"" + name + "\": ");
		REQUIRE(p != std::string::npos);
		const size_t e = text.find_first_of(",\n", p + name.size() + 4);
		text.replace(p, e - p, "\"" + name + "\": " + v);
	};
	set("gain", "99");
	set("sync", "1, \"retired\": 0.5");
	const size_t d = text.find("    \"vib_hz\": ");
	REQUIRE(d != std::string::npos);
	const size_t eol = text.find('\n', d);
	if (text[eol - 1] == ',') text.erase(d, eol + 1 - d);          // vib_hz gone: its line, its comma
	else text.erase(text.rfind(',', d), eol - text.rfind(',', d)); // (vib_hz the last: the comma before it)
	vt::Board b;
	REQUIRE(lines(b.send(upload(1, text), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const std::vector<std::string> o = lines(b.cmd("O" + le16(1), 60));
	REQUIRE(o.size() == 3);
	CHECK(o[0].rfind("O ok 1 voice ", 0) == 0);
	CHECK(o[0].find(" clamped 1 skipped 1 missing 1") != std::string::npos);
	CHECK(o[1] == "O clamped gain");
	CHECK(o[2] == "O skipped retired");
}

TEST_CASE("presets: the current voice saved (F kind 2), kept over a reset, opened again, deleted") {
	vt::Board b;
	const uint16_t fid = id_of(b, "bowed", "cello");
	REQUIRE(fid != 0);
	REQUIRE(lines(b.cmd("O" + le16(fid), 60)).size() == 1);
	// an edit: parameter 0 to its maximum (Q, target 0)
	const std::vector<std::string> before = values(b);
	std::istringstream first(before.at(0));
	std::string idx, name, group, lo, hi;
	first >> idx >> name >> group >> lo >> hi;
	uint32_t max_bits = std::stoul(hi, nullptr, 16);
	std::string q = "StcQ";
	q += '\0';
	q += '\0';
	for (int i = 0; i < 4; i++) q += static_cast<char>((max_bits >> (8 * i)) & 0xff);
	b.send(q, 40);
	const std::vector<std::string> edited = values(b);
	REQUIRE(edited != before);
	CHECK(lines(b.send(upload(2, save("my cello", "darker | slower")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	// over a reset (the flash stays)
	sv_test(b.b, SV_TEST_RESET, 0);
	b.run_ms(1500);
	CHECK(user_id(b, "bowed", "my cello") == 1);
	bool described = false;
	for (const Listed& e : listed(b)) described = described || (e.id == 1 && e.description == "darker | slower" && e.version != "-");
	CHECK(described);
	const std::vector<std::string> text = lines(b.cmd("j" + le16(1), 60));
	REQUIRE(text.size() > 3);
	CHECK(text[1] == "{");
	CHECK(text[2] == "  \"format\": \"awva-preset/1\",");
	CHECK(lines(b.cmd("O" + le16(1), 60)).at(0).find(" exact") != std::string::npos);
	CHECK(values(b) == edited);
	// deleted: gone, and its id is not given again
	CHECK(lines(b.cmd("x" + le16(1))) == std::vector<std::string>{"x ok 1"});
	CHECK(lines(b.cmd("x" + le16(1))) == std::vector<std::string>{"x err no preset 1"});
	CHECK(user_id(b, "bowed", "my cello") == 0);
	CHECK(lines(b.cmd("O" + le16(1))) == std::vector<std::string>{"O err no preset 1"});
	CHECK(lines(b.send(upload(2, save("again")), vt::kUploadMs)) == std::vector<std::string>{"F ok 2"});
	CHECK(lines(b.cmd("x" + le16(fid))) == std::vector<std::string>{"x err factory " + std::to_string(fid)});
}

TEST_CASE("presets: what an upload refuses (its bytes are taken whole all the same)") {
	vt::Board b;
	const std::string pad = file("va/01-pad.preset.json");
	std::string other = pad;
	other.replace(other.find("\"id\": \"va\""), 10, "\"id\": \"nope\"");
	CHECK(lines(b.send(upload(1, other), vt::kUploadMs)) == std::vector<std::string>{"F err engine nope"});
	CHECK(lines(b.send(upload(1, "{\"format\": \"awva-preset/1\", StcB"), vt::kUploadMs)) == std::vector<std::string>{"F err syntax"});
	CHECK(lines(b.send(upload(1, "{\"engine\": {\"id\": \"va\"}}"), vt::kUploadMs)) == std::vector<std::string>{"F err no_format"});
	CHECK(lines(b.send(upload(3, "StcV"), vt::kUploadMs)) == std::vector<std::string>{"F err kind"});
	// bytes >= 0x80 (UTF-8): refused, kind 1 and 2, the first one's offset
	std::string utf8 = pad;
	const size_t at = utf8.find("\"pad\"");
	REQUIRE(at != std::string::npos);
	utf8.replace(at, 5, "\"p\xC3\xA4"
	                    "d\""); // ("d" apart: a hex escape takes every hex digit after it)
	CHECK(lines(b.send(upload(1, utf8), vt::kUploadMs)) == std::vector<std::string>{"F err not ascii " + std::to_string(at + 2)});
	CHECK(lines(b.send(upload(2, save("caf\xC3\xA9")), vt::kUploadMs)) == std::vector<std::string>{"F err not ascii 14"});
	CHECK(lines(b.send(upload(2, save("plain", "\x80")), vt::kUploadMs)) == std::vector<std::string>{"F err not ascii 35"});
	CHECK(lines(b.send(upload(1, ""), vt::kUploadMs)) == std::vector<std::string>{"F err empty"});
	CHECK(lines(b.send(upload(2, save(std::string(80, 't'))), vt::kUploadMs)) == std::vector<std::string>{"F err fields"});
	CHECK(lines(b.send(upload(2, "my title"), vt::kUploadMs)) == std::vector<std::string>{"F err fields"});
	CHECK(lines(b.send(upload(2, std::string(1025, ' ')), vt::kUploadMs)) == std::vector<std::string>{"F err too long"});
	CHECK(lines(b.send(upload(2, "{\"title\": \"t\", \"later\": [1, {\"x\": 2}]}"), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	CHECK(lines(b.send(upload(1, std::string(9000, ' ')), 200)) == std::vector<std::string>{"F err too long"});
	// cut off: the rest never comes; the next command after the gap is a command
	std::string cut = upload(1, pad);
	cut.resize(cut.size() - 100);
	CHECK(lines(b.send(cut, 300)) == std::vector<std::string>{"F err cut off"});
	CHECK(lines(b.cmd("J", 60)).back() == "J end " + std::to_string(lines(b.cmd("v", 60)).size())); // (the voices, "v end" left out, + the save above)
	CHECK(voice_of(b) >= 0);
}

TEST_CASE("presets: a power cut at any flash write leaves the store before or after it, and working") {
	const std::string pad = file("va/01-pad.preset.json");
	int before = 0, after = 0;
	for (int cut = 1; cut <= 70; cut++) {
		CAPTURE(cut);
		vt::Board b;
		sv_test(b.b, SV_TEST_FLASH_ERASE_MS, 0); // (70 boards: the erases' time is not what this is about)
		REQUIRE(lines(b.send(upload(1, pad), 60)) == std::vector<std::string>{"F ok 1"});
		REQUIRE(lines(b.send(upload(2, save("saved")), 60)) == std::vector<std::string>{"F ok 2"});
		REQUIRE(lines(b.cmd("x" + le16(1), 60)) == std::vector<std::string>{"x ok 1"});
		// the power fails within the next upload (the first one's flash writes: an erase, then words)
		sv_test(b.b, SV_TEST_FLASH_CUT, cut);
		const std::string r = b.send(upload(1, pad), 60);
		b.run_ms(1500); // (the restart, if it came)
		sv_test(b.b, SV_TEST_FLASH_CUT, 0);
		const uint16_t got = user_id(b, "va", "pad");
		CHECK(user_id(b, "strisy", "saved") == 2); // (a save is of the voice that plays: strisy, at power on)
		if (r.find("F ok 3") != std::string::npos) {
			CHECK(got == 3); // (it said ok: it is there)
		}
		if (got == 0) before++;
		else after++;
		// and it works on
		const std::vector<std::string> w = lines(b.send(upload(2, save("next")), 60));
		REQUIRE(w.size() == 1);
		CHECK(w[0].rfind("F ok ", 0) == 0);
		CHECK(user_id(b, "strisy", "next") > 2);
		// every write went to the store's two sectors of bank 2, none to the module slots (2-6)
		CHECK(sv_test(b.b, SV_TEST_FLASH_ERASES, 0) + sv_test(b.b, SV_TEST_FLASH_WRITES, 0) > 0);
		for (int s = 2; s < 7; s++) {
			CAPTURE(s);
			CHECK(sv_test(b.b, SV_TEST_FLASH_ERASES, s) == 0);
			CHECK(sv_test(b.b, SV_TEST_FLASH_WRITES, s) == 0);
		}
	}
	CHECK(before > 0);
	CHECK(after > 0);
}

TEST_CASE("presets: Stcb reports bank 2's controller, read only, and the store's erase and words as they were written") {
	vt::Board b;
	const std::string first = "bank2 writes on cr2 00000021 sr2 00000000 optsr 00000000 wpsn2 000000FF prar2 000000FF scar2 000000FF";
	CHECK(lines(b.cmd("b")).at(0) == first);
	REQUIRE(lines(b.send(upload(1, file("va/01-pad.preset.json")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const std::string r = b.cmd("b");
	INFO(r);
	const std::vector<std::string> l = lines(r);
	REQUIRE(l.size() == 3);
	CHECK(l[0] == first);
	// the store's sector erased first (the board's longest erase here: 2.2 s), then its words
	CHECK(std::regex_match(l[1], std::regex(R"(bank2 erase [1-9][0-9]* failed 0 last sector [01] ok 2200 ms ended sr2 00000000)")));
	CHECK(std::regex_match(l[2], std::regex(R"(bank2 program [1-9][0-9]* failed 0 last sector [01] offset [0-9A-F]{5} ok 0 ms ended sr2 00000000)")));
	CHECK(b.cmd("b") == r); // (read only)
}

TEST_CASE("presets: bank 2 kept across boards (sv_get_bank2 into sv_options.bank2)") {
	std::vector<uint8_t> bank2(SV_BANK2_SIZE);
	{
		vt::Board a;
		REQUIRE(lines(a.send(upload(2, save("kept")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
		REQUIRE(sv_get_bank2(a.b, bank2.data(), static_cast<int32_t>(bank2.size())) == SV_BANK2_SIZE);
	}
	sv_options o{};
	o.size = sizeof o;
	o.bank2 = bank2.data();
	o.bank2_len = static_cast<uint32_t>(bank2.size());
	vt::Board b(&o);
	CHECK(user_id(b, "strisy", "kept") == 1); // (strisy's: the voice at power on)
	vt::Board fresh;
	CHECK(user_id(fresh, "strisy", "kept") == 0);
}

TEST_CASE("presets: a settings preset's sound (sound = an id): a user preset, a factory one") {
	vt::Board probe;
	const uint16_t cello = id_of(probe, "bowed", "cello");
	REQUIRE(cello != 0);
	const std::string data = config({{"iP3sound", "1"}, {"iP4sound", std::to_string(cello)}});
	sv_options o{};
	o.size = sizeof o;
	o.flash = reinterpret_cast<const uint8_t*>(data.data());
	o.flash_len = static_cast<uint32_t>(data.size());
	vt::Board b(&o);
	const std::string pad = file("va/01-pad.preset.json");
	REQUIRE(lines(b.send(upload(1, pad), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const std::vector<std::string> start = values(b);
	b.send(std::string("StcK") + static_cast<char>(39), 100); // settings preset 3
	const int v3 = voice_of(b);
	CHECK(values(b) != start);
	// what opening it on the console gives
	vt::Board c;
	REQUIRE(lines(c.send(upload(1, pad), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	REQUIRE(lines(c.cmd("O" + le16(1), 60)).size() == 1);
	CHECK(voice_of(c) == v3);
	CHECK(values(b) == values(c));
	b.send(std::string("StcK") + static_cast<char>(41), 100); // settings preset 4: the factory cello
	vt::Board d;
	REQUIRE(lines(d.cmd("O" + le16(cello), 60)).size() == 1);
	CHECK(voice_of(b) == voice_of(d));
}

TEST_CASE("presets: live edits survive a voice switch for the session, a preset opened onto the voice replaces them, a restart forgets them") {
	vt::Board b;
	const auto open = [&b](const char* engine, const char* title) {
		const uint16_t id = id_of(b, engine, title);
		REQUIRE(id != 0);
		REQUIRE(lines(b.cmd("O" + le16(id), 60)).size() == 1);
		return voice_of(b);
	};
	const auto to = [&b](int entry) {
		REQUIRE(sv_select_voice(b.b, entry) == 0);
		b.run_ms(20);
		REQUIRE(voice_of(b) == entry);
	};
	// a parameter the presets set (cello's and violin's differ): those a switch used to reset
	const int violin = open("bowed", "violin");
	const std::vector<std::string> violin_fresh = values(b);
	const int cello = open("bowed", "cello");
	const std::vector<std::string> fresh = values(b);
	REQUIRE(fresh.size() == violin_fresh.size());
	size_t k = 0;
	while (k < fresh.size() && fresh[k] == violin_fresh[k]) k++;
	REQUIRE(k < fresh.size());
	// edits: that parameter to violin's value, through Q (target 0)
	const auto edit = [&b, &violin_fresh, k]() {
		std::istringstream line(violin_fresh.at(k));
		std::string idx, name, group, lo, hi, value;
		line >> idx >> name >> group >> lo >> hi >> value;
		const uint32_t bits = std::stoul(value, nullptr, 16);
		std::string q = "StcQ";
		q += '\0';
		q += static_cast<char>(std::stoi(idx));
		for (int i = 0; i < 4; i++) q += static_cast<char>((bits >> (8 * i)) & 0xff);
		b.send(q, 40);
	};
	edit();
	const std::vector<std::string> edited = values(b);
	REQUIRE(edited != fresh);
	REQUIRE(edited[k] == violin_fresh[k]);
	const int pad = open("va", "pad");
	const std::vector<std::string> pad_fresh = values(b);
	// back: the edit again; the other voices as they were
	to(cello);
	CHECK(values(b) == edited);
	to(violin);
	CHECK(values(b) == violin_fresh);
	to(pad);
	CHECK(values(b) == pad_fresh);
	to(cello);
	CHECK(values(b) == edited);
	// a preset opened onto the voice: its values, the edit gone (and gone after a switch too)
	CHECK(open("bowed", "cello") == cello);
	CHECK(values(b) == fresh);
	to(pad);
	to(cello);
	CHECK(values(b) == fresh);
	// a restart forgets them (they are not saved)
	edit();
	REQUIRE(values(b) == edited);
	to(pad);
	sv_test(b.b, SV_TEST_RESET, 0);
	b.run_ms(1500);
	to(cello);
	CHECK(values(b) == fresh);
}

TEST_CASE("presets: a parameter write and a preset load the board took before another voice's selection stay with their voice") {
	vt::Board b;
	const auto open = [&b](const char* engine, const char* title) {
		const uint16_t id = id_of(b, engine, title);
		REQUIRE(id != 0);
		REQUIRE(lines(b.cmd("O" + le16(id), 60)).size() == 1);
		return voice_of(b);
	};
	const auto to = [&b](int entry) {
		REQUIRE(sv_select_voice(b.b, entry) == 0);
		b.run_ms(20);
		REQUIRE(voice_of(b) == entry);
	};
	const auto w = [](int entry) { return "StcW" + le16(static_cast<uint16_t>(entry)); };
	const int violin = open("bowed", "violin");
	const std::vector<std::string> violin_fresh = values(b);
	const int cello = open("bowed", "cello");
	const std::vector<std::string> cello_fresh = values(b);
	size_t k = 0;
	while (k < cello_fresh.size() && cello_fresh[k] == violin_fresh[k]) k++;
	REQUIRE(k < cello_fresh.size());
	// Q: parameter k (target 0) to its value in a StcP line
	const auto q_of = [](const std::string& values_line) {
		std::istringstream line(values_line);
		std::string idx, name, group, lo, hi, value;
		line >> idx >> name >> group >> lo >> hi >> value;
		const uint32_t bits = std::stoul(value, nullptr, 16);
		std::string q = "StcQ";
		q += '\0';
		q += static_cast<char>(std::stoi(idx));
		for (int i = 0; i < 4; i++) q += static_cast<char>((bits >> (8 * i)) & 0xff);
		return q;
	};
	const std::string q = q_of(violin_fresh.at(k));

	SUBCASE("a save observes an earlier edit in the same write") {
		REQUIRE(lines(b.send(q + upload(2, save("edited")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
		const auto edited = values(b);
		REQUIRE(edited != cello_fresh);
		open("bowed", "cello");
		b.cmd("O" + le16(1), 60);
		CHECK(values(b) == edited);
		b.cmd("z14", 2600);
		CHECK(values(b) == edited);
	}
	SUBCASE("a fresh open supersedes queued edits and a pending load of that entry") {
		const auto fresh = "StcO" + le16(id_of(b, "bowed", "violin"));
		REQUIRE(lines(b.send(upload(2, save("cello")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
		b.send("StcO" + le16(1) + fresh, 60);
		CHECK(values(b) == violin_fresh);
		b.send(q_of(cello_fresh.at(k)) + fresh, 60);
		CHECK(values(b) == violin_fresh);
	}
	SUBCASE("a write, then a switch in the same breath: the write is the voice's it was written for") {
		b.send(q + w(violin), 40); // (both before the next block)
		REQUIRE(voice_of(b) == violin);
		CHECK(values(b) == violin_fresh); // (before: cello's write went into violin)
		to(cello);
		CHECK(values(b).at(k) == violin_fresh.at(k)); // (before: lost)
	}
	SUBCASE("a fresh open, then another voice selected before the block: the open is given up, the voice's edits kept") {
		to(violin);
		b.send(q_of(cello_fresh.at(k)), 40); // (cello's value onto violin)
		const std::vector<std::string> edited = values(b);
		REQUIRE(edited != violin_fresh);
		to(cello);
		b.send("StcO" + le16(id_of(b, "bowed", "violin")) + w(cello), 60);
		REQUIRE(voice_of(b) == cello);
		to(violin);
		CHECK(values(b) == edited); // (before: opened fresh now, its edits forgotten)
	}
	SUBCASE("a user preset's load, then another voice selected before the block: the load is given up, the next one isn't busy") {
		to(violin);
		REQUIRE(lines(b.send(upload(2, save("mine")), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
		to(cello);
		b.send("StcO" + le16(1) + w(cello), 60);
		REQUIRE(voice_of(b) == cello);
		const std::vector<std::string> l = lines(b.cmd("O" + le16(1), 60));
		REQUIRE(l.size() == 1);
		CHECK(l[0].rfind("O ok 1", 0) == 0); // (before: "O err busy" until violin was selected again)
		CHECK(voice_of(b) == violin);
	}
}

TEST_CASE("presets: while the store writes bank 2 no module's code runs: a module's voice is silent through the erase, then plays on, the built-in engine plays through") {
	for (const bool module : {true, false}) {
		CAPTURE(module);
		vt::Board b;
		REQUIRE(sv_test(b.b, SV_TEST_OPEN_VOICE, module ? 1 : 0) == 0); // (entry 1: the va's first, a module; 0: strisy, built in)
		sv_test(b.b, SV_TEST_MOTION_OFF, 0);
		b.run_ms(40);
		REQUIRE(lines(b.cmd("v")).size() > 1);
		sv_inject_key(b.b, 0, 30, 6000, 3000, 0, 0);
		b.run_ms(200);
		const auto peak = [](const std::vector<float>& x, size_t from) {
			float p = 0.0f;
			for (size_t i = from; i < x.size(); i++) p = std::max(p, std::fabs(x[i]));
			return p;
		};
		// a save: the store's first write erases its sector first (2.2 s on this board)
		b.read();
		const std::string up = upload(2, save("through"));
		sv_console_write(b.b, reinterpret_cast<const uint8_t*>(up.data()), static_cast<int32_t>(up.size()));
		std::vector<float> during(48000);
		sv_render_taps(b.b, static_cast<int32_t>(during.size()), nullptr, during.data(), nullptr);
		if (module) CHECK(peak(during, 4800) == 0.0f); // (before: it ran, from bank 2 under its erase)
		else CHECK(peak(during, 4800) > 0.0f);
		b.run_ms(vt::kUploadMs);
		CHECK(lines(b.read()) == std::vector<std::string>{"F ok 1"});
		std::vector<float> after(9600);
		sv_render_taps(b.b, static_cast<int32_t>(after.size()), nullptr, after.data(), nullptr);
		CHECK(peak(after, 0) > 0.0f);
		sv_inject_key(b.b, 0, 30, 0, 0, 0, 0);
	}
}
