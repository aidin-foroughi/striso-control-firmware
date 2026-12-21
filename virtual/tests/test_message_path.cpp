// The firmware's message path: the key streams (tools/harness/keys) injected where the key
// scanner sends them (sv_inject_key: event_send, the control thread, synth_message, synth_control's
// voice allocation, pitch, sensitivities), rendered by the board's synth thread. The controls the
// engine got each block (the board's controls tap) are then replayed on the same engine here,
// straight, as the host renderers drive it (its component library, process_voices in the host's
// floating-point mode; on the board strisy is compiled in, an awva engine a module in a slot): its
// output must be the board's, bit for bit.
// So the DSP on the board's path is exactly the DSP the goldens check; what differs from the
// goldens' key-stream renders is only how controls come from keys (the renderers' stand-in for
// synth_control, key_stream.h, against synth_control itself), shown as a message.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "board.h"
#include "doctest/doctest.h"
#include "key_stream.h"
#include "nsc/load.h"

namespace {

constexpr int NV = 10, BLOCK = 32, SR = 48000;

using striso::keys::Row;

struct BoardRender {
	std::vector<float> engine;          // the board's engine output
	std::vector<float> controls, globals; // per block: 10 x 5, 8
	std::vector<uint32_t> starts;         // per block: 10 (each voice's notes started)
	int keys = 0;
};

int entry_of(vt::Board& bd, const std::string& engine) {
	for (const std::string& l : vt::lines(bd.cmd("v", 40))) {
		if (l.size() < 4) continue;
		const std::string name = l.substr(l.find(' ', 2) + 1);
		if (name.substr(0, name.find(':')) == engine) return std::atoi(l.c_str() + 2);
	}
	return -1;
}

BoardRender render_keys(const std::string& engine, const std::vector<Row>& rows, double seconds) {
	BoardRender out;
	vt::Board bd;
	const int entry = entry_of(bd, engine);
	REQUIRE(entry >= 0);
	REQUIRE(sv_test(bd.b, SV_TEST_OPEN_VOICE, entry) == 0); // (a clean start, also for the voice at power on)
	sv_state st{};
	st.size = sizeof st;
	sv_get_state(bd.b, &st);
	if (st.to_block > 0) sv_render_taps(bd.b, st.to_block, nullptr, nullptr, nullptr);
	const int nblocks = static_cast<int>(seconds * SR / BLOCK);
	out.engine.resize(static_cast<size_t>(nblocks) * BLOCK);
	const double t0 = rows.empty() ? 0 : rows.front().t;
	size_t k = 0;
	for (int b = 0; b < nblocks; b++) {
		const double t = static_cast<double>(b) * BLOCK / SR;
		for (; k < rows.size() && rows[k].t - t0 <= t; k++) {
			const Row& r = rows[k];
			sv_inject_key(bd.b, r.src, r.id, r.pres, r.velo, r.x, r.y);
			out.keys++;
		}
		REQUIRE(sv_render_taps(bd.b, BLOCK, nullptr, out.engine.data() + static_cast<size_t>(b) * BLOCK, nullptr) == BLOCK);
		sv_get_state(bd.b, &st);
		for (int v = 0; v < NV; v++) {
			for (int c = 0; c < 5; c++) out.controls.push_back(st.controls[v][c]);
			out.starts.push_back(static_cast<uint32_t>(sv_test(bd.b, SV_TEST_VOICE_STARTS, v)));
		}
		for (int i = 0; i < 8; i++) out.globals.push_back(st.globals[i]);
	}
	return out;
}

// the same engine, straight, on the board's controls (its first preset, as the board's entry): its
// component library (awva's components folder: strisy's and every awva engine's)
std::vector<float> replay(const std::string& engine, const BoardRender& br) {
#if defined(_WIN32)
	const std::string lib = std::string(NSC_COMPONENT_DIR) + "/" + engine + ".dll";
#elif defined(__APPLE__)
	const std::string lib = std::string(NSC_COMPONENT_DIR) + "/" + engine + ".dylib";
#else
	const std::string lib = std::string(NSC_COMPONENT_DIR) + "/" + engine + ".so";
#endif
	nsc_library l{};
	nsc_instance in{};
	REQUIRE(nsc_load(lib.c_str(), &l) == 0);
	REQUIRE(nsc_instance_new(l.c, &in) == 0);
	const nsc_config cfg = {SR, 0, NV};
	REQUIRE(l.c->init(in.state, in.stream, in.bulk, &cfg) == 0);
	REQUIRE(l.c->mode(in.state, NSC_MODE_KEEP_DENORMALS, 1) == 1); // (the host renderers' mode, and the board's)
	if (l.c->desc->num_presets > 0) l.c->set_preset(in.state, 0);
	const size_t nblocks = br.engine.size() / BLOCK;
	std::vector<float> out(br.engine.size());
	nsc_voice vc[NV] = {};
	for (size_t b = 0; b < nblocks; b++) {
		const float* c = &br.controls[b * NV * 5];
		for (int v = 0; v < NV; v++) {
			vc[v].pitch = c[5 * v];
			vc[v].pressure = c[5 * v + 1];
			vc[v].pressure_rate = c[5 * v + 2];
			vc[v].timbre = c[5 * v + 4];
			vc[v].gate = vc[v].pressure > 0.0f;
			vc[v].starts = br.starts[b * NV + static_cast<size_t>(v)];
		}
		const float* g = &br.globals[b * 8];
		const nsc_globals gc = {g[7], g[0], {g[4], g[5], g[6]}};
		float* const o[1] = {out.data() + b * BLOCK};
		l.c->process_voices(in.state, vc, &gc, o);
	}
	nsc_instance_free(&in);
	nsc_unload(&l);
	return out;
}

// how far the firmware's controls are from the renderers' stand-in for synth_control (key_stream.h)
std::string compare_harness(const std::string& rec, const BoardRender& br) {
	const std::vector<striso::keys::Event> ev = striso::keys::load(rec.c_str(), NV);
	const size_t nblocks = br.engine.size() / BLOCK;
	float vc[NV][5];
	for (auto& v : vc) {
		const float d[5] = {69, 0, 0, 0, 0};
		std::memcpy(v, d, sizeof d);
	}
	size_t k = 0, sounding = 0, both = 0;
	double dnote = 0, dpres = 0, npres = 0;
	for (size_t b = 0; b < nblocks; b++) {
		const double t = static_cast<double>(b) * BLOCK / SR;
		for (; k < ev.size() && ev[k].t <= t; k++) {
			const float c[5] = {ev[k].note, ev[k].pres, ev[k].pres_rate, ev[k].bend, ev[k].timbre};
			std::memcpy(vc[ev[k].voice], c, sizeof c);
		}
		// pressure and pitch of what sounds, voice order apart: sort both by note
		std::vector<std::pair<float, float>> h, f;
		for (int v = 0; v < NV; v++) {
			if (vc[v][1] > 0) h.push_back({vc[v][0], vc[v][1]});
			const float* c = &br.controls[(b * NV + static_cast<size_t>(v)) * 5];
			if (c[1] > 0) f.push_back({c[0], c[1]});
		}
		std::sort(h.begin(), h.end());
		std::sort(f.begin(), f.end());
		sounding += f.size();
		if (h.size() == f.size()) {
			both += f.size();
			for (size_t i = 0; i < f.size(); i++) {
				dnote = std::fmax(dnote, std::fabs(h[i].first - f[i].first));
				dpres += std::fabs(h[i].second - f[i].second);
				npres += h[i].second;
			}
		}
	}
	char s[256];
	std::snprintf(s, sizeof s, "against the renderers' replay: %zu of %zu sounding voice-blocks with the same voices, "
	                           "pitch up to %.3f semitones apart, pressure %.1f%% apart on average",
	    both, sounding, dnote, npres > 0 ? 100.0 * dpres / npres : 0.0);
	return s;
}

void check_engine(const std::string& engine, const std::string& rec) {
	const std::vector<Row> rows = striso::keys::read_rows(rec.c_str());
	REQUIRE(!rows.empty());
	const double seconds = std::fmin(rows.back().t - rows.front().t + 2.0, 20.0);
	const BoardRender br = render_keys(engine, rows, seconds);
	const std::vector<float> ref = replay(engine, br);
	size_t diff = 0;
	float peak = 0;
	for (size_t i = 0; i < ref.size(); i++) {
		if (std::memcmp(&ref[i], &br.engine[i], 4) != 0) diff++;
		peak = std::fmax(peak, std::fabs(br.engine[i]));
	}
	CAPTURE(engine);
	CAPTURE(rec);
	CHECK(diff == 0);
	CHECK(peak > 0.01f); // the keys sounded
	MESSAGE(engine << ": " << br.keys << " key messages, " << ref.size() << " samples bit-identical: " << (diff == 0)
	               << "; " << compare_harness(rec, br));
}

const std::string staccato = std::string(STRISO_KEYS_DIR) + "/staccato.csv";
const std::string legato = std::string(STRISO_KEYS_DIR) + "/legato.csv";

} // namespace

