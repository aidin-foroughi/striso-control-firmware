// Flash bank 2 of the H743: the one flash the application writes (doc/preset_store.md, research/
// board_engine_modules.md). The map:
//   sectors 0-1  0x08100000  the sound preset store (preset_store.hpp), the two taking turns
//   sectors 2-6  0x08140000  engine-module slots, three to a sector (module_host.hpp), each
//                            module run in place from its slot
//   sector 7     0x081e0000  devspec: serial and factory calibration. NOT A Sector: no call here
//                            can name it.
// Bank 1 (bootloader, config, app) is never reached: the board's driver (bank2_flash.cpp) uses
// bank 2's registers only (KEYR2, CR2, SR2, CCR2), and the app is linked into bank 1 only
// (ld/STM32H743xI_uf2.ld). A read of bank 2 while it is erased or programmed stalls until that
// ends: the firmware's own code never does, but a module runs from its slot here, so no module's
// code runs while bank 2 is written (module_store.hpp EraseGuard, synth_bank2_writing).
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
	flash, // refused or failed at the controller: diag()'s why says which (write protected, error, ...)
};

// The H743's flash timing at this driver's parallelism (x32, PSIZE 2): a 128 KB sector erase takes
// 1.1 s typically, 2.2 s at most (ST, for DS12110). The caller's thread sleeps through it. The
// virtual board's erases take kEraseMsMax, so its tests see the board's worst case.
inline constexpr uint32_t kEraseMsTypical = 1100;
inline constexpr uint32_t kEraseMsMax = 2200;
// an erase still busy after this is given up (Status::flash, why "busy"): the controller can't
// abort one, so every later erase() and program() is refused until it is idle again
inline constexpr uint32_t kEraseTimeoutMs = 6000;
// a flash word's programming is well under 1 ms; busy after this: given up as an erase is
inline constexpr uint32_t kProgramTimeoutMs = 20;

// n bytes at off of sector s
[[nodiscard]] Status read(Sector s, uint32_t off, void* dst, uint32_t n);
// sector s to 0xff: one sector erase (1 to 4 s on the board; the calling thread sleeps meanwhile)
[[nodiscard]] Status erase(Sector s);
// one erased flash word at off (a multiple of kWord) of sector s
[[nodiscard]] Status program(Sector s, uint32_t off, const uint8_t (&word)[kWord]);
// After erase() and program() the data cache over the range is invalidated; after erase() the
// whole instruction cache too (a module executes in place from its sector). A program() needs no
// instruction cache invalidated: nothing runs code from a word between its sector's erase and
// its program (the synth held), and a slot's new module runs only from the next boot.
//
// Before anything is written, erase() and program() refuse (Status::flash) when the controller's
// state isn't the one this map assumes: the banks swapped (OPTSR SWAP_BANK: bank 2's registers
// would reach the bank at 0x08000000, the code's), the sector write protected (WPSN2), or bank 2
// still busy with an operation given up on.

// the last erase() or the last program() past its range check, and how it ended
struct LastOp {
	uint32_t count;    // since boot (0: none, the rest unset)
	uint32_t failures; // since boot
	uint8_t sector;
	uint32_t offset;
	Status status;
	const char* why;  // what ended it: "ok", "write protected", "banks swapped", "locked", "busy", "error"
	uint32_t sr2_end; // SR2 when it ended (its error flags), before they were cleared
	uint32_t ms;      // how long it took (an erase: 1.1 to 2.2 s)
};

// What bank 2's controller says, read only (the console's Stcb: a look at the board's flash that
// writes nothing): its registers, and the last erase and the last flash word written.
struct Diag {
	bool writes;    // kWrites: this build writes bank 2
	uint32_t cr2;   // FLASH_CR2 (bit 0 LOCK)
	uint32_t sr2;   // FLASH_SR2 (bit 0 BSY, 2 QW; the error flags from bit 17)
	uint32_t optsr; // FLASH_OPTSR_CUR (bit 31 SWAP_BANK_OPT; bits 8..15 RDP)
	uint32_t wpsn2; // FLASH_WPSN_CUR2 (bit n 0: sector n write protected)
	uint32_t prar2; // FLASH_PRAR_CUR2 (the PCROP area; start > end: none)
	uint32_t scar2; // FLASH_SCAR_CUR2 (the secure-only area; start > end: none)
	LastOp erase, program;
};
void diag(Diag* d);

} // namespace bank2
