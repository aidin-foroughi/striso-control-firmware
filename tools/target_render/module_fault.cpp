// A module's fault on the board's CPU (src/synth/module_fault.hpp), on QEMU's mps2-an500 (Cortex-M7):
// test modules (tests/fault_module/fault_module.c, built and packed as board modules) installed by
// the firmware's installer into the board's slot geometry, in RAM that a reset leaves as it is,
// loaded by the firmware's loader and played as the synth thread plays an engine, fault for real:
// an undefined instruction in init, a bus fault in the first block, a call into ARM state in the
// 100th block (its pc outside every slot: blamed as the module running), a hang in the 100th block.
// Each fault is taken by the board's own handlers (src/synth/module_fault_cm7.cpp; the hang by
// module_fault.cpp's check, from SysTick standing in for the codec's block interrupt), recorded
// (backup words in that RAM, for the RTC's backup registers) and the machine reset
// (SCB AIRCR SYSRESETREQ: QEMU restarts it). Every boot takes the record, and the loader marks the
// slot in its flash and skips it, so the next module plays: one reset a fault, never two. Then:
//   - a power on with no record: every faulted slot disabled by its mark, the good module (sine,
//     an awva module) plays, nothing faults;
//   - a faulted engine installed again (replaced by its id): its slot runs again, its sector's
//     neighbours keep their marks;
//   - with the flash refusing writes (the board's bank-2 writes off): it faults again, and the boot
//     after it skips its slot, "this boot" (its mark can't be written).
// Usage (semihosting arguments): module_fault <sine> <fault_init> <fault_first> <fault_later> <fault_hang>
// (.awvapkg). Prints "module fault: PASS", or "module fault: FAIL <why>" and exits 1.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "module_fault.hpp"
#include "module_host.hpp"
#include "module_loader.hpp"
#include "nsc/nsc.h"

namespace {

constexpr uint32_t SLOT_BYTES = modules::kSlotBytes;
constexpr uint32_t SECTOR_BYTES = 128 * 1024; // a bank-2 sector
constexpr int SECTORS = modules::kSlots / modules::kSlotsPerSector;

// what a reset leaves: past the image, the bss and the stack's reach (4 MB of RAM at 0: the image
// from 0, the stack from 4 MB down)
struct Kept {
	uint32_t magic;
	int phase;
	int writes_off;
	uint32_t backup[modules::kBackupWords];
	alignas(32) uint8_t flash[SECTORS][SECTOR_BYTES];
};
constexpr uint32_t kKeptMagic = 0x5045454bu;
constexpr uintptr_t kKeptAt = 0x00300000;
Kept& kept() { return *reinterpret_cast<Kept*>(kKeptAt); } // NOLINT(performance-no-int-to-ptr)
extern "C" uint32_t __bss_end__;

class RamFlash final : public modules::Storage {
public:
	uint32_t slot_bytes() const override { return SLOT_BYTES; }
	uint32_t base(int slot) const override { return valid(slot) ? static_cast<uint32_t>(reinterpret_cast<uintptr_t>(at(slot))) : 0; }
	int slots_per_sector() const override { return modules::kSlotsPerSector; }
	bool erase_sector(int s) override {
		if (s < 0 || s >= SECTORS || kept().writes_off) return false;
		std::memset(kept().flash[s], 0xff, SECTOR_BYTES);
		return true;
	}
	bool program(int slot, uint32_t offset, const uint8_t* word) override {
		if (!valid(slot) || offset % modules::kWord || offset + modules::kWord > SLOT_BYTES || kept().writes_off) return false;
		for (uint32_t i = 0; i < modules::kWord; i++)
			if (at(slot)[offset + i] != 0xff) return false; // (a word is programmed once)
		std::memcpy(at(slot) + offset, word, modules::kWord);
		return true;
	}
	bool read(int slot, uint32_t offset, void* out, uint32_t n) override {
		if (!valid(slot) || offset > SLOT_BYTES || n > SLOT_BYTES - offset) return false;
		std::memcpy(out, at(slot) + offset, n);
		return true;
	}
	static bool valid(int slot) { return slot >= modules::kFirstSlot && slot < modules::kFirstSlot + modules::kSlots; }
	static uint8_t* at(int slot) {
		const int k = slot - modules::kFirstSlot;
		return kept().flash[k / modules::kSlotsPerSector] + static_cast<uint32_t>(k % modules::kSlotsPerSector) * SLOT_BYTES;
	}
};
RamFlash store;

constexpr nscpkg::Target BOARD = {modules::kBoardTag, "armv7em", "fpv5-d16", "softfp", modules::kStateArena, modules::kFastArena,
    modules::kLargeArena, modules::kStackSpare, 10};

alignas(32) uint8_t package[256 * 1024];
alignas(64) uint8_t hot[modules::kStateArena], fast[modules::kFastArena], large[modules::kLargeArena];

volatile uint32_t& reg(uint32_t a) { return *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(a)); } // NOLINT(performance-no-int-to-ptr)

