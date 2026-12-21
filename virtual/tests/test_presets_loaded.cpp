// The sound presets of a loaded engine (a package's, installed into a slot): the same commands,
// the same store, the engine reached through its component (load_preset, save_preset). A factory
// preset has no text, as on the board (its file stays in the package): these tests upload the
// engine's preset files. modal2 (fixtures/nsc_renamed.cpp) is the modal engine's
// component under its own id, installed next to modal's own package, so the two compare.
// With STRISO_SAX_PACKAGE set (the sax's engine package, a .awvapkg file), the same for the sax.
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "board.h"
#include "doctest/doctest.h"
#include "test_packages.h"

namespace {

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

struct Listed {
	unsigned id = 0;
	std::string engine, title;
};
std::vector<Listed> listed(vt::Board& b) {
	std::vector<Listed> out;
	for (const std::string& l : lines(b.cmd("J", 60))) {
		std::istringstream in(l);
		std::string j, ver;
		Listed e;
		if (!(in >> j >> e.id >> e.engine >> ver) || j != "J") continue;
		std::string rest;
		std::getline(in, rest);
		if (!rest.empty() && rest[0] == ' ') rest.erase(0, 1);
		e.title = rest.substr(0, rest.find('|'));
		out.push_back(e);
	}
	return out;
}
uint16_t id_of(vt::Board& b, const std::string& engine, const std::string& title, bool user = false) {
	for (const Listed& e : listed(b))
		if ((e.id < 0x8000) == user && e.engine == engine && e.title == title) return static_cast<uint16_t>(e.id);
	return 0;
}

// modal's factory preset file titled `title`, as `engine`'s (modal2: modal's component under its own id)
std::string factory_file(const std::string& engine, const std::string& title) {
	for (const auto& f : std::filesystem::directory_iterator(std::filesystem::path(AWVA_PRESETS_DIR) / "modal")) {
		std::ifstream in(f.path(), std::ios::binary);
		std::stringstream ss;
		ss << in.rdbuf();
		std::string t = ss.str();
		if (t.find("\"title\": \"" + title + "\"") == std::string::npos) continue;
		const std::string id = R"("id": "modal",)";
		REQUIRE(t.find(id) != std::string::npos);
		return t.replace(t.find(id), id.size(), R"("id": ")" + engine + "\",");
	}
	FAIL("no modal preset " << title);
	return {};
}

// a preset's text (Stcj), as it was stored or made
std::string text_of(vt::Board& b, uint16_t id) {
	const std::vector<std::string> l = lines(b.cmd("j" + le16(id), 200));
	REQUIRE(l.size() > 2);
	REQUIRE(l.back() == "j end");
	std::string t;
	for (size_t i = 1; i + 1 < l.size(); i++) t += l[i] + "\n";
	return t;
}

std::vector<std::string> values(vt::Board& b) {
	std::vector<std::string> l = lines(b.cmd("p", 60));
	REQUIRE(!l.empty());
	return {l.begin() + 1, l.end()};
}

std::string heroes(vt::Board& b) {
	const std::vector<std::string> l = lines(b.cmd("H", 60));
	REQUIRE(l.size() == 1);
	const std::string h = l[0].substr(l[0].find(' ', 2) + 1);
	return h.substr(0, h.find(" |"));
}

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

vt::Board loaded(const test_packages::Store& st) {
	const sv_options o = st.options();
	return vt::Board(&o);
}

std::string replace(std::string s, const std::string& a, const std::string& b) {
	const size_t p = s.find(a);
	REQUIRE_MESSAGE(p != std::string::npos, a);
	return s.replace(p, a.size(), b);
}

} // namespace

TEST_CASE("presets of a loaded engine: listed from its descriptor, a factory preset without text as on the board") {
	const test_packages::Store st{"modal", "modal2"};
	vt::Board b = loaded(st);
	// modal2's factory presets after modal's (its slot after modal's), as modal's
	for (const char* t : {"vibraphone", "marimba", "glockenspiel", "bell", "kalimba", "wine glass"}) {
		CAPTURE(t);
		CHECK(id_of(b, "modal", t) != 0);
		CHECK(id_of(b, "modal2", t) == id_of(b, "modal", t) + 256);
		const uint16_t id = id_of(b, "modal2", t);
		CHECK(lines(b.cmd("j" + le16(id))) == std::vector<std::string>{"j err no text " + std::to_string(id)});
	}
}

