// Module renderer (the module gate: doc/engines.md, Engine modules): an engine package
// (.awvapkg) installed and played on QEMU's mps2-an500 by the board's own code, and played through
// the same scripted performance as render_target.cpp. No engine is compiled in here:
//   - the install: the firmware's installer (src/synth/module_store.cpp Installer) takes the package
//     in the console's 256-byte pieces, checks it against the board's target (its image section,
//     its module header against the board's limits, module_host.hpp), erases a slot and programs the
//     image through the relocator a 32-byte flash word at a time, reads it back, writes the record
//     and the header last. The slots are the board's, three of 43,680 bytes in each of five 128 KB
//     "sectors" in RAM with the flash's discipline (erased bytes 0xff, a word programmed once), at
//     addresses that aren't 0; the slot's two neighbours hold bytes before the install, and its
//     erase (one sector erase, the neighbours staged in the bulk arena as the board does) must
//     keep them;
//   - the boot: the firmware's loader (src/synth/module_loader.cpp load_all) inspects every slot
//     (module_store.cpp inspect: the header, the record, the image's crc as stored) and opens the
//     image in place, at its slot's address, as the board does (src/synth/module_image.cpp);
//   - the play: the engine through its component (nsc.h) as the synth thread plays it
//     (synth_strisy.cpp): its regions' share of the board's arenas zeroed, init() at 500 Hz MIDI,
//     the board's floating-point mode, set_preset(), process_voices() with the controls
//     render_target.cpp gives the engine directly. So the samples, and the hash, must be
//     render_target's bit for bit (tests/golden/target_renders.txt).
// Usage (QEMU semihosting arguments): render_module <out.f32> <preset> <voices> <package.awvapkg>
// Prints what render_target prints ("hash <FNV-1a 64> peak <p> nonfinite <n>"), after a line
// "module <id> <version> slot <k> at 0x<address> image <bytes> stack <bytes>" and "neighbours kept 2
// erases 1", then "dsp_ticks <n> per_block <x>": SysTick on the CPU clock (mps2: 25 MHz, a tick per
// 40 ns) over process_voices(), which with QEMU's -icount shift=0 (1 ns an instruction) counts the
// instructions the module's call executes, /40 (profile.sh --modules; without -icount it means
// nothing).
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "awva/controls.h" // (the host's controls: NoteControls, InstrumentControls; no engine)
#include "perf_voice.h"
#include "module_fault.hpp"
#include "module_host.hpp"
#include "module_loader.hpp"
#include "nsc/nsc.h"
#ifndef PERF_HEADER
#define PERF_HEADER "performance.h"
#endif
#include PERF_HEADER

#define SYST_CSR (*reinterpret_cast<volatile uint32_t*>(0xE000E010u))
#define SYST_RVR (*reinterpret_cast<volatile uint32_t*>(0xE000E014u))
#define SYST_CVR (*reinterpret_cast<volatile uint32_t*>(0xE000E018u))

namespace {

constexpr uint32_t SLOT_BYTES = modules::kSlotBytes;
constexpr uint32_t SECTOR_BYTES = 128 * 1024; // a bank-2 sector
constexpr int SECTORS = modules::kSlots / modules::kSlotsPerSector;

// the slots: RAM with the flash's discipline and the board's geometry (three slots to a sector)
alignas(32) uint8_t flash[SECTORS][SECTOR_BYTES];

class RamFlash final : public modules::Storage {
public:
	uint32_t slot_bytes() const override { return SLOT_BYTES; }
	uint32_t base(int slot) const override {
		return modules::valid_slot(slot) ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(at(slot))) : 0;
	}
	int slots_per_sector() const override { return modules::kSlotsPerSector; }
	int erases = 0;
	static uint8_t* at(int slot) {
		return flash[slot / modules::kSlotsPerSector] + static_cast<uint32_t>(slot % modules::kSlotsPerSector) * SLOT_BYTES;
	}

private:
	bool do_erase_sector(int s) override {
		std::memset(flash[s], 0xff, SECTOR_BYTES);
		erases++;
		return true;
	}
	bool do_program(int slot, uint32_t offset, const uint8_t* word) override {
		for (uint32_t i = 0; i < modules::kWord; i++)
			if (at(slot)[offset + i] != 0xff) return false; // (a word is programmed once)
		std::memcpy(at(slot) + offset, word, modules::kWord);
		return true;
	}
	bool do_read(int slot, uint32_t offset, void* out, uint32_t n) override {
		std::memcpy(out, at(slot) + offset, n);
		return true;
	}
};
RamFlash store;

