// The console's engine-module slots in console_sim (console.cpp Stci/Stco/Stcz): the firmware's
// own store (src/synth/module_store.cpp) over the board's erased slots in RAM, with the flash's discipline,
// and the board's target. Nothing here is installed by the sim's hosts; the slots stay empty.
#include <cstring>

#include "module_host.hpp"

namespace {

constexpr uint32_t kSlotBytes = modules::kSlotBytes;

class RamSlots final : public modules::Storage {
public:
	RamSlots() { std::memset(bytes_, 0xff, sizeof bytes_); }
	uint32_t slot_bytes() const override { return kSlotBytes; }
	uint32_t base(int) const override { return 0; }
	int slots_per_sector() const override { return modules::kSlotsPerSector; }
	bool erase_sector(int s) override {
		if (s < 0 || s >= modules::kSlots / modules::kSlotsPerSector) return false;
		std::memset(at(modules::kFirstSlot + s * modules::kSlotsPerSector), 0xff, kSlotBytes * modules::kSlotsPerSector);
		return true;
	}
	bool program(int slot, uint32_t offset, const uint8_t* word) override {
		if (!valid(slot) || offset % modules::kWord || offset + modules::kWord > kSlotBytes) return false;
		std::memcpy(at(slot) + offset, word, modules::kWord);
		return true;
	}
	bool read(int slot, uint32_t offset, void* out, uint32_t n) override {
		if (!valid(slot) || offset > kSlotBytes || n > kSlotBytes - offset) return false;
		std::memcpy(out, at(slot) + offset, n);
		return true;
	}

private:
	static bool valid(int slot) { return slot >= modules::kFirstSlot && slot < modules::kFirstSlot + modules::kSlots; }
	uint8_t* at(int slot) { return bytes_[slot - modules::kFirstSlot]; }
	uint8_t bytes_[modules::kSlots][kSlotBytes];
};

RamSlots slots;
constexpr nscpkg::Target kTarget = {modules::kBoardTag, "armv7em", "fpv5-d16", "softfp", modules::kStateArena, modules::kFastArena,
    modules::kLargeArena, modules::kStackSpare, 10};

} // namespace

namespace modules {
Storage& storage() { return slots; }
const nscpkg::Target& target() { return kTarget; }
// (the board's: the synth's bulk arena; nothing runs from these slots)
EraseGuard& erase_guard() {
	static struct Stage final : EraseGuard {
		uint8_t* begin_erase(int /*slot*/, uint32_t bytes) override { return bytes <= sizeof buf ? buf : nullptr; }
		void end_erase() override {}
		uint8_t buf[(kSlotsPerSector - 1) * kSlotBytes];
	} stage;
	return stage;
}
} // namespace modules
