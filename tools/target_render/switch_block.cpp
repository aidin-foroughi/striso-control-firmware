// The board's voice-switch block on its CPU, as the synth thread runs it (synth_strisy.cpp): every
// engine an engine component (nsc/shim.h for the ones of VOICE=all) in the board's arenas
// (module_host.hpp), and for each engine the block the synth thread runs when it switches to it:
// its regions' share zeroed, its init() (and the board's floating-point mode), then its first
// process_voices(). The engine before it played a chord for a while, so the arenas hold its data.
// Compiled with the synth DSP's flags and counted on QEMU (-icount shift=0, SysTick /40), as
// profile.sh: instructions, not cycles (caches and wait states are not modelled).
// Usage (QEMU semihosting arguments): switch_block
// Prints a line per engine: "switch <engine> start <instr> process <instr> block <instr>"
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "nsc/shim.h"
#include "awva/engines/accordion.h"
#include "awva/engines/bowed.h"
#include "awva/engines/brass.h"
#include "awva/engines/clarinet.h"
#include "awva/engines/ep.h"
#include "awva/engines/modal.h"
#include "striso_dsp/engines/strisy.h"
#include "awva/engines/va.h"
#include "awva/engines/wind.h"
#include "defaults_accordion.h"
#include "defaults_bowed.h"
#include "defaults_brass.h"
#include "defaults_clarinet.h"
#include "defaults_ep.h"
#include "defaults_modal.h"
#include "defaults_strisy.h"
#include "defaults_va.h"
#include "defaults_wind.h"
#include "module_host.hpp"

#define SYST_CSR (*reinterpret_cast<volatile uint32_t*>(0xE000E010u))
#define SYST_RVR (*reinterpret_cast<volatile uint32_t*>(0xE000E014u))
#define SYST_CVR (*reinterpret_cast<volatile uint32_t*>(0xE000E018u))

namespace {

namespace E = awva::engines;
constexpr int NV = 10, SR = 48000;

// synth_strisy.cpp's SYNTH_ENGINES_ALL
const nsc_component* const engines[] = {nsc::Shim<E::strisy>::get(), nsc::Shim<E::va>::get(), nsc::Shim<E::modal>::get(),
    nsc::Shim<E::bowed>::get(), nsc::Shim<E::wind>::get(), nsc::Shim<E::ep>::get(), nsc::Shim<E::brass>::get(),
    nsc::Shim<E::accordion>::get(), nsc::Shim<E::clarinet>::get()};
constexpr int COUNT = sizeof engines / sizeof engines[0];

template <uint32_t N> struct alignas(64) Arena {
	std::byte bytes[N];
};
Arena<modules::kStateArena> hot;
Arena<modules::kFastArena> fast;
Arena<modules::kLargeArena> large;
awva::NoteControls vc[NV];
awva::InstrumentControls g;
float out[NSC_BLOCK];

void init(int k) {
	const nsc_component& c = *engines[k];
	std::memset(hot.bytes, 0, c.desc->hot_bytes);
	std::memset(fast.bytes, 0, c.desc->stream_bytes);
	std::memset(large.bytes, 0, c.desc->bulk_bytes);
	const nsc_config cfg = {SR, 500, NV};
	(void)c.init(hot.bytes, fast.bytes, large.bytes, &cfg);
	(void)c.mode(hot.bytes, NSC_MODE_KEEP_DENORMALS, 1);
}
void process(int k) {
	for (int v = 0; v < NV; v++) vc[v].gate = vc[v].pressure > 0.0f;
	float* const outs[1] = {out};
	engines[k]->process_voices(hot.bytes, reinterpret_cast<const nsc_voice*>(vc), reinterpret_cast<const nsc_globals*>(&g), outs);
}
// a chord of every voice, held
void chord() {
	for (int v = 0; v < NV; v++) {
		vc[v] = awva::note_at_rest;
		vc[v].pitch = 48.0f + 3.0f * static_cast<float>(v);
		vc[v].pressure = 0.6f;
		vc[v].pressure_rate = 0.5f;
	}
}
uint32_t ticks_since(uint32_t t0) { return (t0 - SYST_CVR) & 0xffffffu; }

} // namespace

int main(int /*argc*/, char** /*argv*/) {
	SYST_RVR = 0xffffffu;
	SYST_CVR = 0;
	SYST_CSR = 5; // enabled, CPU clock, no interrupt
	g = awva::instrument_at_rest;
	g.sustain = 3.0f / 16;
	for (int k = 0; k < COUNT; k++) {
		const int before = (k + COUNT - 1) % COUNT;
		chord();
		init(before);
		for (int b = 0; b < 200; b++) process(before); // its data in the arenas
		const uint32_t t0 = SYST_CVR;
		init(k);
		const uint32_t t_start = ticks_since(t0);
		const uint32_t t1 = SYST_CVR;
		process(k);
		const uint32_t t_process = ticks_since(t1);
		std::printf("switch %s start %lu process %lu block %lu\n", engines[k]->desc->id, static_cast<unsigned long>(t_start) * 40,
		    static_cast<unsigned long>(t_process) * 40, static_cast<unsigned long>(t_start + t_process) * 40);
	}
	return 0;
}
