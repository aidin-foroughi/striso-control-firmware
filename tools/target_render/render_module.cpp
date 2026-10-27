// Module renderer (the M1 gate of research/board_engine_modules.md): an engine *package* (.awvapkg)
// loaded on QEMU's mps2-an500 the way the board loads one, and played through the same scripted
// performance as render_target.cpp. No engine is compiled in here: the package is read through
// semihosting, checked by the firmware's own checks (awva's nsc/package.h: the package, the
// board's image section, the module header against the board's limits, the relocation list),
// streamed through the relocator 32 bytes at a time into a "slot" at a non-zero address, and its
// nsc_entry() called there. The engine then runs through its component (nsc.h): init(), set_preset()
// and process_voices() with the controls render_target.cpp gives the engine directly, so the
// samples, and the hash, must be render_target's bit for bit (tests/golden/target_renders.txt).
// Usage (QEMU semihosting arguments): render_module <out.f32> <preset> <voices> <package.awvapkg>
// Prints what render_target prints ("hash <FNV-1a 64> peak <p> nonfinite <n>"), after a line
// "module <id> <version> image <bytes> relocs <n> at 0x<slot>".
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "awva/controls.h" // (the host's controls: NoteControls, InstrumentControls; no engine)
#include "nsc/nsc.h"
#include "module_host.hpp"
#include "nsc/package.h"
#ifndef PERF_HEADER
#define PERF_HEADER "performance.h"
#endif
#include PERF_HEADER

namespace {

constexpr uint32_t SLOT_BYTES = 128 * 1024; // a bank-2 sector
// the board's image and the board's limits (src/synth/module_host.hpp: its arenas, the synth
// stack to spare) and voice count: what the board's installer would accept
constexpr nscpkg::Target BOARD = {"armv7em-fpv5-d16-softfp", "armv7em", "fpv5-d16", "softfp", modules::kStateArena,
    modules::kFastArena, modules::kLargeArena, modules::kStackSpare, 10};

alignas(32) uint8_t package[256 * 1024];
// the slot: somewhere that isn't 0, so a word the relocator missed points at the wrong code
alignas(32) uint8_t slot[SLOT_BYTES];
alignas(64) uint8_t state_region[modules::kStateArena], fast_region[modules::kFastArena], large_region[modules::kLargeArena];

int fail(const char* what, const char* why) {
	std::fprintf(stderr, "render_module: %s: %s\n", what, why);
	std::printf("module refused: %s: %s\n", what, why);
	return 1;
}

} // namespace

