// The board's engine-module slots (module_host.hpp, module_loader.hpp: the per-target part): 15, three
// in each of bank 2's sectors 2..6, through the bank-2 flash driver (src/app/bank2_flash.h), and a
// slot's image run in place, from its flash address, which the installer relocated it to
// (module_store.cpp). And the board's part of a module's fault (module_fault.hpp): the record in the
// RTC backup registers, the reset.
//
// THE SLOTS ARE WRITTEN ONLY WITH STRISO_BANK2_WRITES (bank2_flash.h; off by default): without it
// an install is refused at its erase ("erase failed") and nothing in flash changes. Reading the
// slots (Stco, the boot's look at them) needs no writes: a slot never written is erased (0xff).
extern "C" {
#include "ch.h"
#include "hal.h"
}

#include <cstddef>

#include "bank2_flash.h"
#include "module_fault.hpp"
#include "module_host.hpp"
#include "module_loader.hpp"
#include "synth.h"

namespace {

static_assert(modules::kFirstSector == static_cast<int>(bank2::Sector::module_2) &&
        modules::kFirstSector + modules::kSlots / modules::kSlotsPerSector - 1 == static_cast<int>(bank2::Sector::module_6),
    "the module slots are in bank 2's sectors 2..6");

[[nodiscard]] bool valid(int slot) { return slot >= modules::kFirstSlot && slot < modules::kFirstSlot + modules::kSlots; }
// a slot's sector and its offset in it
[[nodiscard]] bank2::Sector sector(int slot) {
	return static_cast<bank2::Sector>(modules::kFirstSector + (slot - modules::kFirstSlot) / modules::kSlotsPerSector);
}
[[nodiscard]] uint32_t offset(int slot) { return static_cast<uint32_t>((slot - modules::kFirstSlot) % modules::kSlotsPerSector) * modules::kSlotBytes; }

class FlashStorage final : public modules::Storage {
public:
	uint32_t slot_bytes() const override { return modules::kSlotBytes; }
	uint32_t base(int slot) const override { return valid(slot) ? bank2::address(sector(slot)) + offset(slot) : 0; }
	int slots_per_sector() const override { return modules::kSlotsPerSector; }
	bool erase_sector(int s) override {
		return s >= 0 && s < modules::kSlots / modules::kSlotsPerSector &&
		    bank2::erase(static_cast<bank2::Sector>(modules::kFirstSector + s)) == bank2::Status::ok;
	}
	bool program(int slot, uint32_t at, const uint8_t* word) override {
		if (!valid(slot) || at % modules::kWord || at + modules::kWord > modules::kSlotBytes) return false;
		uint8_t w[bank2::kWord];
		for (uint32_t i = 0; i < bank2::kWord; i++) w[i] = word[i];
		return bank2::program(sector(slot), offset(slot) + at, w) == bank2::Status::ok;
	}
	bool read(int slot, uint32_t at, void* out, uint32_t n) override {
		return valid(slot) && at <= modules::kSlotBytes && n <= modules::kSlotBytes - at &&
		    bank2::read(sector(slot), offset(slot) + at, out, n) == bank2::Status::ok;
	}
};

FlashStorage store;

// the board: its image (armv7em, FPv5-D16, the softfp calling convention), its limits, its voices
constexpr nscpkg::Target kTarget = {modules::kBoardTag, "armv7em", "fpv5-d16", "softfp", modules::kStateArena, modules::kFastArena,
    modules::kLargeArena, modules::kStackSpare, VOICECOUNT};

} // namespace

namespace modules {

Storage& storage() { return store; }
const nscpkg::Target& target() { return kTarget; }

// in place: nsc_entry at its offset in the slot (its Thumb bit set), the image relocated to the
// slot's address when it was installed (inspect() checked the record says so and the crc)
nsc_entry_fn open_image(int slot, const nscpkg::ModuleHeader& h, Outcome& /*o*/) {
	return reinterpret_cast<nsc_entry_fn>(static_cast<uintptr_t>(store.base(slot) + h.entry_offset)); // NOLINT(performance-no-int-to-ptr)
}

void close_image(int /*slot*/) {}

// (a module's preset files aren't kept in its slot: its factory presets have no text here)
const char* factory_text(int /*slot*/, int /*preset*/) { return nullptr; }

} // namespace modules

