// Flash bank 2 on the board (bank2_flash.h). THE ONLY FLASH THE APPLICATION WRITES, and only with
// STRISO_BANK2_WRITES (off by default; doc/preset_store.md has the guarded hardware test plan).
// Without it erase() and program() return off and touch no flash register. With it:
//   - a sector is a bank2::Sector (0..6 of bank 2, never 7: the devspec), and an offset is checked
//     against it before anything is done;
//   - only bank 2's registers are used (KEYR2, CR2, SR2, CCR2): bank 1 can't be reached;
//   - an erase is one sector erase (SER), never a bank or mass erase; the option bytes are not
//     touched.
// Reads, in both builds, ignore bus faults (as config_flash.cpp reads the config sector): a word
// a power loss left half written has an ECC double error, which reads as Status::ecc here.
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "bank2_flash.h"

namespace bank2 {

namespace {

static_assert(kSectorBytes == 0x20000, "an H743 sector");

[[nodiscard]] bool in_range(Sector s, uint32_t off, uint32_t n) {
	return static_cast<int>(s) < kSectors && off <= kSectorBytes && n <= kSectorBytes - off;
}

// a fixed flash address (integer to pointer)
template <class T> T* at(Sector s, uint32_t off) {
	return reinterpret_cast<T*>(address(s) + off); // NOLINT(performance-no-int-to-ptr)
}

#if defined(STRISO_BANK2_WRITES) && STRISO_BANK2_WRITES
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

// the caches after a change of flash: the data over the range, all instructions (a module runs
// in place)
void caches(Sector s, uint32_t off, uint32_t n) {
	SCB_InvalidateDCache_by_Addr(at<uint32_t>(s, off), static_cast<int32_t>(n));
	SCB_InvalidateICache();
}
#endif

} // namespace

Status read(Sector s, uint32_t off, void* dst, uint32_t n) {
	if (!in_range(s, off, n)) return Status::range;
	const volatile uint8_t* src = at<const volatile uint8_t>(s, off);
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
	return ok ? Status::ok : Status::ecc;
}

Status blank(Sector s, bool* erased) {
	*erased = false;
	uint8_t w[kWord];
	for (uint32_t off = 0; off < kSectorBytes; off += kWord) {
		const Status st = read(s, off, w, kWord);
		if (st != Status::ok) return st;
		for (const uint8_t b : w)
			if (b != 0xff) return Status::ok;
	}
	*erased = true;
	return Status::ok;
}

#if defined(STRISO_BANK2_WRITES) && STRISO_BANK2_WRITES

Status erase(Sector s) {
	if (!in_range(s, 0, kSectorBytes)) return Status::range;
	if (!unlock()) return Status::flash;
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
	caches(s, 0, kSectorBytes);
	return ok ? Status::ok : Status::flash;
}

Status program(Sector s, uint32_t off, const uint8_t (&word)[kWord]) {
	if (!in_range(s, off, kWord) || off % kWord != 0) return Status::range;
	if (!unlock()) return Status::flash;
	uint32_t w[kWord / 4];
	std::memcpy(w, word, sizeof w);
	wait_idle(false);
	FLASH->CCR2 = kClearAll;
	FLASH->CR2 = (FLASH->CR2 & ~FLASH_CR_PSIZE) | FLASH_CR_PSIZE_1 | FLASH_CR_PG;
	__ISB();
	__DSB();
	volatile uint32_t* dst = at<volatile uint32_t>(s, off);
	chSysLock(); // (the flash word's eight writes together)
	for (int k = 0; k < 8; k++) dst[k] = w[k];
	__DSB();
	chSysUnlock();
	wait_idle(false);
	const bool ok = (FLASH->SR2 & kErrors) == 0;
	FLASH->CR2 = FLASH->CR2 & ~FLASH_CR_PG;
	FLASH->CCR2 = kClearAll;
	lock();
	caches(s, off, kWord);
	return ok ? Status::ok : Status::flash;
}

#else

Status erase(Sector) { return Status::off; }
Status program(Sector, uint32_t, const uint8_t (&)[kWord]) { return Status::off; }

#endif

} // namespace bank2