int main(int argc, char** argv) {
	if (argc < 5) {
		std::fprintf(stderr, "usage: render_module out.f32 preset voices package.awvapkg\n");
		return 2;
	}
	const int preset = std::atoi(argv[2]);
	const int nv = std::atoi(argv[3]);
	const double seconds = 17.5;

	// the package, as the console would deliver it
	FILE* pf = std::fopen(argv[4], "rb");
	if (!pf) return fail(argv[4], "cannot read");
	const size_t total = std::fread(package, 1, sizeof package, pf);
	std::fclose(pf);
	nscpkg::Reason why;
	if (!nscpkg::check_package(package, total, static_cast<uint32_t>(total), why)) return fail("package", why.text);
	nscpkg::Section sec;
	if (nscpkg::find_section(package, nscpkg::KIND_IMAGE, BOARD.tag, &sec) < 0) return fail("package", "no image for armv7em-fpv5-d16-softfp");
	const uint8_t* payload = package + sec.offset;
	if (nscpkg::crc32(0, payload, sec.size) != sec.crc) return fail("image section", "crc");
	nscpkg::ModuleHeader m;
	std::memcpy(&m, payload, sizeof m);
	if (!nscpkg::check_module(m, sec.size, BOARD, why)) return fail(m.id, why.text);
	const uint8_t* relocs = payload + sizeof m;
	const uint8_t* image = relocs + 4 * m.reloc_count;
	if (nscpkg::crc32(0, relocs, sec.size - sizeof m) != m.payload_crc) return fail(m.id, "crc");
	if (!nscpkg::check_relocs(relocs, m.reloc_count, m.image_size, why)) return fail(m.id, why.text);
	if (m.image_size > SLOT_BYTES) return fail(m.id, "image larger than a slot");

	// into the slot through the relocator, a flash word (32 bytes) at a time, as the board programs it
	const uint32_t base = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(slot));
	uint32_t next = 0;
	for (uint32_t at = 0; at < m.image_size; at += 32) {
		const uint32_t n = m.image_size - at < 32 ? m.image_size - at : 32;
		nscpkg::relocate(slot + at, image + at, at, n, relocs, m.reloc_count, next, base);
	}
	if (next != m.reloc_count) return fail(m.id, "relocations left over");
	std::printf("module %s %s image %lu relocs %lu stack %lu at 0x%08lx\n", m.id, m.version, static_cast<unsigned long>(m.image_size),
	    static_cast<unsigned long>(m.reloc_count), static_cast<unsigned long>(m.stack_bytes), static_cast<unsigned long>(base));

	const auto entry = reinterpret_cast<nsc_entry_fn>(base + m.entry_offset);
	const nsc_component* c = entry();
	const nsc_desc* d = c ? c->desc : nullptr;
	if (!d || d->magic != NSC_MAGIC || d->abi != NSC_ABI) return fail(m.id, "nsc_entry gave no component of this ABI");
	if (std::strcmp(d->id, m.id) != 0 || d->hot_bytes != m.hot_bytes || d->stream_bytes != m.stream_bytes || d->bulk_bytes != m.bulk_bytes ||
	    d->schema_hash != m.schema_hash || d->max_voices != m.max_voices || d->channels != m.channels)
		return fail(m.id, "the module header doesn't describe its component");
	if (d->hot_bytes > sizeof state_region || d->stream_bytes > sizeof fast_region || d->bulk_bytes > sizeof large_region)
		return fail(m.id, "regions larger than the renderer's");
	// as the board's synth runs a module: its rate, MIDI at its 2 ms scan (unused by process_voices), its voices
	const nsc_config cfg = {SAMPLERATE, 500, nv};
	if (c->init(state_region, fast_region, large_region, &cfg) != 0) return fail(m.id, "init refused");
	if (preset >= 0 && preset < d->num_presets) c->set_preset(state_region, preset);

	FILE* f = std::fopen(argv[1], "wb");
	if (!f) {
		std::fprintf(stderr, "cannot write %s\n", argv[1]);
		return 1;
	}
	static float out[64 * BLOCK];
	int k = 0;
	uint64_t hash = 1469598103934665603ull; // FNV-1a 64 of the float bits, as render_target.cpp
	float peak = 0.0f;
	long nonfinite = 0;
	const int nblocks = static_cast<int>(seconds * SAMPLERATE / BLOCK);
	Ctl v[NVOICES_MAX];
	float g[8];
	// the controls as render_target.cpp gives them to the engine
	static awva::NoteControls vc[NVOICES_MAX];
	static_assert(sizeof(nsc_voice) == sizeof(awva::NoteControls) && sizeof(nsc_globals) == sizeof(awva::InstrumentControls),
	    "nsc_voice is NoteControls, nsc_globals InstrumentControls");
	for (int i = 0; i < nv; i++) vc[i] = awva::note_at_rest;
	for (int b = 0; b < nblocks; b++) {
		block_controls(b, v, nv, g);
		for (int i = 0; i < nv; i++) {
			vc[i].pitch = v[i].note;
			vc[i].pressure = v[i].pres;
			vc[i].pressure_rate = v[i].pres_rate;
			vc[i].timbre = v[i].timbre;
			vc[i].gate = vc[i].pressure > 0.0f;
		}
		const nsc_globals gc = {g[7], g[0], {g[4], g[5], g[6]}};
		float buf[BLOCK], buf2[BLOCK];
		float* const outs[2] = {buf, buf2};
		c->process_voices(state_region, reinterpret_cast<const nsc_voice*>(vc), &gc, outs);
		for (int n = 0; n < BLOCK; n++) {
			const float x = buf[n];
			out[k * BLOCK + n] = x;
			uint32_t u;
			std::memcpy(&u, &x, 4);
			for (int i = 0; i < 4; i++) {
				hash ^= (u >> (8 * i)) & 0xffu;
				hash *= 1099511628211ull;
			}
			if (!std::isfinite(x)) nonfinite++;
			else peak = std::fabs(x) > peak ? std::fabs(x) : peak;
		}
		if (++k == 64 || b == nblocks - 1) {
			std::fwrite(out, sizeof(float), static_cast<size_t>(k) * BLOCK, f);
			k = 0;
		}
	}
	std::fclose(f);
	std::printf("hash %08lx%08lx peak %.3f nonfinite %ld\n", static_cast<unsigned long>(hash >> 32),
	    static_cast<unsigned long>(hash & 0xffffffffu), static_cast<double>(peak), nonfinite);
	return 0;
}
