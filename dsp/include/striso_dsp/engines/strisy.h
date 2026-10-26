// The strisy engine (strisy.h) as a awva::VoiceEngine: awva::engines::strisy.
#ifndef STRISO_DSP_ENGINES_STRISY_H_
#define STRISO_DSP_ENGINES_STRISY_H_

#include "../strisy.h"
#include "awva/adapter.h"

namespace awva {
namespace traits {
struct strisy {
	AWVA_ENGINE_FUNCTIONS(strisy)
	using StreamMemory = NoMemory;
	using BulkMemory = NoMemory;
	static constexpr const char* name = "strisy";
	static constexpr const char* short_name = "strisy"; // at most 6 characters (narrow displays)
	static constexpr uint32_t led = 0x282828;           // its colour, 0xrrggbb (required, not 0)
	static constexpr const char* summary = "the original Striso synth (synth.dsp), hand-ported: wavetable noise oscillator, filters, motion body";
	// what changes its sound (awva's contract checks each declared input): not the acceleration's
	// direction; the shake (acc_abs) and the rotation do
	static constexpr uint32_t inputs = in_pressure | in_pressure_rate | in_timbre | in_accel | in_spin | in_sustain;
	static constexpr int max_voices = ::strisy::MAX_VOICES;
	static constexpr float tail_seconds = 2.0f;
	static constexpr Cost cost = {37.5f}; // (12000 a block)
	// below 32 kHz it goes non-finite: on high notes from 16 kHz down, and under random notes, bends
	// and pressure on 16 channels from 30 kHz down (stable from 32 kHz, peak 15). 44.1 kHz, the
	// lowest a plugin host commonly runs, keeps a margin; the component refuses lower rates (the
	// board runs at 48 kHz)
	static constexpr int min_rate = 44100;
	// the soak's chaos phase (extreme parameter combinations) peaks at 74.2; held, 12.6
	static constexpr Conformance conformance = {.fuzz_peak = 80.0f, .fuzz_peak_why = "extreme parameter combinations, chaos phase; held 12.6"};
};
} // namespace traits

namespace engines {
using strisy = Adapter<traits::strisy>;
} // namespace engines
} // namespace awva

#endif
