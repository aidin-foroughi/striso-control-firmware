// Flash bank 2 of the H743: the one flash the application writes (doc/preset_store.md, research/
// board_engine_modules.md). The map:
//   sectors 0-1  0x08100000  the sound preset store (preset_store.hpp), the two taking turns
//   sectors 2-6  0x08140000  engine-module slots, one module per sector
//   sector 7     0x081e0000  devspec: serial and factory calibration. NOT A Sector: no call here
//                            can name it.
// Bank 1 (bootloader, config, app) is never reached: the board's driver (bank2_flash.cpp) uses
// bank 2's registers only (KEYR2, CR2, SR2, CCR2), and the app is linked into bank 1 only
// (ld/STM32H743xI_uf2.ld), so writing here never stalls the code that runs.
//
// THE BOARD WRITES ONLY WITH THE BUILD OPTION STRISO_BANK2_WRITES (off by default): without it
// erase() and program() return off and touch no flash register. Reads are guarded either way: a
// flash word a power loss left half written has an ECC double error, which is a bus fault to a
// plain load; read() returns ecc instead. The virtual board always writes (its RAM model:
// virtual/board/bank2_flash_host.cpp, with power cuts and a count of every erase and write).
#pragma once

#include <cstdint>

namespace bank2 {

// bank 2's sectors 0..6 by use: their numbers are the controller's (CR2 SNB)
enum class Sector : uint8_t { presets_a = 0,
	presets_b = 1,
	module_2 = 2,
	module_3 = 3,
	module_4 = 4,
	module_5 = 5,
	module_6 = 6 };
inline constexpr int kSectors = 7;
inline constexpr uint32_t kBase = 0x08100000;
inline constexpr uint32_t kSectorBytes = 0x20000;
inline constexpr uint32_t kWord = 32; // a flash word: programmed once between erases (its ECC)
inline constexpr uint32_t kDevspec = 0x081e0000;

[[nodiscard]] constexpr uint32_t address(Sector s) { return kBase + static_cast<uint32_t>(s) * kSectorBytes; }
static_assert(address(Sector::module_6) + kSectorBytes == kDevspec, "sector 7, the devspec, is past the last Sector");

#if defined(STRISO_BANK2_WRITES) && STRISO_BANK2_WRITES
inline constexpr bool kWrites = true;
#else
inline constexpr bool kWrites = false;
#endif

enum class Status : uint8_t {
	ok,
	ecc,   // a flash word there doesn't read (an ECC double error: a write a power loss cut short)
	range, // off / n outside the sector, or off not a whole flash word
	off,   // writes are not in this build (STRISO_BANK2_WRITES)
	flash, // the controller reported an error (write protection, sequence, ...)
};

// n bytes at off of sector s
[[nodiscard]] Status read(Sector s, uint32_t off, void* dst, uint32_t n);
// sector s erased (every word 0xff and readable): *erased
[[nodiscard]] Status blank(Sector s, bool* erased);
// sector s to 0xff: one sector erase (1 to 4 s on the board; the calling thread sleeps meanwhile)
[[nodiscard]] Status erase(Sector s);
// one erased flash word at off (a multiple of kWord) of sector s
[[nodiscard]] Status program(Sector s, uint32_t off, const uint8_t (&word)[kWord]);
// After erase() and program() the data cache over the range is invalidated, and so is the whole
// instruction cache (a module executes in place from its sector).

} // namespace bank2
