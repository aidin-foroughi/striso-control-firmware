// The preset store's flash on the board (preset_flash.h): flash bank 2's sectors 0 and 1,
// 0x08100000..0x0813ffff. ld/STM32H743xI_uf2.ld keeps the application in bank 1, so writing here
// never stalls the code that runs (a bank being written can't be read; the other can).
//
// THIS IS THE ONLY FLASH THE APPLICATION WRITES, and only with STRISO_PRESET_STORE (off by
// default; doc/preset_store.md has the hardware test plan). Without it every function here returns
// false and touches no flash register. With it:
//   - an address is checked against the two sectors before anything is done; the sector number
//     written to the controller is 0 or 1 of bank 2 (CR2), never bank 1's registers;
//   - an erase is one sector erase (SER), never a bank or mass erase; the option bytes are not
//     touched;
//   - a read is done with bus faults ignored (as config_flash.cpp reads the config sector): a word
//     left half written by a power loss has an ECC double error, which reads as "false" here.
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "preset_flash.h"

namespace {

constexpr uint32_t kBase = 0x08100000; // bank 2, sector 0
constexpr uint32_t kDevspec = 0x081e0000;
static_assert(kBase + 2 * PresetFlash::kSectorBytes <= kDevspec, "the presets are below the device data (bank 2 sector 7)");
static_assert(PresetFlash::kSectorBytes == 0x20000, "an H743 sector");

[[maybe_unused]] bool in_range(int s, uint32_t off, uint32_t n) {
	return (s == 0 || s == 1) && off <= PresetFlash::kSectorBytes && n <= PresetFlash::kSectorBytes - off;
}
[[maybe_unused]] uint32_t address(int s, uint32_t off) { return kBase + static_cast<uint32_t>(s) * PresetFlash::kSectorBytes + off; }

#if defined(STRISO_PRESET_STORE) && STRISO_PRESET_STORE
constexpr uint32_t kErrors = FLASH_SR_WRPERR | FLASH_SR_PGSERR | FLASH_SR_STRBERR | FLASH_SR_INCERR | FLASH_SR_OPERR;
constexpr uint32_t kClearAll = FLASH_CCR_CLR_EOP | FLASH_CCR_CLR_WRPERR | FLASH_CCR_CLR_PGSERR | FLASH_CCR_CLR_STRBERR |
    FLASH_CCR_CLR_INCERR | FLASH_CCR_CLR_OPERR | FLASH_CCR_CLR_RDPERR | FLASH_CCR_CLR_RDSERR | FLASH_CCR_CLR_SNECCERR |
    FLASH_CCR_CLR_DBECCERR | FLASH_CCR_CLR_CRCEND | FLASH_CCR_CLR_CRCRDERR;

bool unlock() {
	if ((FLASH->CR2 & FLASH_CR_LOCK) != 0) {
		FLASH->KEYR2 = 0x45670123u;
		FLASH->KEYR2 = 0xCDEF89ABu;
	}
	return (FLASH->CR2 & FLASH_CR_LOCK) == 0;
}
void lock() { FLASH->CR2 = FLASH->CR2 | FLASH_CR_LOCK; }

// bank 2 idle; sleep: between polls (an erase takes seconds)
void wait_idle(bool sleep) {
	while ((FLASH->SR2 & (FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE)) != 0) {
		if (sleep) chThdSleepMilliseconds(1);
	}
}
#endif

} // namespace

#if defined(STRISO_PRESET_STORE) && STRISO_PRESET_STORE

bool PresetFlash::read(int s, uint32_t off, void* dst, uint32_t n) {
	if (!in_range(s, off, n)) return false;
	// a fixed flash address (integer to pointer)
	const volatile uint8_t* src = reinterpret_cast<const volatile uint8_t*>(address(s, off)); // NOLINT(performance-no-int-to-ptr)
	uint8_t* d = static_cast<uint8_t*>(dst);
	FLASH->CCR2 = FLASH_CCR_CLR_DBECCERR | FLASH_CCR_CLR_SNECCERR;
	__set_FAULTMASK(1);
	SCB->CCR |= SCB_CCR_BFHFNMIGN_Msk;
	__DSB();
	__ISB();
	for (uint32_t i = 0; i < n; i++) d[i] = src[i];
	__DSB();
	SCB->CCR &= ~SCB_CCR_BFHFNMIGN_Msk;
	__DSB();
	__ISB();
	__set_FAULTMASK(0);
	const bool ok = (FLASH->SR2 & FLASH_SR_DBECCERR) == 0;
	FLASH->CCR2 = FLASH_CCR_CLR_DBECCERR | FLASH_CCR_CLR_SNECCERR;
	return ok;
}

bool PresetFlash::erase(int s) {
	if (!in_range(s, 0, kSectorBytes) || !unlock()) return false;
	wait_idle(false);
	FLASH->CCR2 = kClearAll;
	// one sector of bank 2, 32-bit parallelism (any supply voltage)
	FLASH->CR2 = (FLASH->CR2 & ~(FLASH_CR_PSIZE | FLASH_CR_SNB | FLASH_CR_BER)) | FLASH_CR_PSIZE_1 |
	    (static_cast<uint32_t>(s) << FLASH_CR_SNB_Pos) | FLASH_CR_SER;
	FLASH->CR2 = FLASH->CR2 | FLASH_CR_START;
	__DSB();
	wait_idle(true);
	const bool ok = (FLASH->SR2 & kErrors) == 0;
	FLASH->CR2 = FLASH->CR2 & ~(FLASH_CR_SER | FLASH_CR_SNB);
	FLASH->CCR2 = kClearAll;
	lock();
	SCB_InvalidateDCache_by_Addr(reinterpret_cast<uint32_t*>(address(s, 0)), static_cast<int32_t>(kSectorBytes)); // NOLINT(performance-no-int-to-ptr)
	return ok;
}

bool PresetFlash::program(int s, uint32_t off, const void* word) {
	if (!in_range(s, off, 32) || off % 32 != 0 || !unlock()) return false;
	uint32_t w[8];
	std::memcpy(w, word, sizeof w);
	wait_idle(false);
	FLASH->CCR2 = kClearAll;
	FLASH->CR2 = (FLASH->CR2 & ~FLASH_CR_PSIZE) | FLASH_CR_PSIZE_1 | FLASH_CR_PG;
	__ISB();
	__DSB();
	volatile uint32_t* dst = reinterpret_cast<volatile uint32_t*>(address(s, off)); // NOLINT(performance-no-int-to-ptr)
	chSysLock();                                                                    // (the flash word's eight writes together)
	for (int k = 0; k < 8; k++) dst[k] = w[k];
	__DSB();
	chSysUnlock();
	wait_idle(false);
	const bool ok = (FLASH->SR2 & kErrors) == 0;
	FLASH->CR2 = FLASH->CR2 & ~FLASH_CR_PG;
	FLASH->CCR2 = kClearAll;
	lock();
	SCB_InvalidateDCache_by_Addr(reinterpret_cast<uint32_t*>(address(s, off)), 32); // NOLINT(performance-no-int-to-ptr)
	return ok;
}

#else

bool PresetFlash::read(int, uint32_t, void*, uint32_t) { return false; }
bool PresetFlash::erase(int) { return false; }
bool PresetFlash::program(int, uint32_t, const void*) { return false; }

#endif