[[noreturn]] void reset() {
	std::fflush(stdout);
	reg(0xE000ED0Cu) = 0x05FA0004u; // AIRCR: VECTKEY, SYSRESETREQ
	for (;;) {
	}
}

[[noreturn]] void fail(const char* what) {
	std::printf("module fault: FAIL %s (phase %d)\n", what, kept().phase);
	std::fflush(stdout);
	std::exit(1);
}
void expect(bool ok, const char* what) {
	if (!ok) fail(what);
}

// a package installed as the console installs it; its slot
int install(const char* path) {
	FILE* pf = std::fopen(path, "rb");
	if (!pf) fail(path);
	const size_t total = std::fread(package, 1, sizeof package, pf);
	std::fclose(pf);
	modules::Installer in{store, BOARD};
	if (!in.begin(static_cast<uint32_t>(total), modules::erase_guard())) fail(in.reason());
	modules::Installer::Status st = modules::Installer::Status::running;
	for (size_t at = 0; at < total && st == modules::Installer::Status::running; at += 256)
		st = in.feed(package + at, static_cast<uint32_t>(total - at < 256 ? total - at : 256));
	if (st != modules::Installer::Status::done) fail(in.reason());
	std::printf("installed %s slot %d\n", in.header().id, in.slot());
	return in.slot();
}

// a slot as Stco shows it
void show(int k) {
	const modules::SlotInfo& in = modules::inspect(store, k, BOARD);
	if (in.state == modules::SlotState::empty) return;
	std::printf("slot %d %s %s%s\n", k, in.header.id, in.state == modules::SlotState::ok ? "ok" : "disabled: ", in.reason.text);
}

// every module that runs, played as the synth thread plays an engine (each block between
// running_enter and running_leave, init in the first), blocks each
void play(int blocks) {
	const int n = modules::load_all();
	for (int i = 0; i < n; i++) {
		const modules::Outcome& o = modules::outcome(i);
		std::printf("outcome slot %d %s%s%s\n", o.slot, o.c ? o.c->desc->id : (o.reason ? o.reason : "?"), o.c ? "" : " ", o.c ? "" : o.detail.text);
	}
	static nsc_voice vc[10];
	for (auto& v : vc) v = nsc_voice{60.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0};
	vc[0].pressure = 0.5f;
	vc[0].gate = 1;
	const nsc_globals g = {0.0f, 1.0f, {0.0f, 0.0f, 0.0f}};
	for (int i = 0; i < n; i++) {
		const modules::Outcome& o = modules::outcome(i);
		if (!o.c) continue;
		const nsc_component* c = o.c;
		std::printf("playing slot %d %s\n", o.slot, c->desc->id);
		std::fflush(stdout);
		for (int b = 0; b < blocks; b++) {
			modules::running_enter(o.slot);
			if (b == 0) {
				std::memset(hot, 0, c->desc->hot_bytes);
				std::memset(fast, 0, c->desc->stream_bytes);
				std::memset(large, 0, c->desc->bulk_bytes);
				const nsc_config cfg = {48000, 500, 10};
				if (c->init(hot, fast, large, &cfg) != 0) fail("init refused");
				(void)c->mode(hot, NSC_MODE_KEEP_DENORMALS, 1);
			}
			float buf[NSC_BLOCK], buf2[NSC_BLOCK];
			float* const outs[2] = {buf, buf2};
			c->process_voices(hot, vc, &g, outs);
			(void)c->active_voices(hot);
			modules::running_leave();
		}
		std::printf("played slot %d %s: %d blocks\n", o.slot, c->desc->id, blocks);
	}
}

