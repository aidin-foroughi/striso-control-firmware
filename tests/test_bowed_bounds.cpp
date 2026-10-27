// The bowed engine's index bounds (BOWED_ASSERT in voice_bowed.h: the note-on seeds and the delay
// line taps) under the brutal fuzz of tools/harness/out/bowed_fuzz.cpp and the key streams
// (tools/harness/keys):
// random controls for all 10 voices (notes -50..200, NaN/Inf now and then, pres -1..3, vpres
// +-1e6, tilt +-10), chords of the lowest notes started in one block, out-of-range presets and
// direct parameter writes (in range, out of range, NaN). Checks: no bound violated, finite output,
// |out| <= 8.5.
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "doctest/doctest.h"

namespace {
long g_bound_failures = 0;
}
#define BOWED_ASSERT(c) \
	do { \
		if (!(c)) g_bound_failures++; \
	} while (0)
#include "awva/engines/bowed.h"
#include "key_stream.h"

namespace {

constexpr int kSampleRate = 48000, kVoices = 10, kBlock = 32;

uint32_t rs;
float rnd() {
	rs = rs * 1664525u + 1013904223u;
	return static_cast<float>(rs >> 8) * (1.0f / 16777216.0f);
}
float wild(float lo, float hi) {
	const float r = rnd();
	if (r < 0.01f) return NAN;
	if (r < 0.02f) return INFINITY;
	if (r < 0.03f) return -INFINITY;
	if (r < 0.05f) return (rnd() - 0.5f) * 2e6f;
	return lo + rnd() * (hi - lo);
}

struct Result {
	long bad = 0, big = 0;
	float peak = 0;
};

void collect(Result& res, const float* buf) {
	for (int n = 0; n < kBlock; n++) {
		if (!std::isfinite(buf[n])) res.bad++;
		else {
			res.peak = std::fmax(res.peak, std::fabs(buf[n]));
			if (std::fabs(buf[n]) > 8.5f) res.big++;
		}
	}
}

// the engine with its memory (the contract's init), then its native API: this is a white-box test
bowed::Engine& start() {
	static awva::engines::bowed a;
	static awva::Memory<awva::engines::bowed> mem;
	a.init(mem.stream, mem.bulk, kSampleRate, kVoices);
	return a.e;
}

Result fuzz(double secs, uint32_t seed) {
	bowed::Engine& e = start();
	rs = seed;
	Result res;
	const long nb = static_cast<long>(secs * kSampleRate / kBlock);
	for (long b = 0; b < nb; b++) {
		const int mode = static_cast<int>((b / 400) % 6); // phases of different nastiness
		for (int v = 0; v < kVoices; v++) {
			awva::NoteControls& c = e.vc[v];
			const float r = rnd();
			if (mode == 0) { // normal-ish playing with random note-ons/offs
				if (r < 0.05f) c.pressure = c.pressure > 0 ? 0.0f : rnd() * 1.5f;
				c.pitch = (r < 0.02f) ? 20 + rnd() * 95 : c.pitch;
				c.pressure_rate = (rnd() - 0.5f) * 3;
				(void)(rnd() * 2 - 1); // (the draw an x tilt took: the same phrase as before)
				c.timbre = rnd() * 2 - 1;
			} else if (mode == 1) { // everything wild every block
				c.pitch = wild(-50, 200);
				c.pressure = wild(-1, 3);
				c.pressure_rate = wild(-10, 10);
				(void)(wild(-10, 10)); // (the draw an x tilt took: the same phrase as before)
				c.timbre = wild(-10, 10);
			} else if (mode == 2) { // 10-voice chords of the lowest notes started in one block
				const bool on = (b % 20) < 3;
				c.pitch = rnd() * 20;
				c.pressure = on ? 0.3f + rnd() * 1.7f : 0.0f;
				c.pressure_rate = on ? 5.0f : -5.0f;
				c.timbre = rnd() * 2 - 1;
			} else if (mode == 3) { // extreme bends far below and above the range
				c.pressure = 0.8f;
				c.pitch = 60 + 8 * 0.5f * 1000.0f * std::sin(0.01f * static_cast<float>(b) + static_cast<float>(v)) * ((rnd() < 0.5f) ? 1 : 0.01f);
				c.pressure_rate = wild(-2, 2);
				(void)(wild(-1, 1)); // (the draw an x tilt took: the same phrase as before)
				c.timbre = wild(-1, 1);
			} else if (mode == 4) { // re-trigger every block (voice stealing / re-press)
				c.pressure = (b + v) % 2 ? 0.0f : 1.0f;
				c.pitch = 10 + rnd() * 110;
				c.pressure_rate = (b + v) % 2 ? -1.0f : 1.0f;
			} else { // pres > 0 with notes jumping every block
				c.pressure = 0.2f + rnd();
				c.pitch = rnd() * 127;
				c.pressure_rate = rnd() * 2;
			}
		}
		awva::InstrumentControls& g = e.g;
		if (rnd() < 0.05f) {
			g.motion.accel_g = wild(0, 5);
			g.motion.spin[0] = wild(-1, 1);
			g.motion.spin[1] = wild(-1, 1);
			g.motion.spin[2] = wild(-1, 1);
			g.sustain = wild(0, 1);
		}
		if (rnd() < 0.05f) bowed::set_preset(e, static_cast<int>(rnd() * 12) - 1);
		using EP = awva::EngineParams<bowed::Engine>;
		for (int k = 0; k < 2; k++) {
			const int i = static_cast<int>(rnd() * EP::count) % EP::count;
			const awva::ParamDesc* d = EP::desc(i);
			const float x = rnd() < 0.9f ? d->min + rnd() * (d->max - d->min) : wild(-1e3f, 1e3f);
			*EP::ptr(e, i) = x;
			EP::changed(e, i);
		}
		float buf[kBlock];
		bowed::process(e, buf);
		collect(res, buf);
	}
	return res;
}

Result replay(const std::string& csv, int preset) {
	bowed::Engine& e = start();
	bowed::set_preset(e, preset);
	const std::vector<striso::keys::Event> ev = striso::keys::load(csv.c_str(), kVoices);
	Result res;
	if (ev.empty()) {
		res.bad = -1;
		return res;
	}
	const long nb = static_cast<long>((ev.back().t + 2.0) * kSampleRate / kBlock);
	size_t k = 0;
	for (long b = 0; b < nb; b++) {
		const double t = static_cast<double>(b) * kBlock / kSampleRate;
		for (; k < ev.size() && ev[k].t <= t; k++) {
			awva::NoteControls& c = e.vc[ev[k].voice];
			c.pitch = ev[k].note;
			c.pressure = ev[k].pres;
			c.pressure_rate = ev[k].pres_rate;
			c.timbre = ev[k].timbre;
			c.gate = ev[k].pres > 0.0f;
		}
		float buf[kBlock];
		bowed::process(e, buf);
		collect(res, buf);
	}
	return res;
}

} // namespace

TEST_CASE("bowed: seed and delay bounds hold under the brutal fuzz") {
	for (uint32_t seed : {1u, 2u, 3u}) {
		g_bound_failures = 0;
		const Result r = fuzz(20.0, seed);
		CAPTURE(seed);
		CHECK(g_bound_failures == 0);
		CHECK(r.bad == 0);
		CHECK(r.big == 0);
		MESSAGE("bowed fuzz seed " << seed << ": peak " << r.peak);
	}
}

TEST_CASE("bowed: seed and delay bounds hold on the key streams") {
	const std::vector<std::string> streams = striso::keys::stream_files(STRISO_KEYS_DIR);
	REQUIRE(!streams.empty());
	for (const std::string& csv : streams) {
		for (int preset : {0, 2, 3, 4, 8}) {
			g_bound_failures = 0;
			const Result r = replay(csv, preset);
			CAPTURE(csv);
			CAPTURE(preset);
			CHECK(r.bad == 0);
			CHECK(g_bound_failures == 0);
			CHECK(r.big == 0);
		}
	}
}
