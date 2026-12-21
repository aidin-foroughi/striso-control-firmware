// Engines loaded on the virtual board from engine packages installed into its slots (the one way
// an awva engine reaches it: test_packages.h; only strisy is compiled in): they are listed after
// strisy, and the accordion and the bowed render the same from any slot (bit for bit), through the
// board's synth thread (its voice controls, their gates), over every preset and the scripted
// performances, and the key streams (tools/harness/keys), each as its controls file. (That a module plays as its engine does
// on the PC, bit for bit: test_message_path.cpp.)
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "controls_file.h"
#include "key_stream.h"
#include "nsc/load.h"
#include "nsc/nsc.h"
#include "striso_virtual.h"
#include "test_packages.h"

namespace {

namespace dsp = awva;
constexpr int SR = 48000, NV = 10, BLK = 32;

std::string console(sv_board* b, const std::string& cmd) {
	uint8_t buf[8192];
	while (sv_console_read(b, buf, sizeof buf) > 0) {
	}
	const std::string bytes = "Stc" + cmd;
	sv_console_write(b, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size()));
	sv_advance_ms(b, 40);
	std::string out;
	int32_t n;
	while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
	return out;
}

// the voice entries of an engine (Stcv), in the board's order
std::vector<int> entries_of(sv_board* b, const std::string& engine) {
	const std::string list = console(b, "v");
	std::vector<int> e;
	size_t p = 0;
	while (p < list.size()) {
		size_t end = list.find("\r\n", p);
		if (end == std::string::npos) end = list.size();
		const std::string line = list.substr(p, end - p);
		p = end + 2;
		// "<* or space> <n> <engine>[:<preset>]"
		if (line.size() < 4) continue;
		const size_t sp = line.find(' ', 2);
		if (sp == std::string::npos) continue;
		const std::string name = line.substr(sp + 1);
		if (name.substr(0, name.find(':')) == engine) e.push_back(std::atoi(line.c_str() + 2));
	}
	return e;
}

struct Board {
	sv_board* b;
	// store: the slots it boots with (nullptr: none)
	explicit Board(const test_packages::Store* store) {
		const test_packages::Store none{};
		const sv_options o = (store ? store : &none)->options();
		b = sv_create(&o);
		REQUIRE(b != nullptr);
		sv_test(b, SV_TEST_MOTION_OFF, 0);
	}
	~Board() { sv_destroy(b); }
	void to_block() {
		sv_state st{};
		st.size = sizeof st;
		sv_get_state(b, &st);
		if (st.to_block > 0) sv_render_taps(b, st.to_block, nullptr, nullptr, nullptr);
	}
};

void render_pair(Board& a, int ea, Board& x, int ex, const striso::controls::File& player, double seconds, const std::string& what) {
	a.to_block();
	x.to_block();
	sv_select_voice(a.b, ea);
	sv_select_voice(x.b, ex);
	std::vector<dsp::NoteControls> vc(NV, dsp::note_at_rest);
	dsp::InstrumentControls g = dsp::instrument_at_rest;
	const int blocks = static_cast<int>(seconds * SR / BLK);
	std::vector<float> oa(static_cast<size_t>(blocks) * BLK), ox(oa.size());
	for (int k = 0; k < blocks; k++) {
		player.apply(static_cast<size_t>(k), vc.data(), NV, g);
		for (int v = 0; v < NV; v++) {
			const float c[6] = {vc[v].pitch, vc[v].pressure, vc[v].pressure_rate, 0.0f, vc[v].timbre, static_cast<float>(vc[v].starts)};
			sv_set_engine_controls(a.b, v, c);
			sv_set_engine_controls(x.b, v, c);
		}
		const float gv[8] = {g.motion.accel_g, 0.0f, 0.0f, -1.0f, g.motion.spin[0], g.motion.spin[1], g.motion.spin[2], g.sustain};
		sv_set_engine_controls(a.b, -1, gv);
		sv_set_engine_controls(x.b, -1, gv);
		REQUIRE(sv_render_taps(a.b, BLK, nullptr, &oa[static_cast<size_t>(k) * BLK], nullptr) == BLK);
		REQUIRE(sv_render_taps(x.b, BLK, nullptr, &ox[static_cast<size_t>(k) * BLK], nullptr) == BLK);
	}
	INFO(what);
	// Report the first mismatch even when the floats would print the same.
	if (std::memcmp(oa.data(), ox.data(), oa.size() * sizeof(float)) != 0) {
		for (size_t i = 0; i < oa.size(); ++i) {
			uint32_t left, right;
			static_assert(sizeof(left) == sizeof(float));
			std::memcpy(&left, &oa[i], sizeof(left));
			std::memcpy(&right, &ox[i], sizeof(right));
			if (left != right) {
				MESSAGE("sample " << i << ", block " << i / BLK << ", raw bits " << left << " vs " << right);
				break;
			}
		}
	}
	// bit for bit: the same library, loaded at another place
	CHECK(std::memcmp(oa.data(), ox.data(), oa.size() * sizeof(float)) == 0);
	double e2 = 0;
	for (float s : oa) e2 += static_cast<double>(s) * s;
	CHECK(e2 > 0.0);
}

} // namespace