// --- a module's fault (module_fault.hpp) ---------------------------------------------------------
// The record: RTC->BKP24R..BKP29R, in the backup domain, which a system reset leaves as it is. The
// UF2 bootloader reads and clears BKP0R only (striso/uf2-ChibiOS main.c), in its early init, and
// jumps to the application from there. This firmware's own early init resets the backup domain
// (board.c __early_init: stm32_clock_init, ChibiOS' init_bkp_domain: its RTC clock source isn't
// selected), so the registers are copied first thing in __early_init (module_fault_early), into
// DTCM's no-init area (.ram5: crt0 clears .bss and the _clear areas after __early_init, not this),
// and main reads the copy (module_fault_boot).
namespace {
constexpr int kBackupFirst = 24;
static_assert(offsetof(RTC_TypeDef, BKP31R) - offsetof(RTC_TypeDef, BKP0R) == 31 * sizeof(uint32_t), "RTC's backup registers in a row");
static_assert(kBackupFirst + modules::kBackupWords <= 32, "the record in BKP24R..BKP29R");
volatile uint32_t* backup() { return &RTC->BKP0R + kBackupFirst; }
// (written whole by module_fault_early at every boot before anything reads it)
uint32_t early_backup[modules::kBackupWords] __attribute__((section(".ram5")));
} // namespace

// board.c's __early_init, before anything else: no .data, no .bss yet (only the stack)
extern "C" void module_fault_early(void) {
	for (int i = 0; i < modules::kBackupWords; i++) early_backup[i] = backup()[i];
}

namespace modules {

void backup_write(const uint32_t (&w)[kBackupWords]) {
	PWR->CR1 = PWR->CR1 | PWR_CR1_DBP; // the backup domain writable
	for (int i = 0; i < kBackupWords; i++) backup()[i] = w[i];
	__DSB();
}

// as they were at this boot's start (module_fault_early)
void backup_read(uint32_t (&w)[kBackupWords]) {
	for (int i = 0; i < kBackupWords; i++) w[i] = early_backup[i];
}

const void* current_thread() { return chThdGetSelfX(); }

bool flash_busy() { return (FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) != 0; }

void fault_reset() { NVIC_SystemReset(); }

// The codec's interrupt came while the synth thread ran the module (it outranks every other
// thread): its exception frame is on the process stack, the synth thread's, in DTCM
void hang() {
	uint32_t pc = 0;
	const auto* frame = reinterpret_cast<const uint32_t*>(__get_PSP()); // NOLINT(performance-no-int-to-ptr)
	const uintptr_t at = reinterpret_cast<uintptr_t>(frame);
	if (at >= 0x20000000u && at + 32 <= 0x20020000u) pc = frame[6];
	const int slot = running_slot();
	if (slot >= 0) record(slot, FaultKind::hang, pc, 0);
	fault_reset();
}

} // namespace modules

// The stack check's budgets for a module's code (cmake/firmware_checks.cmake): never called, their
// frames stand for what a module's call may take. On the synth thread: kStackSpare (a module's
// measured stack_bytes is checked against it at its install and at boot). On the main thread at
// boot: its nsc_entry, which only returns its constant component table (nsc_pack.py refuses
// anything else).
static_assert(modules::kStackSpare == 3072, "module_audio_budget's frame is kStackSpare");
extern "C" __attribute__((naked, used, noinline)) void module_audio_budget(void) {
	__asm__ volatile("sub.w sp, sp, #3072\n\tadd.w sp, sp, #3072\n\tbx lr");
}
extern "C" __attribute__((naked, used, noinline)) void module_entry_budget(void) {
	__asm__ volatile("sub sp, #16\n\tadd sp, #16\n\tbx lr");
}
