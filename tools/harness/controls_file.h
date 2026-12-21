// A controls file, awva's (awva_render --ctl, awva_controls --out): float32 per block of 32
// frames, 10 voices x (pitch, pressure, pressure rate, timbre, starts: the voice's notes started, a
// whole number), then the instrument's sustain, acceleration in g and spin x y z. keys_ctl writes the key streams as them, awva's
// performances.cmake the scripted performances, awva_controls a MIDI input's controls. The tests
// read them here and play them as awva_render plays them (awva-sdk input.rs Controls::apply, the
// rule's owner; a C++ copy until awva's C++ kit has the reader: its own plugins/tests need one too).
#ifndef STRISO_HARNESS_CONTROLS_FILE_H_
#define STRISO_HARNESS_CONTROLS_FILE_H_

#include <cstddef>
#include <cstdio>
#include <vector>

#include "awva/controls.h" // (the host's controls: NoteControls, InstrumentControls; no engine)

namespace striso::controls {

constexpr int kVoices = 10, kWidth = kVoices * 5 + 5;

struct File {
	std::vector<float> f;
	[[nodiscard]] size_t blocks() const { return f.size() / kWidth; }
	// block b's floats (b < blocks())
	[[nodiscard]] const float* block(size_t b) const { return &f[b * kWidth]; }
	// block b into the first voices of vc (at most 10) and g, as awva_render plays a controls file:
	// a released voice's pressure rate never positive, the gate while pressed; past the end the
	// controls hold
	void apply(size_t b, awva::NoteControls* vc, int nv, awva::InstrumentControls& g) const {
		if (b >= blocks()) return;
		const float* c = block(b);
		for (int v = 0; v < nv && v < kVoices; v++) {
			const float* x = c + 5 * v;
			vc[v].pitch = x[0];
			vc[v].pressure = x[1];
			vc[v].pressure_rate = x[1] > 0.0f || x[2] < 0.0f ? x[2] : 0.0f;
			vc[v].timbre = x[3];
			vc[v].gate = x[1] > 0.0f;
			vc[v].starts = static_cast<uint32_t>(x[4]);
		}
		const float* gg = c + 5 * kVoices;
		g.sustain = gg[0];
		g.motion.accel_g = gg[1];
		for (int i = 0; i < 3; i++) g.motion.spin[i] = gg[2 + i];
	}
};

// the file; empty when it can't be read or isn't whole blocks
[[nodiscard]] inline File read(const char* path) {
	File r;
	FILE* fp = std::fopen(path, "rb");
	if (!fp) return r;
	float buf[kWidth];
	while (std::fread(buf, sizeof buf, 1, fp) == 1) r.f.insert(r.f.end(), buf, buf + kWidth);
	const bool whole = std::fgetc(fp) == EOF;
	std::fclose(fp);
	if (!whole) r.f.clear();
	return r;
}

} // namespace striso::controls

#endif