#define ENGINE_CASE(ns) \
	TEST_CASE("message path: key streams through the firmware, " #ns " is the straight engine bit for bit") { \
		for (const std::string& rec : {staccato, legato}) check_engine(#ns, rec); \
	}

ENGINE_CASE(strisy)
ENGINE_CASE(va)
ENGINE_CASE(modal)
ENGINE_CASE(bowed)
ENGINE_CASE(wind)
ENGINE_CASE(ep)
ENGINE_CASE(brass)
ENGINE_CASE(accordion)
ENGINE_CASE(clarinet)
ENGINE_CASE(reed)
ENGINE_CASE(sine)

namespace {
// every voice's notes started, as the engine got them last block
uint32_t notes_started(vt::Board& bd) {
	uint32_t n = 0;
	for (int v = 0; v < NV; v++) n += static_cast<uint32_t>(sv_test(bd.b, SV_TEST_VOICE_STARTS, v));
	return n;
}
} // namespace

TEST_CASE("message path: a release the full lane refused is sent later, the key's messages behind it dropped, as by the scanner") {
	vt::Board bd;
	bd.run_ms(50);
	const auto underruns = [&] {
		sv_state st{};
		st.size = sizeof st;
		sv_get_state(bd.b, &st);
		return st.underruns;
	};
	const uint32_t before = notes_started(bd);
	sv_inject_key(bd.b, 0, 30, 6000, 3000, 0, 0); // key 30 on
	bd.run_ms(20);
	REQUIRE(notes_started(bd) == before + 1);
	// key 40's messages until the lane refuses one; then key 30's release is refused and kept, and
	// retried first: it goes, and the press after it, refused, is dropped (key_scanner.hpp: a refused
	// note-off is retried before anything else of its key; nothing else is retried)
	const uint32_t u0 = underruns();
	for (int i = 0; i < 100 && underruns() == u0; i++) REQUIRE(sv_inject_key(bd.b, 0, 40, 6000, 3000, 0, 0) == 0);
	REQUIRE(underruns() == u0 + 1);
	REQUIRE(sv_inject_key(bd.b, 0, 30, 0, 0, 0, 0) == 0);
	REQUIRE(underruns() == u0 + 2); // (the release: refused)
	REQUIRE(sv_inject_key(bd.b, 0, 30, 6000, 3000, 0, 0) == 0);
	bd.run_ms(50);
	CHECK(notes_started(bd) == before + 2); // key 40's note only: key 30 was not struck again
	sv_state st{};
	st.size = sizeof st;
	sv_get_state(bd.b, &st);
	int sounding = 0;
	for (int v = 0; v < NV; v++) sounding += st.controls[v][1] > 0 ? 1 : 0; // (pressure)
	CHECK(sounding == 1); // key 40 alone: key 30's release went
}
