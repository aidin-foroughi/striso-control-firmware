// keys_ctl <stream.csv> <out.ctl>: a key stream (key_stream.h) as awva_render's controls file
// (--ctl; controls_file.h), so the host renders play the firmware's key streams through awva's
// renderer:
//   awva_render --engine <name> --nv 10 --ctl out.ctl
// The file is float32 blocks of 48 kHz, 32 frames: per voice (10) pitch, pressure, pressure rate,
// timbre, starts (the voice's notes started: +1 at each key press), then the instrument (sustain, acceleration in g, spin x y z) at rest. Every block holds
// each voice's last event up to it, the voices at rest before their first; the length is the
// stream's and 2 s more, as virtual_render's --rec.
#include <cstdio>
#include <vector>

#include "key_stream.h"

namespace {
constexpr int kVoices = 10, kRate = 48000, kBlock = 32;
}

int main(int argc, char** argv) {
	if (argc != 3) {
		std::fprintf(stderr, "usage: keys_ctl <stream.csv> <out.ctl>\n");
		return 2;
	}
	const std::vector<striso::keys::Event> ev = striso::keys::load(argv[1], kVoices);
	if (ev.empty()) {
		std::fprintf(stderr, "keys_ctl: no key events in %s\n", argv[1]);
		return 2;
	}
	float vc[kVoices][5];
	for (auto& v : vc) {
		v[0] = 69.0f; // (awva::note_at_rest)
		v[1] = v[2] = v[3] = v[4] = 0.0f;
	}
	const float rest[5] = {0.0f, 1.0f, 0.0f, 0.0f, 0.0f}; // (awva::instrument_at_rest)
	const int nblocks = static_cast<int>((ev.back().t + 2.0) * kRate / kBlock);
	std::vector<float> out;
	out.reserve(static_cast<size_t>(nblocks) * (kVoices * 5 + 5));
	size_t k = 0;
	for (int b = 0; b < nblocks; b++) {
		const double t = static_cast<double>(b) * kBlock / kRate;
		for (; k < ev.size() && ev[k].t <= t; k++) {
			float* c = vc[ev[k].voice];
			c[0] = ev[k].note;
			c[1] = ev[k].pres;
			c[2] = ev[k].pres_rate;
			c[3] = ev[k].timbre;
			if (ev[k].start) c[4] += 1.0f;
		}
		for (const auto& v : vc) out.insert(out.end(), v, v + 5);
		out.insert(out.end(), rest, rest + 5);
	}
	FILE* f = std::fopen(argv[2], "wb");
	bool ok = f != nullptr && std::fwrite(out.data(), sizeof(float), out.size(), f) == out.size();
	if (f != nullptr && std::fclose(f) != 0) ok = false;
	if (!ok) {
		std::fprintf(stderr, "keys_ctl: cannot write %s\n", argv[2]);
		return 2;
	}
	return 0;
}
