// Engines loaded on the virtual board from engine packages installed into its slots (the one way
// a loaded engine reaches it: test_packages.h), next to the compiled-in ones: they are listed after
// them, and the accordion and the bowed loaded render as compiled in (in 24-bit PCM), through the
// board's synth thread (its voice controls, their gates), over every preset and the scripted
// performances, and the key streams (tools/harness/keys).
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
#include "awva_sdk/performance.h"
#include "key_player.h"
#include "nsc/load.h"
#include "nsc/nsc.h"
#include "striso_virtual.h"
#include "test_packages.h"

namespace {

namespace sdk = awva::sdk;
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

// a sample as a 24-bit PCM file or DAC gets it (as awva's FTZ contract case compares)
int32_t pcm24(float s) {
	const double c = std::clamp(static_cast<double>(s), -1.0, 1.0 - 1.0 / 8388608.0);
	return static_cast<int32_t>(std::lrint(c * 8388608.0));
}

void render_pair(Board& a, int ea, Board& x, int ex, sdk::Player& player, double seconds, const std::string& what) {
	a.to_block();
	x.to_block();
	sv_select_voice(a.b, ea);
	sv_select_voice(x.b, ex);
	std::vector<dsp::NoteControls> vc(NV, dsp::note_at_rest);
	dsp::InstrumentControls g = dsp::instrument_at_rest;
	const int blocks = static_cast<int>(seconds * SR / BLK);
	std::vector<float> oa(static_cast<size_t>(blocks) * BLK), ox(oa.size());
	for (int k = 0; k < blocks; k++) {
		player.block(k, vc.data(), g);
		for (int v = 0; v < NV; v++) {
			const float c[5] = {vc[v].pitch, vc[v].pressure, vc[v].pressure_rate, 0.0f, vc[v].timbre};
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
	// the same in 24-bit PCM, not bit for bit: a loaded component's process() runs under the FTZ
	// guard (nsc/no_denormals.h) and the compiled-in engine doesn't (the board, real or virtual,
	// keeps IEEE subnormals), so their tails differ below about 1e-35
	size_t differ = 0;
	for (size_t i = 0; i < oa.size(); i++) differ += pcm24(oa[i]) != pcm24(ox[i]) ? 1 : 0;
	CHECK(differ == 0);
	double e2 = 0;
	for (float s : oa) e2 += static_cast<double>(s) * s;
	CHECK(e2 > 0.0);
}

} // namespace

TEST_CASE("external engines: the engines installed in slots are listed after the compiled-in engines") {
	const test_packages::Store st{"accordion", "bowed"};
	Board none(nullptr), with(&st);
	const std::vector<int> a = entries_of(none.b, "accordion"), b = entries_of(with.b, "accordion");
	REQUIRE(!a.empty());
	REQUIRE(b.size() == 2 * a.size()); // compiled in, then loaded
	for (size_t i = 0; i < a.size(); i++) CHECK(b[i] == a[i]);
	sv_state s0{}, s1{};
	s0.size = s1.size = sizeof s0;
	sv_get_state(none.b, &s0);
	sv_get_state(with.b, &s1);
	CHECK(b[a.size()] >= s0.voices); // (the loaded ones after every compiled-in entry)
	CHECK(s1.voices > s0.voices);
	CHECK(console(with.b, "H").find("H ") != std::string::npos);
}

TEST_CASE("external engines: a module's parameter words (Stcw), installed then loaded at boot, are its compiled-in engine's") {
	const test_packages::Store st{"accordion"};
	Board b(&st); // (the store installed, the board booted again from it)
	const std::vector<int> e = entries_of(b.b, "accordion");
	REQUIRE(!e.empty());
	REQUIRE(e.size() % 2 == 0); // compiled in, then loaded
	const auto words = [&](int entry) {
		REQUIRE(sv_select_voice(b.b, entry) == 0);
		sv_advance_ms(b.b, 30);
		const std::string w = console(b.b, "w");
		return w.substr(w.find('\n') + 1); // (after "words 0 <voice> <count>")
	};
	const std::string builtin = words(e[0]), loaded = words(e[e.size() / 2]);
	CHECK(builtin.rfind("0 level Level|", 0) == 0);
	CHECK(builtin.find(" - |") == std::string::npos);
	CHECK(loaded == builtin);
}

TEST_CASE("external engines: accordion and bowed loaded render as compiled in, in 24-bit PCM, through the board") {
	const test_packages::Store st{"accordion", "bowed"};
	Board a(&st), x(&st);
	for (const char* id : {"accordion", "bowed"}) {
		const std::vector<int> e = entries_of(a.b, id);
		REQUIRE(!e.empty());
		REQUIRE(e.size() % 2 == 0);
		const size_t presets = e.size() / 2;
		for (size_t p = 0; p < presets; p++) {
			for (const char* perf : {"default", id}) {
				std::string err;
				auto pl = sdk::scripted_player(perf, NV, SR, &err);
				if (!pl) continue;
				render_pair(a, e[p], x, e[presets + p], *pl, 4.0, std::string(id) + " preset " + std::to_string(p) + " " + perf);
			}
		}
		const std::vector<std::string> streams = striso::keys::stream_files(STRISO_KEYS_DIR);
		REQUIRE(!streams.empty());
		for (const std::string& f : streams) {
			std::string err;
			auto pl = striso::keys::player(f.c_str(), NV, SR, &err);
			REQUIRE(pl != nullptr);
			render_pair(a, e[0], x, e[presets], *pl, 6.0, std::string(id) + " " + std::filesystem::path(f).filename().string());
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
		REQUIRE(acc.size() % 2 == 0);
		text = normalised(console(b.b, "e"));
		// the loaded accordion's entries are where Stcv lists them
		CHECK(text.find("e ok " + std::to_string(acc[acc.size() / 2]) + " " + std::to_string(acc.size() / 2) + " ") != std::string::npos);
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
	// note 127 at full velocity on every channel, bent fully up and pressed fully, for 1 s
	std::vector<nsc_event> ev;
	for (uint32_t ch = 0; ch < 16; ch++) {
		ev.push_back({0, -1, {0x40900000u | ch << 16 | 127u << 8, 0xffff0000u, 0, 0}});
		ev.push_back({0, -1, {0x40e00000u | ch << 16, 0xffffffffu, 0, 0}});
		ev.push_back({0, -1, {0x40d00000u | ch << 16, 0xffffffffu, 0, 0}});
	}
	std::vector<float> buf(static_cast<size_t>(d.channels) * NSC_BLOCK);
	std::vector<float*> o(static_cast<size_t>(d.channels));
	for (int c = 0; c < d.channels; c++) o[static_cast<size_t>(c)] = &buf[static_cast<size_t>(c) * NSC_BLOCK];
	bool finite = true;
	for (int b = 0; b < SR / NSC_BLOCK; b++) {
		lib.c->process(aligned(state), NSC_BLOCK, b == 0 ? ev.data() : nullptr, b == 0 ? static_cast<int32_t>(ev.size()) : 0, o.data());
		for (float x : buf) finite = finite && std::isfinite(x);
	}
	CHECK(finite);
	nsc_unload(&lib);
}