TEST_CASE("external engines: the engines installed in slots are listed after the compiled-in strisy") {
	const test_packages::Store st{"accordion", "bowed"};
	Board none(nullptr), with(&st);
	CHECK(entries_of(none.b, "accordion").empty()); // (only strisy is compiled in)
	const std::vector<int> b = entries_of(with.b, "accordion");
	REQUIRE(!b.empty());
	sv_state s0{}, s1{};
	s0.size = s1.size = sizeof s0;
	sv_get_state(none.b, &s0);
	sv_get_state(with.b, &s1);
	CHECK(b[0] >= s0.voices); // (the loaded ones after every compiled-in entry)
	CHECK(s1.voices > s0.voices);
	CHECK(console(with.b, "H").find("H ") != std::string::npos);
}

TEST_CASE("external engines: a module's parameter words (Stcw), installed then loaded at boot, are the same from any slot") {
	const test_packages::Store st{"accordion"}, other{"bowed", "accordion"};
	Board b(&st), c(&other); // (the store installed, the board booted again from it)
	const auto words = [&](Board& x) {
		const std::vector<int> e = entries_of(x.b, "accordion");
		REQUIRE(!e.empty());
		REQUIRE(sv_select_voice(x.b, e[0]) == 0);
		sv_advance_ms(x.b, 30);
		const std::string w = console(x.b, "w");
		return w.substr(w.find('\n') + 1); // (after "words 0 <voice> <count>")
	};
	const std::string slot0 = words(b), slot1 = words(c);
	CHECK(slot0.rfind("0 level Level|", 0) == 0);
	CHECK(slot0.find(" - |") == std::string::npos);
	CHECK(slot1 == slot0);
}

TEST_CASE("external engines: accordion and bowed loaded render the same from any slot, bit for bit, through the board") {
	const test_packages::Store st{"accordion", "bowed"}, rev{"bowed", "accordion"};
	Board a(&st), x(&rev);
	for (const char* id : {"accordion", "bowed"}) {
		const std::vector<int> e = entries_of(a.b, id), ex = entries_of(x.b, id);
		REQUIRE(!e.empty());
		REQUIRE(ex.size() == e.size());
		const size_t presets = e.size();
		for (size_t p = 0; p < presets; p++) {
			for (const std::string perf : {std::string("default"), std::string(id)}) { // (the engine's own performance: awva's perf_<id>.h)
				const striso::controls::File pl = striso::controls::read((std::string(AWVA_PERFORMANCE_DIR) + "/" + perf + ".ctl").c_str());
				REQUIRE(pl.blocks() > 0);
				render_pair(a, e[p], x, ex[p], pl, 4.0, std::string(id) + " preset " + std::to_string(p) + " " + perf);
			}
		}
		const std::vector<std::string> streams = striso::keys::stream_files(STRISO_KEYS_DIR);
		REQUIRE(!streams.empty());
		for (const std::string& f : streams) {
			const std::string name = std::filesystem::path(f).stem().string();
			const striso::controls::File pl = striso::controls::read((std::string(STRISO_KEYS_CTL_DIR) + "/" + name + ".ctl").c_str());
			REQUIRE(pl.blocks() > 0);
			render_pair(a, e[0], x, ex[0], pl, 6.0, std::string(id) + " " + name);
		}
	}
}

namespace {

std::string lib_ext() {
#if defined(_WIN32)
	return ".dll";
#elif defined(__APPLE__)
	return ".dylib";
#else
	return ".so";
#endif
}

// the report, the same on every OS: the OS's own message for a library it would not load as
// "<os message>" (it must be there)
std::string normalised(const std::string& report) {
	std::string out;
	size_t p = 0;
	while (p < report.size()) {
		size_t e = report.find("\r\n", p);
		if (e == std::string::npos) e = report.size();
		std::string line = report.substr(p, e - p);
		p = e + 2;
		if (line.rfind("e err library ", 0) == 0) {
			const size_t bar = line.find('|');
			CHECK(bar != std::string::npos);
			CHECK(line.size() > bar + 1); // (the OS said something)
			line = line.substr(0, bar + 1) + "<os message>";
		}
		out += line + "\n";
	}
	return out;
}

} // namespace

