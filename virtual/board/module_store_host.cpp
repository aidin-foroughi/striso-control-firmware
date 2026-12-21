// The virtual board's engine-module slot store (src/synth/module_host.hpp): the board's slots kept
// in a file, each its own erase unit (sv_options.module_store, or a temporary one), with the flash's
// discipline (erased bytes are 0xff, a word is programmed only onto erased bytes), and the image
// this board takes: the package's library for this PC (the OS loader relocates it). A slot here is
// larger than the board's 128 KB sector because a PC library is (100 KB .. a few MB); everything
// else, the checks, the order of the writes, the refusals, is the board's code (module_store.cpp).
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <vector>

#include "ch.h"

#include "bank2_flash.h"
#include "fw_api.h"
#include "module_fault.hpp"
#include "module_host.hpp"
#include "sv_host.h"
#include "synth.h"

namespace {

#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
constexpr const char* kTag = "arm64-windows";
#elif defined(_WIN32)
constexpr const char* kTag = "x86_64-windows";
#elif defined(__APPLE__) && defined(__aarch64__)
constexpr const char* kTag = "arm64-macos";
#elif defined(__APPLE__)
constexpr const char* kTag = "x86_64-macos";
#elif defined(__linux__) && defined(__aarch64__)
constexpr const char* kTag = "arm64-linux";
#else
constexpr const char* kTag = "x86_64-linux";
#endif

// A slot here is no flash sector: it holds a PC library, 100 KB .. a few MB (a sanitizer's build
// is 2 MB and more), so it is 16 MB. The file holds only what was written, compactly:
//   - each byte is stored inverted (b ^ 0xff), so bytes the file doesn't have (past its end, or a
//     gap a write past the end leaves) read as 0x00 there, 0xff here: erased, as flash reads;
//   - in a slot's 16 MB of the file, the slot's last kTrailer bytes (the header, the record, the
//     fault mark: module_store.hpp) come first and its image after them, so a slot written takes
//     kTrailer + its image, not 16 MB.
// An erase zeroes the slot's part the file has, and takes the board's longest sector erase
// (bank2::kEraseMsMax, 2.2 s; SV_TEST_FLASH_ERASE_MS): the calling thread (the console's) sleeps
// through it, as on the board.
constexpr uint32_t kSlotBytes = 16u * 1024 * 1024;
constexpr uint32_t kTrailer = 512; // (module_store.hpp: the slot's last kFaultAt = 320 bytes, rounded up)
static_assert(kTrailer >= modules::kFaultAt && kTrailer % modules::kWord == 0, "the trailer holds the header, the record and the fault mark");

// the board's arenas and voices; no stack limit (a PC library's stack isn't measured, stack_bytes 0);
// images up to a slot's (its bytes less the trailer the store keeps: module_store.hpp kFaultAt)
constexpr nscpkg::Target kTarget = {kTag, kTag, "", "", modules::kStateArena, modules::kFastArena, modules::kLargeArena, 0, VOICECOUNT,
    kSlotBytes - modules::kFaultAt};

class FileStorage final : public modules::Storage {
public:
	~FileStorage() {
		if (f_) std::fclose(f_);
	}
	uint32_t slot_bytes() const override { return kSlotBytes; }
	uint32_t base(int) const override { return 0; }

	int slots_per_sector() const override { return 1; }

private:
	// (the slot's part of the file zeroed: erased)
	bool do_erase_sector(int slot) override {
		if (svh_shared && svh_shared->erase_ms > 0) chThdSleepMilliseconds(static_cast<uint32_t>(svh_shared->erase_ms));
		FILE* f = file(true);
		if (!f || std::fseek(f, 0, SEEK_END) != 0) return false;
		const long end = std::ftell(f), from = at(slot);
		if (end <= from) return true; // (nothing of it in the file: erased)
		const long n = std::min<long>(end - from, kSlotBytes);
		const std::vector<uint8_t> zero(static_cast<size_t>(n), 0);
		return std::fseek(f, from, SEEK_SET) == 0 && std::fwrite(zero.data(), 1, zero.size(), f) == zero.size();
	}
	bool do_program(int slot, uint32_t offset, const uint8_t* word) override {
		uint8_t now[modules::kWord];
		if (!do_read(slot, offset, now, sizeof now)) return false;
		for (uint8_t b : now)
			if (b != 0xff) return false; // (programmed already: flash takes a word once)
		uint8_t inv[modules::kWord];
		for (uint32_t i = 0; i < modules::kWord; i++) inv[i] = static_cast<uint8_t>(word[i] ^ 0xff);
		FILE* f = file(true);
		return f && std::fseek(f, where(slot, offset), SEEK_SET) == 0 && std::fwrite(inv, 1, sizeof inv, f) == sizeof inv;
	}
	bool do_read(int slot, uint32_t offset, void* out, uint32_t n) override {
		auto* o = static_cast<uint8_t*>(out);
		// (in two parts when it spans the image's end and the trailer's start)
		const uint32_t split = kSlotBytes - kTrailer;
		if (offset < split && offset + n > split) {
			return do_read(slot, offset, o, split - offset) && do_read(slot, split, o + (split - offset), offset + n - split);
		}
		std::memset(o, 0, n);
		FILE* f = file(false);
		if (f && std::fseek(f, where(slot, offset), SEEK_SET) == 0) (void)std::fread(o, 1, n, f);
		for (uint32_t i = 0; i < n; i++) o[i] ^= 0xff;
		return true;
	}

	static long at(int slot) { return static_cast<long>(slot) * static_cast<long>(kSlotBytes); }
	// a slot's offset in the file: its trailer first, then its image
	static long where(int slot, uint32_t offset) {
		const uint32_t split = kSlotBytes - kTrailer;
		return at(slot) + static_cast<long>(offset >= split ? offset - split : kTrailer + offset);
	}
	// the file, kept open (unbuffered: another board on the same file sees every write at once),
	// created empty (every slot erased) on the first write
	FILE* file(bool write) {
		if (f_) return f_;
		const char* path = svh_shared ? svh_shared->module_store : "";
		if (!path[0]) return nullptr;
		f_ = std::fopen(path, "r+b");
		if (!f_ && write) f_ = std::fopen(path, "w+b");
		if (f_) std::setvbuf(f_, nullptr, _IONBF, 0);
		return f_;
	}
	FILE* f_ = nullptr;
};

FileStorage store;

} // namespace

extern "C" int svh_module_fault(int slot) {
	return modules::mark_faulted(store, slot, 0x1234, 0x5678, static_cast<uint32_t>(modules::fault_kind(0x5678))) ? 1 : 0;
}

namespace modules {
Storage& storage() { return store; }
const nscpkg::Target& target() { return kTarget; }
// a PC library's image while it comes (the console's thread: one install at a time); kept for the
// next
uint8_t* install_buffer(uint32_t bytes) {
	static std::vector<uint8_t> buf;
	if (bytes > store.slot_bytes()) return nullptr;
	if (buf.size() < bytes) buf.resize(bytes);
	return buf.data();
}
} // namespace modules