// the board's target (module_image.cpp): its image, its limits, its voices
constexpr nscpkg::Target BOARD = {modules::kBoardTag, "armv7em", "fpv5-d16", "softfp", modules::kStateArena, modules::kFastArena,
    modules::kLargeArena, modules::kStackSpare, 10, modules::kSlotImage};

alignas(32) uint8_t package[256 * 1024];
// the board's arenas (synth_strisy.cpp)
alignas(64) uint8_t hot[modules::kStateArena], fast[modules::kFastArena], large[modules::kLargeArena];

int fail(const char* what, const char* why) {
	std::fprintf(stderr, "render_module: %s: %s\n", what, why);
	std::printf("module refused: %s: %s\n", what, why);
	return 1;
}

} // namespace

namespace modules {
Storage& storage() { return store; }
const nscpkg::Target& target() { return BOARD; }
// the board's guard (synth_strisy.cpp): the bulk arena takes the image and stages the neighbours
// (nothing runs here)
struct StageInLarge final : EraseGuard {
	uint8_t* hold(uint32_t bytes) override { return bytes <= sizeof large ? large : nullptr; }
	void retire(int /*slot*/) override {}
	void release() override {}
} stage_in_large;
EraseGuard& erase_guard() { return stage_in_large; }
// in place, as the board (module_image.cpp)
nsc_entry_fn open_image(int slot, const nscpkg::ModuleHeader& h, Outcome& /*o*/) {
	return reinterpret_cast<nsc_entry_fn>(static_cast<uintptr_t>(store.base(slot) + h.entry_offset));
}
void close_image(int /*slot*/) {}
// a module's fault (module_fault.hpp: the loader marks the slots it runs; nothing faults here, and
// QEMU's fault ends the run: startup.c)
void backup_write(const uint32_t (&/*w*/)[kBackupWords]) {}
void backup_read(uint32_t (&w)[kBackupWords]) {
	for (uint32_t& x : w) x = 0;
}
const void* current_thread() { return nullptr; }
bool flash_busy() { return false; }
void fault_reset() { std::exit(1); }
void hang() { std::exit(1); }
} // namespace modules

