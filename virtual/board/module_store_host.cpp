// The virtual board's engine-module slot store (src/synth/module_host.hpp): the board's five
// bank-2 slots kept in a file (sv_options.module_store, or a temporary one), with the flash's
// discipline (erased bytes are 0xff, a word is programmed only onto erased bytes), and the image
// this board takes: the package's library for this PC (the OS loader relocates it). A slot here is
// larger than the board's 128 KB sector because a PC library is (100..500 KB); everything else,
// the checks, the order of the writes, the refusals, is the board's code (module_store.cpp).
#include <cstdio>
#include <cstring>
#include <vector>

#include "fw_api.h"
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

// the board's arenas and voices; no stack limit (a PC library's stack isn't measured, stack_bytes 0)
constexpr nscpkg::Target kTarget = {kTag, kTag, "", "", modules::kStateArena, modules::kFastArena, modules::kLargeArena, 0, VOICECOUNT};

constexpr uint32_t kSlotBytes = 2u * 1024 * 1024;

class FileStorage final : public modules::Storage {
public:
	~FileStorage() {
		if (f_) std::fclose(f_);
	}
	uint32_t slot_bytes() const override { return kSlotBytes; }
	uint32_t base(int) const override { return 0; }

	bool erase(int slot) override {
		FILE* f = file(true);
		if (!f) return false;
		const std::vector<uint8_t> ff(kSlotBytes, 0xff);
		return std::fseek(f, at(slot), SEEK_SET) == 0 && std::fwrite(ff.data(), 1, ff.size(), f) == ff.size();
	}
	bool program(int slot, uint32_t offset, const uint8_t* word) override {
		if (offset % modules::kWord || offset + modules::kWord > kSlotBytes) return false;
		uint8_t now[modules::kWord];
		if (!read(slot, offset, now, sizeof now)) return false;
		for (uint8_t b : now)
			if (b != 0xff) return false; // (programmed already: flash takes a word once)
		FILE* f = file(true);
		return f && std::fseek(f, at(slot) + static_cast<long>(offset), SEEK_SET) == 0 && std::fwrite(word, 1, modules::kWord, f) == modules::kWord;
	}
	bool read(int slot, uint32_t offset, void* out, uint32_t n) override {
		if (offset > kSlotBytes || n > kSlotBytes - offset) return false;
		std::memset(out, 0xff, n);
		FILE* f = file(false);
		if (!f) return true; // (no file yet: erased)
		if (std::fseek(f, at(slot) + static_cast<long>(offset), SEEK_SET) == 0) (void)std::fread(out, 1, n, f);
		return true;
	}

private:
	static long at(int slot) { return static_cast<long>(slot - modules::kFirstSlot) * static_cast<long>(kSlotBytes); }
	// the file, kept open (unbuffered: another board on the same file sees every write at once),
	// created erased (every slot 0xff) on the first write
	FILE* file(bool write) {
		if (f_) return f_;
		const char* path = svh_shared ? svh_shared->module_store : "";
		if (!path[0]) return nullptr;
		f_ = std::fopen(path, "r+b");
		if (!f_ && write) {
			f_ = std::fopen(path, "w+b");
			if (!f_) return nullptr;
			std::setvbuf(f_, nullptr, _IONBF, 0);
			const std::vector<uint8_t> ff(kSlotBytes, 0xff);
			for (int k = 0; k < modules::kSlots; k++)
				if (std::fwrite(ff.data(), 1, ff.size(), f_) != ff.size()) {
					std::fclose(f_);
					f_ = nullptr;
					return nullptr;
				}
			return f_;
		}
		if (f_) std::setvbuf(f_, nullptr, _IONBF, 0);
		return f_;
	}
	FILE* f_ = nullptr;
};

FileStorage store;

} // namespace

extern "C" int svh_module_fault(int slot) { return modules::mark_faulted(store, slot, 0x1234, 0x5678) ? 1 : 0; }

namespace modules {
Storage& storage() { return store; }
const nscpkg::Target& target() { return kTarget; }
} // namespace modules
