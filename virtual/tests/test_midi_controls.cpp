// A MIDI performance through the firmware's path (USB MIDI in on the virtual board: PExReceive ->
// MidiInMsgHandler -> the control thread -> synth_control's MIDI note input -> the synth thread's
// controls) and through awva's MIDI side (awva_controls: the decoder, the voices, mono of every PC
// component, in Rust): the board's mapping (awva/ump.h's decoder, voice_allocator.h) must give the
// same engine controls, bit for bit, every time the notes have settled after a moment (the strikes
// faded). The performances (midi/*.ump: MIDI 1.0 in UMP, one moment each 40 ms) and their controls
// (awva_controls at the board's 2 ms scan, 500 Hz, 10 voices: <build>/midi/<name>.ctl) are made
// by virtual/tests/CMakeLists.txt. The expressive one: MPE notes with their bend, pressure and
// timbre, the master channel's notes with the mod wheel and poly pressure, the instrument's bend, a
// new bend range, the pedal, the releases. The crowded one: more notes than voices, so released
// and held voices are taken by the allocator's rule.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "board.h"
#include "controls_file.h"
#include "doctest/doctest.h"

namespace {

constexpr int NV = 10, SETTLE_MS = 40, SETTLE_BLOCKS = 48000 * SETTLE_MS / 1000 / 32;

// a UMP file's packets (MIDI 1.0 in UMP: one word each), by frame
std::map<uint64_t, std::vector<uint32_t>> moments(const char* path) {
	std::map<uint64_t, std::vector<uint32_t>> m;
	std::ifstream f(path);
	std::string line;
	while (std::getline(f, line)) {
		line = line.substr(0, line.find('#'));
		std::istringstream s(line);
		uint64_t frame;
		std::string w;
		if (s >> frame >> w) m[frame].push_back(static_cast<uint32_t>(std::stoul(w, nullptr, 16)));
	}
	return m;
}

// USB-MIDI event packets (cable 0) of MIDI 1.0 in UMP words: code index = the status's high nibble
std::vector<uint8_t> packets(const std::vector<uint32_t>& words) {
	std::vector<uint8_t> p;
	for (uint32_t w : words) {
		const uint8_t status = static_cast<uint8_t>(w >> 16), d1 = static_cast<uint8_t>(w >> 8 & 0x7f), d2 = static_cast<uint8_t>(w & 0x7f);
		p.insert(p.end(), {static_cast<uint8_t>(status >> 4), status, d1, d2});
	}
	return p;
}

void compare(const char* name) {
	const auto perf = moments((std::string(STRISO_MIDI_DIR) + "/" + name + ".ump").c_str());
	const striso::controls::File want = striso::controls::read((std::string(STRISO_MIDI_CTL_DIR) + "/" + name + ".ctl").c_str());
	REQUIRE(!perf.empty());
	REQUIRE(want.blocks() > 0);

	vt::Board bd;
	REQUIRE(sv_select_voice(bd.b, 0) == 0); // strisy (the engine doesn't matter: the controls)
	bd.run_ms(SETTLE_MS);
	int moment = 0, compared = 0, sounding = 0;
	bool pedal = false; // a CC64 came (before it, the board's pedal input reads its own resting value)
	for (const auto& [frame, words] : perf) {
		CAPTURE(frame);
		REQUIRE(frame == static_cast<uint64_t>(moment + 1) * SETTLE_BLOCKS * 32); // (each moment 40 ms after the last)
		const std::vector<uint8_t> p = packets(words);
		REQUIRE(sv_midi_write(bd.b, p.data(), static_cast<int32_t>(p.size())) == static_cast<int32_t>(p.size()));
		bd.run_ms(SETTLE_MS);
		for (uint32_t w : words) pedal |= (w >> 16 & 0xf0) == 0xb0 && (w >> 8 & 0x7f) == 64;
		// awva's: the controls of the last block before the next moment (its MIDI at its block's start)
		const size_t b = static_cast<size_t>(moment + 2) * SETTLE_BLOCKS - 1;
		REQUIRE(b < want.blocks());
		const float* c = want.block(b);

		sv_state st{};
		st.size = sizeof st;
		REQUIRE(sv_get_state(bd.b, &st) >= 0);
		for (int v = 0; v < NV; v++) {
			const float mine[5] = {c[4 * v], c[4 * v + 1], c[4 * v + 2], 0.0f, c[4 * v + 3]};
			CAPTURE(moment);
			CAPTURE(v);
			CAPTURE(st.controls[v][0]);
			CAPTURE(mine[0]);
			CAPTURE(st.controls[v][1]);
			CAPTURE(mine[1]);
			CHECK(std::memcmp(st.controls[v], mine, sizeof mine) == 0);
			sounding += mine[1] > 0.0f;
			compared++;
		}
		if (pedal) CHECK(std::memcmp(&st.globals[7], &c[4 * NV], sizeof(float)) == 0); // (sustain)
		moment++;
	}
	CHECK(compared == NV * static_cast<int>(perf.size()));
	CHECK(sounding > 20); // (the notes did sound)
	MESSAGE(moment << " moments, " << compared << " voice controls compared, " << sounding << " of them sounding");
}

} // namespace

TEST_CASE("midi in: a MIDI performance through the firmware and through awva's MIDI side gives the same engine controls") { compare("expressive"); }

TEST_CASE("midi in: more notes than voices: the firmware and awva's MIDI side take the same voices") { compare("crowded"); }
