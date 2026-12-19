// The console's engine-module slots in console_sim (console.cpp Stci/Stco/Stcz): the firmware's
// own store (src/synth/module_store.cpp) over the board's erased slots in RAM, with the flash's discipline,
// and the board's target. A sector's erase takes the H743's longest (bank2::kEraseMsMax, 2.2 s) of
// the simulated clock, as the board's main thread is away for it. sim_module_package() makes a
// package for the board's target (test_console_sim.c installs it); bank2::diag() answers Stcb as a
// board whose firmware doesn't write bank 2.
#include <cstring>

#include "bank2_flash.h"
#include "module_host.hpp"

extern "C" {
extern uint32_t sim_time; // (sim.c: the simulated clock, 2 kHz ticks)
}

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
		sim_time += 2 * bank2::kEraseMsMax; // (the board's main thread erasing: 2.2 s, its console's bytes queued)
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

namespace bank2 {
void diag(Diag* d) {
	*d = Diag{};
	d->cr2 = 0x31; // (the reset value: LOCK, PSIZE x64)
	d->wpsn2 = 0xff;
	d->prar2 = 0xff;
	d->scar2 = 0xff;
}
} // namespace bank2

// a package for the board's target, its image `image_size` bytes, no relocations: its size (0: it
// doesn't fit in cap)
extern "C" size_t sim_module_package(uint8_t* out, size_t cap, uint32_t image_size) {
	using namespace nscpkg;
	constexpr uint32_t kAt = sizeof(PackageHeader) + sizeof(Section);
	const uint32_t section = sizeof(ModuleHeader) + image_size, total = kAt + section;
	if (total > cap) return 0;
	std::memset(out, 0, total);
	uint8_t* image = out + kAt + sizeof(ModuleHeader);
	for (uint32_t i = 0; i < image_size; i++) image[i] = static_cast<uint8_t>(i * 7 + (i >> 8));
	ModuleHeader m{};
	m.magic = MODULE_MAGIC;
	m.format = FORMAT;
	m.header_size = sizeof(ModuleHeader);
	m.abi = NSC_ABI;
	std::strcpy(m.arch, kTarget.arch);
	std::strcpy(m.fpu, kTarget.fpu);
	std::strcpy(m.float_abi, kTarget.float_abi);
	std::strcpy(m.toolchain, "sim");
	m.image_size = image_size;
	m.entry_offset = 1;
	m.stack_bytes = 1024;
	m.max_voices = 10;
	m.channels = 1;
	std::strcpy(m.id, "simtest");
	std::strcpy(m.version, "1.0");
	m.payload_crc = crc32(0, image, image_size);
	m.header_crc = crc32(0, &m, 252);
	std::memcpy(out + kAt, &m, sizeof m);
	Section sec{};
	sec.kind = KIND_IMAGE;
	std::strcpy(sec.tag, kTarget.tag);
	sec.offset = kAt;
	sec.size = section;
	sec.crc = crc32(0, out + kAt, section);
	std::memcpy(out + sizeof(PackageHeader), &sec, sizeof sec);
	PackageHeader h{};
	h.magic = PACKAGE_MAGIC;
	h.format = FORMAT;
	h.header_size = sizeof(PackageHeader);
	h.abi = NSC_ABI;
	h.n_sections = 1;
	h.table_offset = sizeof(PackageHeader);
	h.file_size = total;
	h.table_crc = crc32(0, &sec, sizeof sec);
	h.header_crc = crc32(0, &h, 60);
	std::memcpy(out, &h, sizeof h);
	return total;
}
