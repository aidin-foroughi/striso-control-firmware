// Reading flash that a power loss may have left half written, on the board: the config sector
// (bank 1, config_flash.cpp) and bank 2 (bank2_flash.cpp), the one way for both.
//
// A flash word (32 bytes, programmed with its ECC) that a write didn't finish has an ECC double
// error, and a plain load of it is a bus fault. guarded_read copies the bytes with bus faults
// ignored (FAULTMASK and SCB BFHFNMIGN: a faulting load gives garbage instead of faulting) and
// tells a double error by the bank's own flag (its SR's DBECCERR, cleared through its CCR before
// and after). FAULTMASK holds off every interrupt (the codec's, USB's), so it is set for one flash
// word's loads at a time, never for the whole read: a 43 KB slot read (module_store.cpp) keeps
// the interrupts' latency at one word's.
#pragma once

#include <cstdint>

#include "hal.h"

namespace flash {

inline constexpr uint32_t kWord = 32; // a flash word: the unit of ECC

// n bytes at address from into dst; Reg: the bank's FLASH->SR1 and CCR1, or SR2 and CCR2. false:
// a flash word there has an ECC double error (dst holds garbage for it)
template <class Reg> [[nodiscard]] bool guarded_read(uintptr_t from, void* dst, uint32_t n, Reg& sr, Reg& ccr) {
	const volatile uint8_t* src = reinterpret_cast<const volatile uint8_t*>(from); // NOLINT(performance-no-int-to-ptr)
	uint8_t* d = static_cast<uint8_t*>(dst);
	ccr = FLASH_CCR_CLR_DBECCERR | FLASH_CCR_CLR_SNECCERR;
	for (uint32_t i = 0; i < n;) {
		const uint32_t word_end = i + kWord - static_cast<uint32_t>((from + i) % kWord);
		const uint32_t end = word_end < n ? word_end : n;
		__set_FAULTMASK(1);
		SCB->CCR |= SCB_CCR_BFHFNMIGN_Msk;
		__DSB();
		__ISB();
		for (; i < end; i++) d[i] = src[i];
		__DSB();
		SCB->CCR &= ~SCB_CCR_BFHFNMIGN_Msk;
		__DSB();
		__ISB();
		__set_FAULTMASK(0);
	}
	const bool ok = (sr & FLASH_SR_DBECCERR) == 0;
	ccr = FLASH_CCR_CLR_DBECCERR | FLASH_CCR_CLR_SNECCERR;
	return ok;
}

} // namespace flash
