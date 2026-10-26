// The strisy engine (strisy.h) as a awva::VoiceEngine: awva::engines::strisy.
#ifndef STRISO_DSP_ENGINES_STRISY_H_
#define STRISO_DSP_ENGINES_STRISY_H_

#include "../strisy.h"
#include "awva/adapter.h"

namespace awva {
namespace traits {
struct strisy {
	AWVA_ENGINE_FUNCTIONS(strisy)
	using FastMemory = NoMemory;
	using LargeMemory = NoMemory;
	static constexpr const char* name = "strisy";
	static constexpr const char* short_name = "strisy"; // at most 6 characters (narrow displays)
	static constexpr uint32_t led = 0x282828;            // its colour, 0xrrggbb (required, not 0)
	static constexpr const char* summary = "the original Striso synth (synth.dsp), hand-ported: wavetable noise oscillator, filters, motion body";
	// what changes its sound (awva's contract checks each declared input): not tilt x or the
	// acceleration's direction; the shake (acc_abs) and the rotation do
	static constexpr uint32_t inputs = in_pressure | in_velocity | in_tilt_y | in_shake | in_rotation | in_pedal;
	static constexpr Budget budget = {::strisy::MAX_VOICES, 12000, 2.0f};
};
} // namespace traits

namespace engines {
using strisy = Adapter<traits::strisy>;
} // namespace engines
} // namespace awva

#endif
