// Renders a performance through the virtual board, as tools/harness/render_strisy.cpp renders it
// straight on an engine, and checks the hash against the golden one (tests/golden/renders.txt).
//
// Usage: virtual_render --voice <engine> [--preset N] [--perf default] [--rec stream.csv]
//                       [--fx | --usb] [--expect HASH] [--switch-from <engine>[:<preset>]]
//                       [--store <file>] [--out file.f32]
// The board boots (--store: on a copy of that engine-module store, virtual_store: the engines
// installed in its slots are in the voice list after strisy, as on the board), the motion thread hands the globals over, and at a block boundary the voice
// entry of the engine and preset is opened (SV_TEST_OPEN_VOICE, synth_open_voice: engine_init and
// set_preset at the next block, also for the voice that plays at power on). Then every block: the performance's
// controls go where synth_control writes them (synth_interface), one block renders, and the
// engine's output (before the effects; with --fx the effects' stereo output, the effects
// re-initialised first, as the renderer starts them) is kept. --switch-from first plays the
// default performance 2 s on that engine (at its preset, else its first entry), so the engine under
// test starts on a board that ran another voice. Prints "hash <hex>"; with --expect, exits 1 unless it matches.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <random>
#include <string>
#include <vector>

#include "harness_util.h"
#include "key_stream.h"
#include "perfs.h"
#include "store_arch.h"
#include "striso_virtual.h"

namespace {

constexpr int NV = 10, BLOCK = 32, SR = 48000;

std::string console(sv_board* b, const std::string& cmd, int ms) {
	std::string out;
	uint8_t buf[8192];
	while (sv_console_read(b, buf, sizeof buf) > 0) {
	}
	const std::string bytes = "Stc" + cmd;
	sv_console_write(b, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size()));
	sv_advance_ms(b, ms);
	int32_t n;
	while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
	return out;
}

// the voice entry of an engine's preset, from the board's voice list (Stcv)
int entry_of(sv_board* b, const std::string& engine, int preset) {
	const std::string list = console(b, "v", 40);
	int k = 0;
	size_t p = 0;
	while (p < list.size()) {
		size_t e = list.find("\r\n", p);
		if (e == std::string::npos) e = list.size();
		const std::string line = list.substr(p, e - p);
		p = e + 2;
		if (line.size() < 4) continue;
		const int n = std::atoi(line.c_str() + 2);
		const std::string name = line.substr(line.find(' ', 2) + 1);
		if (name.substr(0, name.find(':')) != engine) continue;
		if (preset < 0 || k == preset) return n;
		k++;
	}
	return -1;
}

} // namespace

