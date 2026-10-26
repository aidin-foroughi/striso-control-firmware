// The preset store's flash (preset_store.hpp's Flash): two 128 KB sectors, on the board bank 2's
// first two (0x08100000, 0x08120000: preset_flash.cpp), on the virtual board its RAM
// (virtual/board/preset_flash_host.cpp).
//
// The board writes flash here and nowhere else (the bootloader writes the rest). Only with the build
// option STRISO_PRESET_STORE (off by default): without it the store is not there at all (kOn false)
// and these functions touch nothing. The virtual board always has it.
#pragma once

#include <cstdint>

struct PresetFlash {
	static constexpr uint32_t kSectorBytes = 0x20000;
#if defined(STRISO_PRESET_STORE) && STRISO_PRESET_STORE
	static constexpr bool kOn = true;
#else
	static constexpr bool kOn = false;
#endif
	// n bytes at off of sector s (0, 1); false if a flash word there doesn't read (an ECC error
	// left by a write a power loss cut short)
	static bool read(int s, uint32_t off, void* dst, uint32_t n);
	// sector s to 0xff
	static bool erase(int s);
	// one erased flash word (32 bytes) at off (a multiple of 32) of sector s
	static bool program(int s, uint32_t off, const void* word);
};