// the noted fault: slot k, of this kind, its pc in its slot (or at pc)
void expect_noted(bool took, int k, modules::FaultKind kind, bool pc_in_slot, uint32_t pc = 0) {
	const modules::NotedFault& f = modules::noted_fault();
	std::printf("record: %s slot %d %s pc 0x%08lx cfsr 0x%08lx\n", took ? "taken" : "none", f.slot, modules::fault_name(f.kind),
	    static_cast<unsigned long>(f.pc), static_cast<unsigned long>(f.cfsr));
	expect(took && f.slot == k, "the record names the slot");
	expect(f.kind == static_cast<uint32_t>(kind), "the fault's kind");
	if (pc_in_slot) expect(f.pc - store.base(k) < SLOT_BYTES, "the pc in the slot");
	else expect(f.pc == pc, "the pc");
}

void expect_faulted(int k, modules::FaultKind kind) {
	const modules::SlotInfo& in = modules::inspect(store, k, BOARD);
	expect(in.state == modules::SlotState::disabled && in.faulted && in.kind == static_cast<uint32_t>(kind), "a faulted slot disabled");
}

} // namespace

// --- the firmware's per-target parts (module_host.hpp, module_loader.hpp, module_fault.hpp) ---------
namespace modules {
Storage& storage() { return store; }
const nscpkg::Target& target() { return BOARD; }
struct StageInLarge final : EraseGuard {
	uint8_t* begin_erase(int /*slot*/, uint32_t bytes) override { return bytes <= sizeof large ? large : nullptr; }
	void end_erase() override {}
} stage_in_large;
EraseGuard& erase_guard() { return stage_in_large; }
nsc_entry_fn open_image(int slot, const nscpkg::ModuleHeader& h, Outcome& /*o*/) {
	return reinterpret_cast<nsc_entry_fn>(static_cast<uintptr_t>(store.base(slot) + h.entry_offset)); // NOLINT(performance-no-int-to-ptr)
}
void close_image(int /*slot*/) {}
const char* factory_text(int /*slot*/, int /*preset*/) { return nullptr; }

void backup_write(const uint32_t (&w)[kBackupWords]) {
	for (int i = 0; i < kBackupWords; i++) kept().backup[i] = w[i];
}
void backup_read(uint32_t (&w)[kBackupWords]) {
	for (int i = 0; i < kBackupWords; i++) w[i] = kept().backup[i];
}
const void* current_thread() { return nullptr; } // (one thread)
bool flash_busy() { return false; }
void fault_reset() { reset(); }
void hang() {
	if (running_slot() >= 0) record(running_slot(), FaultKind::hang, 0, 0);
	reset();
}
} // namespace modules

// SysTick, for the codec's block interrupt: the hang check (a hang: 50 ticks of 1 ms)
extern "C" void SysTick_Handler(void) {
	if (modules::hang_check(50)) modules::hang();
}