TEST_CASE("presets of a loaded engine: opened, saved, loaded back, bit for bit as through the component") {
	const test_packages::Store st{"modal", "modal2"};
	vt::Board b = loaded(st);
	const uint16_t fid = id_of(b, "modal2", "kalimba");
	REQUIRE(fid != 0);
	// the factory file installed and opened: the factory voice, values and sound
	const std::string text = factory_file("modal2", "kalimba");
	REQUIRE(lines(b.send(upload(1, text), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const std::vector<std::string> o = lines(b.cmd("O" + le16(1), 60));
	REQUIRE(o.size() == 1);
	CHECK(o[0].rfind("O ok 1 voice ", 0) == 0);
	CHECK(o[0].substr(o[0].size() - 6) == " exact");
	vt::Board f = loaded(st);
	REQUIRE(lines(f.cmd("O" + le16(fid), 60)).size() == 1);
	CHECK(values(b) == values(f));
	CHECK(play(b) == play(f));
	// saved through the component (F kind 2) after an edit, then loaded back: the same values
	std::string q = "StcQ";
	q += '\0';
	q += '\0';
	const float v = 2.5f;
	uint32_t u;
	std::memcpy(&u, &v, 4);
	for (int i = 0; i < 4; i++) q += static_cast<char>((u >> (8 * i)) & 0xff);
	b.send(q, 40);
	const std::vector<std::string> edited = values(b);
	REQUIRE(lines(b.send(upload(2, R"({"title": "my kalimba", "description": "louder"})"), vt::kUploadMs)) == std::vector<std::string>{"F ok 2"});
	const std::string saved = text_of(b, 2);
	CHECK(saved.find("\"id\": \"modal2\"") != std::string::npos);
	CHECK(saved.find("\"description\": \"louder\"") != std::string::npos);
	REQUIRE(lines(b.cmd("O" + le16(fid), 60)).size() == 1); // (another sound in between)
	CHECK(lines(b.cmd("O" + le16(2), 60)).at(0).find(" exact") != std::string::npos);
	CHECK(values(b) == edited);
}

TEST_CASE("presets of a loaded engine: another version's preset by name, the report as for a compiled-in one") {
	const test_packages::Store st{"modal", "modal2"};
	vt::Board b = loaded(st);
	std::string t = factory_file("modal2", "bell");
	t = replace(t, "\"level\": ", "\"retired\": 1,\n    \"level\": ");
	t = replace(t, "\"decay\": 1", "\"decay\": 99");
	REQUIRE(lines(b.send(upload(1, t), vt::kUploadMs)) == std::vector<std::string>{"F ok 1"});
	const std::vector<std::string> o = lines(b.cmd("O" + le16(1), 60));
	REQUIRE(o.size() == 3);
	CHECK(o[0].find(" clamped 1 skipped 1 missing 0") != std::string::npos);
	CHECK(o[1] == "O clamped decay");
	CHECK(o[2] == "O skipped retired");
}

TEST_CASE("presets keep their heroes: a preset's own heroes on StcH and in a save, from two slots") {
	const test_packages::Store st{"modal", "modal2"};
	vt::Board b = loaded(st);
	for (const char* engine : {"modal", "modal2"}) {
		CAPTURE(engine);
		std::string t = factory_file(engine, "vibraphone");
		const size_t h = t.find("\"heroes\": [");
		REQUIRE(h != std::string::npos);
		t.replace(h, t.find(']', h) + 1 - h, R"("heroes": ["decay", "hard", "rub"])");
		const std::vector<std::string> w = lines(b.send(upload(1, t), vt::kUploadMs));
		REQUIRE(w.size() == 1);
		const uint16_t id = static_cast<uint16_t>(std::atoi(w[0].c_str() + 5));
		REQUIRE(lines(b.cmd("O" + le16(id), 60)).size() == 1);
		CHECK(heroes(b) == "decay hard rub");
		REQUIRE(lines(b.send(upload(2, R"({"title": "kept heroes"})"), vt::kUploadMs)).at(0).rfind("F ok ", 0) == 0);
		CHECK(text_of(b, id_of(b, engine, "kept heroes", true)).find(R"("heroes": ["decay", "hard", "rub"])") != std::string::npos);
		// another voice: its own heroes again
		REQUIRE(lines(b.cmd("O" + le16(id_of(b, engine, "marimba")), 60)).size() == 1);
		CHECK(heroes(b) != "decay hard rub");
	}
}

TEST_CASE("presets of the sax package (STRISO_SAX_PACKAGE): listed, opened, no text") {
	const char* pkg = std::getenv("STRISO_SAX_PACKAGE");
	if (pkg == nullptr || *pkg == 0) {
		MESSAGE("STRISO_SAX_PACKAGE not set: skipped");
		return;
	}
	const test_packages::Store st{pkg};
	vt::Board b = loaded(st);
	for (const char* t : {"soprano sax", "alto sax", "tenor sax", "baritone sax"}) {
		CAPTURE(t);
		const uint16_t fid = id_of(b, "sax", t);
		REQUIRE(fid != 0);
		CHECK(lines(b.cmd("j" + le16(fid))) == std::vector<std::string>{"j err no text " + std::to_string(fid)});
		CHECK(lines(b.cmd("O" + le16(fid), 60)).at(0).rfind("O ok " + std::to_string(fid) + " voice ", 0) == 0);
	}
}
