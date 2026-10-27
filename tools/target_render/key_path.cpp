// The key path's cost on the board's CPU: the instructions per block that give 10 held, moving
// keys their engine controls the way synth_control.cpp's update_synth_voice does (the floats
// straight to the voice, the sensitivities applied), and MIDI mode midi2's MIDI 2.0 out on top
// (ump_out.h, to a buffer for the USB queue). Compiled with the firmware's flags for
// synth_control.cpp and counted on QEMU (-icount shift=0, SysTick /40), as profile.sh. The keys
// play the default performance, quantised to the scanner's 14-bit codes.
// Usage (QEMU semihosting arguments): key_path [seconds]
// Prints "keys <instr/block> midi2 <instr/block> (<n> words)".
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#include "striso_dsp/ump_out.h" // (before performance.h: its BLOCK macro)
#include "performance.h"

#define SYST_CSR (*reinterpret_cast<volatile uint32_t*>(0xE000E010u))
#define SYST_RVR (*reinterpret_cast<volatile uint32_t*>(0xE000E014u))
#define SYST_CVR (*reinterpret_cast<volatile uint32_t*>(0xE000E018u))

namespace {

constexpr int KEYS = 68, NV = 10;

// synth_control's state as update_synth_voice reads it
struct Button {
	float note, pres, vpres, but_x, but_y;
	bool on;
};
Button buttons[KEYS];
float pres_sensitivity = 1.0f, velo_sensitivity = 1.0f, y_sensitivity = 1.0f, bend_sensitivity = 0.0f;
bool pitch_bend_x = false;

// synth_interface: pointers to the voices' controls
struct Interface {
	float* note[NV];
	float* pres[NV];
	float* vpres[NV];
	float* but_y[NV];
};
float vctl[NV][4];
Interface iface;
int voice_of[KEYS];

float clamp(float x, float lo, float hi) { return x > hi ? hi : (x < lo ? lo : x); }
#define pow3(x) ((x) * (x) * (x))

// the floats straight to the voice (synth_control.cpp's update_synth_voice)
__attribute__((noinline)) void update_keys(int but) {
	const int voice = voice_of[but];
	const Interface* si = &iface;
	if (voice < 0) return;
	float pb = 0.0f;
	if (pitch_bend_x) pb = bend_sensitivity * pow3(buttons[but].but_x);
	*(si->note[voice]) = buttons[but].note + pb;
	*(si->pres[voice]) = buttons[but].pres * pres_sensitivity;
	*(si->vpres[voice]) = buttons[but].vpres * velo_sensitivity;
	*(si->but_y[voice]) = clamp(buttons[but].but_y * y_sensitivity, -1.0f, 1.0f);
}

// MIDI mode midi2: the keys to the MIDI 2.0 out
struct UsbSink {
	uint32_t w[64];
	int n = 0;
	void ump(uint32_t w0, uint32_t w1) {
		w[n & 63] = w0;
		w[(n + 1) & 63] = w1;
		n += 2;
	}
};
striso::StandardOut<KEYS> ump_out;
UsbSink usb;
bool key_out[KEYS];

__attribute__((noinline)) void update_midi2(int but) {
	const Button& b = buttons[but];
	float pb = 0.0f;
	if (pitch_bend_x) pb = bend_sensitivity * pow3(b.but_x);
	ump_out.controls(but, {b.note + pb, b.pres, b.vpres, b.but_x, b.but_y});
	if (b.on != key_out[but]) {
		ump_out.set_on(but, b.on, b.vpres);
		key_out[but] = b.on;
	}
	ump_out.flush(usb);
}

// a value as the key thread has it: its 14-bit code / 8191 (int2float)
float code(float x) {
	const float c = x * 8191.0f;
	return static_cast<float>(static_cast<int>(c + (c >= 0 ? 0.5f : -0.5f))) / 0x1fff;
}

} // namespace

int main(int argc, char** argv) {
	const double seconds = argc > 1 ? std::atof(argv[1]) : 17.5;
	for (int v = 0; v < NV; v++) {
		iface.note[v] = &vctl[v][0];
		iface.pres[v] = &vctl[v][1];
		iface.vpres[v] = &vctl[v][2];
		iface.but_y[v] = &vctl[v][3];
	}
	// key 20 + v plays voice v
	for (int i = 0; i < KEYS; i++) voice_of[i] = i >= 20 && i < 20 + NV ? i - 20 : -1;
	SYST_RVR = 0xffffffu;
	SYST_CVR = 0;
	SYST_CSR = 5; // enabled, CPU clock, no interrupt
	const int nblocks = static_cast<int>(seconds * SAMPLERATE / BLOCK);
	uint64_t ticks[2] = {0, 0};
	Ctl c[NVOICES_MAX];
	float g[8];
	for (int b = 0; b < nblocks; b++) {
		block_controls(b, c, NV, g);
		for (int v = 0; v < NV; v++) {
			Button& k = buttons[20 + v];
			k.note = c[v].note;
			k.pres = code(c[v].pres);
			k.vpres = code(c[v].pres_rate);
			k.but_x = code(c[v].bend);
			k.but_y = code(c[v].timbre);
			k.on = k.pres > 0.0f;
		}
		const uint32_t t0 = SYST_CVR;
		for (int v = 0; v < NV; v++) update_keys(20 + v);
		ticks[0] += (t0 - SYST_CVR) & 0xffffffu;
		const uint32_t t1 = SYST_CVR;
		for (int v = 0; v < NV; v++) update_midi2(20 + v);
		ticks[1] += (t1 - SYST_CVR) & 0xffffffu;
	}
	std::printf("keys %.0f midi2 %.0f (%d words)\n", static_cast<double>(ticks[0]) * 40 / nblocks,
	    static_cast<double>(ticks[1]) * 40 / nblocks, usb.n);
	return 0;
}