int main(int argc, char** argv) {
	if (argc < 6) {
		std::printf("module fault: FAIL usage: module_fault sine fault_init fault_first fault_later fault_hang\n");
		return 2;
	}
	if (reinterpret_cast<uintptr_t>(&__bss_end__) > kKeptAt) fail("the image reaches the kept RAM");
	Kept& m = kept();
	if (m.magic != kKeptMagic) { // (the first power on)
		std::memset(&m, 0, sizeof m - sizeof m.flash);
		std::memset(m.flash, 0xff, sizeof m.flash);
		m.magic = kKeptMagic;
	}
	// first, as the board's main does
	const bool took = modules::take_record();
	std::printf("boot: phase %d\n", m.phase);
	reg(0xE000E014u) = 25000 - 1; // SysTick: 1 ms at mps2's 25 MHz, its interrupt on
	reg(0xE000E018u) = 0;
	reg(0xE000E010u) = 7;
	using K = modules::FaultKind;
	switch (m.phase) {
	case 0: // the first power on: the modules installed, in slot order
		expect(!took, "no record at the first power on");
		expect(install(argv[2]) == 0 && install(argv[3]) == 1 && install(argv[4]) == 2 && install(argv[5]) == 3 && install(argv[1]) == 4,
		    "the modules in slots 0..4");
		m.phase = 1;
		play(300); // (fault_init faults at once)
		break;
	case 1:
		expect_noted(took, 0, K::usagefault, true);
		m.phase = 2;
		play(300); // (fault_first: its first block)
		break;
	case 2:
		expect_noted(took, 1, K::busfault, true);
		expect_faulted(0, K::usagefault);
		m.phase = 3;
		play(300); // (fault_later: its 100th block, a pc outside the slots)
		break;
	case 3:
		expect_noted(took, 2, K::usagefault, false, 0x00001000u);
		expect((modules::noted_fault().cfsr & (1u << 17)) != 0, "INVSTATE");
		m.phase = 4;
		play(300); // (fault_hang: its 100th block never returns)
		break;
	case 4:
		expect_noted(took, 3, K::hang, false, 0);
		m.phase = 5;
		play(300); // (sine: plays)
		expect(modules::outcome_count() == 5 && modules::outcome(4).c != nullptr, "sine plays");
		std::printf("power off, power on\n");
		reset(); // (no record)
	case 5: {
		// a power on with no record
		expect(!took, "no record after a plain reset");
		for (int k = 0; k < 5; k++) show(k);
		expect_faulted(0, K::usagefault);
		expect_faulted(1, K::busfault);
		expect_faulted(2, K::usagefault);
		expect_faulted(3, K::hang);
		expect(modules::inspect(store, 4, BOARD).state == modules::SlotState::ok, "sine ok");
		play(300);
		// installed again (its id: its own slot, replaced), its neighbours' marks kept
		expect(install(argv[4]) == 2, "fault_later into its own slot");
		expect(modules::inspect(store, 2, BOARD).state == modules::SlotState::ok, "reinstalled: ok");
		expect_faulted(0, K::usagefault);
		expect_faulted(1, K::busfault);
		m.writes_off = 1;
		m.phase = 6;
		reset();
	}
	case 6:
		expect(!took, "no record");
		m.phase = 7;
		play(300); // (fault_later again: its 100th block)
		break;
	case 7:
		expect_noted(took, 2, K::usagefault, false, 0x00001000u);
		play(300); // (its mark can't be written: skipped this boot; sine plays)
		for (int k = 0; k < 5; k++) show(k);
		expect(!modules::noted_fault().marked, "not marked: the flash refuses");
		expect_faulted(2, K::usagefault);
		expect(std::strstr(modules::inspect(store, 2, BOARD).reason.text, " this boot") != nullptr, "this boot only");
		expect(modules::outcome_count() == 5 && modules::outcome(2).c == nullptr && modules::outcome(4).c != nullptr, "slot 2 not loaded, sine is");
		m.magic = 0;
		std::printf("module fault: PASS\n");
		return 0;
	default: fail("phase");
	}
	fail("a module that should have faulted didn't");
}
