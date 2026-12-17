// The board's engine-module slots (module_host.hpp, module_loader.hpp: the per-target part): 15, three
// in each of bank 2's sectors 2..6, through the bank-2 flash driver (src/app/bank2_flash.h), and a
// slot's image run in place, from its flash address, which the installer relocated it to
// (module_store.cpp).
//
// THE SLOTS ARE WRITTEN ONLY WITH STRISO_BANK2_WRITES (bank2_flash.h; off by default): without it
// an install is refused at its erase ("erase failed") and nothing in flash changes. Reading the
// slots (Stco, the boot's look at them) needs no writes: a slot never written is erased (0xff).
#include "bank2_flash.h"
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
