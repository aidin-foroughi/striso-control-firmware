// A model of the STM32H743's flash controller, for src/app/bank2_flash.cpp on the PC (tests/bank2):
// the registers the driver uses, as RM0433 describes them, each access checked; the flash itself
// at its address (0x08100000, mapped by the test), its writes checked against what the controller
// allows; and the clock, so that an erase takes as long as on the board (1.1 to 2.2 s, x32).
//
// What the model holds against the driver (a violation fails the test that caused it):
//   - a write to a bank-1 register (KEYR1, CR1, CCR1) or the option registers (OPTKEYR, OPTCR);
//   - a wrong key sequence in KEYR2 (on the board a bus error, bank 2 locked until a reset);
//   - CR2 written while bank 2 is busy, with PG and SER or BER at once (a program and an erase),
//     or with BER (a bank erase) at START;
//   - an erase of sector 7 (the devspec);
//   - a flash write without PG set and bank 2 unlocked, or outside sectors 0-6, or of a flash
//     word that wasn't erased, or of more than one flash word at a time.
// The controller's own answers: a sector write protected (WPSN2 bit 0) fails its erase or write
// with WRPERR, and a test can make the next erase fail with an error flag, or never finish.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fm {

enum RegId : uint8_t { KEYR1,
	CR1,
	SR1,
	CCR1,
	OPTKEYR,
	OPTCR,
	OPTSR_CUR,
	KEYR2,
	CR2,
	SR2,
	CCR2,
	PRAR_CUR2,
	SCAR_CUR2,
	WPSN_CUR2,
	kRegs };

uint32_t read(RegId r);
void write(RegId r, uint32_t v);

// a register: reads and writes go to the model
struct Reg {
	RegId id;
	operator uint32_t() const { return read(id); } // NOLINT(google-explicit-constructor)
	Reg& operator=(uint32_t v) {
		write(id, v);
		return *this;
	}
	Reg& operator=(const Reg& r) { // (one register's value into another: a read, then a write)
		write(id, read(r.id));
		return *this;
	}
	Reg(const Reg&) = delete;
	explicit Reg(RegId r) :
	    id(r) {}
};

constexpr uint32_t kBank2 = 0x08100000, kBank2Bytes = 0x100000, kSectorBytes = 0x20000, kWord = 32;

struct Options {
	uint32_t erase_us = 2200000;   // a sector erase (x32 at most: 2.2 s)
	uint32_t program_us = 130;     // a flash word
	uint32_t wpsn2 = 0xff;         // no sector write protected
	uint32_t optsr = 0;            // no bank swap
	uint32_t fail_erase_with = 0;  // an SR2 error flag the next erase ends with (nothing erased)
	bool erase_never_ends = false; // the next erase stays busy
};

// the model at power on: bank 2 locked and idle, the flash as it is in memory now
void reset(const Options& o = {});
// the flash's contents as the controller holds them (after the last completed write)
const std::vector<uint8_t>& shadow();
// what the driver did that the controller doesn't allow (empty: nothing)
const std::vector<std::string>& violations();
// the register writes so far, in order ("CR2=00000025", ...)
const std::vector<std::string>& log();
// the clock: microseconds since reset
uint64_t now_us();
void advance_us(uint64_t us);
// the pending erase that never ends, ended now (as after a long wait)
void finish_busy();
// cache maintenance the driver asked for
struct Caches {
	int icache = 0;
	uint32_t dcache_from = 0, dcache_bytes = 0;
};
const Caches& caches();
void dcache_invalidate(uintptr_t addr, int32_t bytes);
void icache_invalidate();

} // namespace fm