int main(int argc, char** argv) {
	std::string voice, perf = "default", rec, expect, out_path;
	std::string store, switch_from;
	int preset = -1;
	bool fx = false, usb = false;
	for (int a = 1; a < argc; a++) {
		const std::string s = argv[a];
		auto next = [&]() -> std::string { return a + 1 < argc ? argv[++a] : ""; };
		if (s == "--voice") voice = next();
		else if (s == "--preset") preset = std::atoi(next().c_str());
		else if (s == "--perf") perf = next();
		else if (s == "--rec") {
			perf = "rec";
			rec = next();
		} else if (s == "--fx") fx = true;
		else if (s == "--usb") usb = true; // the USB audio tap: the board's output samples, the volume applied
		else if (s == "--expect") expect = next();
		else if (s == "--switch-from") switch_from = next();
		else if (s == "--store") store = next();
		else if (s == "--out") out_path = next();
		else {
			std::fprintf(stderr, "unknown option %s\n", s.c_str());
			return 2;
		}
	}
	std::vector<striso::keys::Event> events;
	double seconds = 17.5;
	if (perf == "rec") {
		events = striso::keys::load(rec.c_str(), NV);
		if (events.empty()) {
			std::fprintf(stderr, "no key events in %s\n", rec.c_str());
			return 2;
		}
		seconds = events.back().t + 2.0;
	} else if (perf != "default") {
		std::fprintf(stderr, "unknown performance %s\n", perf.c_str());
		return 2;
	}

	// a copy of the store (the board may write it; the tests share the original)
	std::string copy;
	sv_options o{};
	o.size = sizeof o;
	if (!store.empty()) {
		std::error_code ec;
		// (a universal build's store of this slice, when there is one)
		if (const std::string a = store_for_arch(store); a != store && std::filesystem::exists(a, ec)) store = a;
		copy = (std::filesystem::temp_directory_path(ec) / ("virtual_render_" + std::to_string(std::random_device{}()) + "_" +
		                                                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
		                                                   std::filesystem::path(store).filename().string()))
		           .string();
		if (!std::filesystem::copy_file(store, copy, std::filesystem::copy_options::overwrite_existing, ec)) {
			std::fprintf(stderr, "cannot copy %s: %s\n", store.c_str(), ec.message().c_str());
			return 2;
		}
		o.module_store = copy.c_str();
	}
	struct Remove {
		const std::string& f;
		~Remove() {
			std::error_code ec;
			if (!f.empty()) std::filesystem::remove(f, ec);
		}
	} remove_copy{copy};
	sv_board* b = sv_create(store.empty() ? nullptr : &o);
	if (!b) {
		std::fprintf(stderr, "sv_create: %s\n", sv_last_error());
		return 2;
	}
	const int entry = entry_of(b, voice, preset);
	if (entry < 0) {
		std::fprintf(stderr, "the board has no voice %s preset %d\n", voice.c_str(), preset);
		sv_destroy(b);
		return 2;
	}
	sv_test(b, SV_TEST_MOTION_OFF, 0);
	float vc[NV * 6] = {}, g[8]; // (per voice: note, pres, vpres, but_x, but_y, starts; at rest)
	for (int v = 0; v < NV; v++) vc[6 * v] = 69.0f;
	const auto send = [&]() {
		for (int v = 0; v < NV; v++) sv_set_engine_controls(b, v, vc + 6 * v);
		sv_set_engine_controls(b, -1, g);
	};
	if (!switch_from.empty()) {
		const size_t colon = switch_from.find(':');
		const int from = entry_of(b, switch_from.substr(0, colon), colon == std::string::npos ? -1 : std::atoi(switch_from.c_str() + colon + 1));
		if (from < 0) {
			std::fprintf(stderr, "the board has no voice %s\n", switch_from.c_str());
			sv_destroy(b);
			return 2;
		}
		sv_select_voice(b, from);
		for (int blk = 0; blk < 2 * SR / BLOCK; blk++) {
			perf_default(blk, NV, vc, g);
			send();
			sv_render_taps(b, BLOCK, nullptr, nullptr, nullptr);
		}
	}
	// to a block boundary: the next render's first frame is a block interrupt
	sv_state st{};
	st.size = sizeof st;
	sv_get_state(b, &st);
	if (st.to_block > 0) sv_render_taps(b, st.to_block, nullptr, nullptr, nullptr);
	sv_test(b, SV_TEST_OPEN_VOICE, entry); // (from a clean start, also when it already plays: the one at power on)
	if (fx) sv_test(b, SV_TEST_FX_INIT, 0);

	const int nblocks = static_cast<int>(seconds * SR / BLOCK);
	const int ch = fx || usb ? 2 : 1;
	std::vector<float> out(static_cast<size_t>(nblocks) * BLOCK * ch);
	size_t k = 0;
	for (int blk = 0; blk < nblocks; blk++) {
		if (perf == "rec") {
			// as the host renders (keys_ctl.cpp): the last event of each voice up to this block, the voices
			// and the instrument at rest at the start
			if (blk == 0) {
				for (int v = 0; v < NV; v++) {
					const float d[6] = {69.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
					std::memcpy(vc + 6 * v, d, sizeof d);
				}
				const float dg[8] = {1.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f}; // (the SDK's: no pedal)
				std::memcpy(g, dg, sizeof dg);
			}
			const double t = static_cast<double>(blk) * BLOCK / SR;
			for (; k < events.size() && events[k].t <= t; k++) {
				const striso::keys::Event& x = events[k];
				float* c = vc + 6 * x.voice;
				const float e[5] = {x.note, x.pres, x.pres_rate, x.bend, x.timbre};
				std::memcpy(c, e, sizeof e);
				if (x.start) c[5] += 1.0f; // (a key's press: a new note, as keys_ctl.cpp)
			}
		} else {
			perf_default(blk, NV, vc, g);
		}
		send();
		float* dst = out.data() + static_cast<size_t>(blk) * BLOCK * ch;
		if (sv_render_taps(b, BLOCK, usb ? dst : nullptr, fx || usb ? nullptr : dst, fx && !usb ? dst : nullptr) != BLOCK) {
			std::fprintf(stderr, "render failed at block %d\n", blk);
			sv_destroy(b);
			return 2;
		}
	}
	sv_destroy(b);

	size_t bad = 0;
	float peak = 0;
	for (float x : out) {
		if (!std::isfinite(x)) bad++;
		else peak = std::fmax(peak, std::fabs(x));
	}
	if (!out_path.empty()) {
		if (FILE* f = std::fopen(out_path.c_str(), "wb")) {
			std::fwrite(out.data(), sizeof(float), out.size(), f);
			std::fclose(f);
		}
	}
	const uint64_t h = harness::hash_samples(out);
	char hx[17];
	std::snprintf(hx, sizeof hx, "%016llx", static_cast<unsigned long long>(h));
	std::fprintf(stderr, "voice %s preset %d (entry %d), %s, %.1f s, peak %.3f%s\n", voice.c_str(), preset, entry,
	    perf.c_str(), seconds, peak, bad ? ", NON-FINITE" : "");
	std::printf("hash %s\n", hx);
	if (!expect.empty() && expect != hx) {
		std::fprintf(stderr, "hash %s, expected %s\n", hx, expect.c_str());
		return 1;
	}
	return bad ? 1 : 0;
}