int main(int argc, char** argv) {
	if (argc < 5) {
		std::fprintf(stderr, "usage: render_module out.f32 preset voices package.awvapkg\n");
		return 2;
	}
	const int preset = std::atoi(argv[2]);
	const int nv = std::atoi(argv[3]);
	const double seconds = 17.5;
	std::memset(flash, 0xff, sizeof flash); // (erased)

	// the install: the package as the console delivers it, in its pieces
	FILE* pf = std::fopen(argv[4], "rb");
	if (!pf) return fail(argv[4], "cannot read");
	const size_t total = std::fread(package, 1, sizeof package, pf);
	std::fclose(pf);
	modules::Installer installer{store, BOARD};
	// the slot's neighbours (slots 1 and 2 of its sector; the install takes slot 0, the first empty
	// one): words of bytes no erase leaves, here and there, no header (they list as partial)
	const auto pattern = [](int slot, uint32_t o) { return static_cast<uint8_t>(slot * 37 + o / modules::kWord); };
	for (int k = 1; k <= 2; k++)
		for (uint32_t o = 0; o + modules::kFaultAt < SLOT_BYTES; o += 7 * modules::kWord) {
			uint8_t w[modules::kWord];
			for (uint32_t i = 0; i < modules::kWord; i++) w[i] = static_cast<uint8_t>(pattern(k, o) ^ i);
			if (!store.program(k, o, w)) return fail("neighbours", "not programmed");
		}
	if (!installer.begin(static_cast<uint32_t>(total), modules::erase_guard())) return fail("install", installer.reason());
	modules::Installer::Status st = modules::Installer::Status::running;
	for (size_t at = 0; at < total && st == modules::Installer::Status::running; at += 256)
		st = installer.feed(package + at, static_cast<uint32_t>(total - at < 256 ? total - at : 256));
	if (st == modules::Installer::Status::verified) st = installer.commit();
	if (st != modules::Installer::Status::done) return fail("install", installer.reason());
	std::memset(package, 0, sizeof package); // (nothing of the upload is left to run from)
	if (installer.slot() != 0) return fail("install", "not into slot 0");
	int kept = 0;
	for (int k = 1; k <= 2; k++) {
		bool same = true;
		for (uint32_t o = 0; o < SLOT_BYTES; o += modules::kWord) {
			const uint8_t* w = RamFlash::at(k) + o;
			const bool written = o % (7 * modules::kWord) == 0 && o + modules::kFaultAt < SLOT_BYTES;
			for (uint32_t i = 0; i < modules::kWord; i++) same = same && w[i] == (written ? static_cast<uint8_t>(pattern(k, o) ^ i) : 0xff);
		}
		kept += same;
	}
	std::printf("neighbours kept %d erases %d\n", kept, store.erases);
	if (kept != 2 || store.erases != 1) return fail("install", "the slot's neighbours were not kept");

	// the boot: the slots looked at, the module opened in place
	if (modules::load_all(false) != 1) return fail("boot", "no module in the slots");
	const modules::Outcome& o = modules::outcome(0);
	if (!o.c) return fail(o.reason ? o.reason : "module", o.detail.text);
	const nsc_component* c = o.c;
	const nsc_desc* d = c->desc;
	const modules::SlotInfo info = modules::inspect(store, o.slot, BOARD);
	std::printf("module %s %s slot %d at 0x%08lx image %lu stack %lu\n", d->id, info.header.version, o.slot,
	    static_cast<unsigned long>(store.base(o.slot)), static_cast<unsigned long>(info.header.image_size),
	    static_cast<unsigned long>(info.header.stack_bytes));

	// the play, as the synth thread starts and runs an engine; the switch's block timed from here:
	// the regions zeroed, init(), the preset and the first block
	SYST_RVR = 0xffffffu;
	SYST_CVR = 0;
	SYST_CSR = 5; // enabled, CPU clock, no interrupt
	const uint32_t ts0 = SYST_CVR;
	std::memset(hot, 0, d->hot_bytes);
	std::memset(fast, 0, d->stream_bytes);
	std::memset(large, 0, d->bulk_bytes);
	const nsc_config cfg = {SAMPLERATE, 500, nv};
	if (c->init(hot, fast, large, &cfg) != 0) return fail(d->id, "init refused");
	(void)c->mode(hot, NSC_MODE_KEEP_DENORMALS, 1);
	if (preset >= 0 && preset < d->num_presets) c->set_preset(hot, preset);
	const uint32_t sw_ticks = (ts0 - SYST_CVR) & 0xffffffu;
	uint32_t first_ticks = 0, max_ticks = 0;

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
	uint64_t dsp_ticks = 0;
	SYST_RVR = 0xffffffu;
	SYST_CVR = 0;
	SYST_CSR = 5; // enabled, CPU clock, no interrupt
	for (int b = 0; b < nblocks; b++) {
		block_controls(b, v, nv, g);
		for (int i = 0; i < nv; i++) {
			perf_voice(vc[i], v[i].note, v[i].pres, v[i].pres_rate, v[i].timbre);
		}
		const nsc_globals gc = {g[7], g[0], {g[4], g[5], g[6]}};
		float buf[BLOCK], buf2[BLOCK];
		float* const outs[2] = {buf, buf2};
		const uint32_t t0 = SYST_CVR;
		c->process_voices(hot, reinterpret_cast<const nsc_voice*>(vc), &gc, outs);
		const uint32_t bt = (t0 - SYST_CVR) & 0xffffffu;
		dsp_ticks += bt;
		if (b == 0) first_ticks = bt;
		else if (bt > max_ticks) max_ticks = bt;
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
	// the voice switch (run.cmake's gate: at most 70 % of the board's block) and the other blocks' most,
	// in instructions with -icount shift=0 (SysTick: instructions / 40)
	std::printf("switch_instr %lu init %lu first %lu steady_max %lu\n", static_cast<unsigned long>(sw_ticks + first_ticks) * 40,
	    static_cast<unsigned long>(sw_ticks) * 40, static_cast<unsigned long>(first_ticks) * 40, static_cast<unsigned long>(max_ticks) * 40);
	std::printf("dsp_ticks %lu per_block %.1f\n", static_cast<unsigned long>(dsp_ticks), static_cast<double>(dsp_ticks) / nblocks);
	return 0;
}
