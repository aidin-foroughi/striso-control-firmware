// A rendered performance's voice into its NoteControls for one block, as awva's scripted
// performances play it (awva tools/harness/performances.cmake, the rule's owner): a voice whose
// pressure rises from 0 starts a new note (starts + 1), the gate while pressed. This is awva's rule,
// not the board's: the board counts a start when a press is given a voice, a steal too
// (synth_control.cpp count_start). The target renders test the engines bit for bit against the
// PC's renders, not the board's control path.
#pragma once

#include "awva/controls.h"

inline void perf_voice(awva::NoteControls& c, float note, float pres, float pres_rate, float timbre) {
	c.pitch = note;
	c.pressure = pres;
	c.pressure_rate = pres_rate;
	c.timbre = timbre;
	if (c.pressure > 0.0f && !c.gate) c.starts++;
	c.gate = c.pressure > 0.0f;
}