TEST_CASE("external engines: Stce reports every slot's module, loaded or refused, in slot order") {
	// a library of another engine ABI, the accordion, bytes that are no library, a library without
	// nsc_entry, the bowed: in slots 0..4
	const test_packages::Store st{"abi99", "accordion", "junk", "noentry", "bowed"};
	std::string text;
	{
		Board b(&st);
		const std::vector<int> acc = entries_of(b.b, "accordion");
		REQUIRE(!acc.empty());
		text = normalised(console(b.b, "e"));
		// the loaded accordion's entries are where Stcv lists them
		CHECK(text.find("e ok " + std::to_string(acc[0]) + " " + std::to_string(acc.size()) + " ") != std::string::npos);
		CHECK(normalised(console(b.b, "e")) == text); // (read only)
	}
	Board none(nullptr);
	CHECK(normalised(console(none.b, "e")) == "e engines " + std::to_string(NSC_ABI) + " 0\ne end\n");
	const std::string path = std::string(STRISO_TRANSCRIPTS) + "/engines_report.txt";
	const char* upd = std::getenv("SV_UPDATE_TRANSCRIPTS");
	if (upd && *upd == '1') {
		std::ofstream(path, std::ios::binary) << text;
		return;
	}
	std::ifstream f(path, std::ios::binary);
	REQUIRE_MESSAGE(f.good(), "no transcript " << path << " (SV_UPDATE_TRANSCRIPTS=1 writes it)");
	std::stringstream ss;
	ss << f.rdbuf();
	std::string want = ss.str();
	want.erase(std::remove(want.begin(), want.end(), '\r'), want.end());
	CHECK(text == want);
}

TEST_CASE("external engines: a factory preset's id is its slot's: a module refused before it renumbers nothing") {
	// StcJ's first id of an engine (its first preset's)
	const auto first_id = [](sv_board* b, const std::string& engine) {
		std::istringstream in(console(b, "J"));
		std::string j, id, e;
		while (in >> j >> id >> e) {
			if (j == "J" && e == engine) return std::atoi(id.c_str());
			std::getline(in, j);
		}
		return -1;
	};
	const test_packages::Store refused_first{"abi99", "accordion"}, alone{"accordion"};
	Board b(&refused_first), a(&alone);
	CHECK(first_id(a.b, "accordion") == 0x8000 + 256 * 1); // (slot 0)
	CHECK(first_id(b.b, "accordion") == 0x8000 + 256 * 2); // (slot 1, engine 1 as in a)
	CHECK(first_id(a.b, "strisy") == 0x8000);
}

TEST_CASE("external engines: strisy takes 44100 Hz up (below 32 kHz it goes non-finite)") {
	nsc_library lib{};
	REQUIRE(nsc_load((std::string(NSC_COMPONENT_DIR) + "/strisy" + lib_ext()).c_str(), &lib) == 0);
	const nsc_desc& d = *lib.c->desc;
	CHECK(d.min_rate == 44100);
	std::vector<uint8_t> state(d.hot_bytes + 64), fast(d.stream_bytes + 64), large(d.bulk_bytes + 64);
	const auto aligned = [](std::vector<uint8_t>& m) { return static_cast<void*>(m.data() + (64 - reinterpret_cast<uintptr_t>(m.data()) % 64) % 64); };
	const auto init = [&](int32_t rate) {
		const nsc_config cfg = {rate, 0, NV};
		return lib.c->init(aligned(state), aligned(fast), aligned(large), &cfg);
	};
	CHECK(init(11025) == -1);
	CHECK(init(32000) == -1);
	CHECK(init(44099) == -1);
	CHECK(init(44100) == 0);
	// (finite at 44100: awva's component test and the conformance suite play every engine at its min_rate)
	nsc_unload(&lib);
}

TEST_CASE("external engines: strisy plays the highest note bent fully up (its period under a sample)") {
	nsc_library lib{};
	REQUIRE(nsc_load((std::string(NSC_COMPONENT_DIR) + "/strisy" + lib_ext()).c_str(), &lib) == 0);
	const nsc_desc& d = *lib.c->desc;
	std::vector<uint8_t> state(d.hot_bytes + 64), fast(d.stream_bytes + 64), large(d.bulk_bytes + 64);
	const auto aligned = [](std::vector<uint8_t>& m) { return static_cast<void*>(m.data() + (64 - reinterpret_cast<uintptr_t>(m.data()) % 64) % 64); };
	const nsc_config cfg = {SR, 0, NV};
	REQUIRE(lib.c->init(aligned(state), aligned(fast), aligned(large), &cfg) == 0);
	// every voice on note 127 bent fully up (MPE's 48 semitones), struck and pressed fully, for 1 s
	// (the board's own controls: an embedded component plays process_voices)
	std::vector<nsc_voice> vc(NV);
	for (nsc_voice& v : vc) v = {127.0f + 48.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 1, 1}; // (gate, and one note started)
	const nsc_globals g = {0.0f, 1.0f, {0.0f, 0.0f, 0.0f}};
	std::vector<float> buf(static_cast<size_t>(d.channels) * NSC_BLOCK);
	std::vector<float*> o(static_cast<size_t>(d.channels));
	for (int c = 0; c < d.channels; c++) o[static_cast<size_t>(c)] = &buf[static_cast<size_t>(c) * NSC_BLOCK];
	bool finite = true;
	for (int b = 0; b < SR / NSC_BLOCK; b++) {
		lib.c->process_voices(aligned(state), vc.data(), &g, o.data());
		for (nsc_voice& v : vc) v.pressure_rate = 0.0f; // (the strike, then held)
		for (float x : buf) finite = finite && std::isfinite(x);
	}
	CHECK(finite);
	nsc_unload(&lib);
}
