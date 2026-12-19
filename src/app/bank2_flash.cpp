// Flash bank 2 on the board (bank2_flash.h). THE ONLY FLASH THE APPLICATION WRITES, and only with
// STRISO_BANK2_WRITES (off by default; doc/preset_store.md has the guarded hardware test plan).
// Without it erase() and program() return off and touch no flash register. With it:
//   - a sector is a bank2::Sector (0..6 of bank 2, never 7: the devspec), and an offset is checked
//     against it before anything is done;
//   - only bank 2's registers are used (KEYR2, CR2, SR2, CCR2): bank 1 can't be reached;
//   - an erase is one sector erase (SER), never a bank or mass erase; the option bytes are not
//     touched, only read: a write is refused with the banks swapped or the sector write protected;
//   - a wait for the controller is bounded (kEraseTimeoutMs, kProgramTimeoutMs): a controller that
//     stays busy fails the write, it doesn't hang the board;
//   - the last write's outcome is kept for diag() (the console's Stcb).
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

// the last erase() and program() that reached their checks (diag(): the registers are read fresh)
LastOp last_erase{}, last_program{};

[[maybe_unused]] LastOp& start(LastOp& op, Sector s, uint32_t off) {
	op.count++;
	op.sector = static_cast<uint8_t>(s);
	op.offset = off;
	op.status = Status::ok;
	op.why = "running";
	op.sr2_end = 0;
	op.ms = 0;
	return op;
}

[[maybe_unused]] Status finish(LastOp& op, Status st, const char* why, systime_t t0, uint32_t sr2) {
	op.status = st;
	op.why = why;
	op.sr2_end = sr2;
	op.ms = static_cast<uint32_t>(TIME_I2MS(chVTTimeElapsedSinceX(t0)));
	if (st != Status::ok) op.failures++;
	return st;
}

#if defined(STRISO_BANK2_WRITES) && STRISO_BANK2_WRITES
constexpr uint32_t kErrors = FLASH_SR_WRPERR | FLASH_SR_PGSERR | FLASH_SR_STRBERR | FLASH_SR_INCERR | FLASH_SR_OPERR;
constexpr uint32_t kBusy = FLASH_SR_BSY | FLASH_SR_QW | FLASH_SR_WBNE;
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

// Why a write to sector s may not start (nullptr: it may). Read only: the option bytes' current
// values and bank 2's status, nothing is changed.
const char* refused(Sector s) {
	if ((FLASH->OPTSR_CUR & FLASH_OPTSR_SWAP_BANK_OPT) != 0) return "banks swapped";
	if ((FLASH->WPSN_CUR2 & (1u << static_cast<uint32_t>(s))) == 0) return "write protected";
	if ((FLASH->SR2 & kBusy) != 0) return "busy";
	return nullptr;
}

// bank 2 idle within ms; sleep: between polls (an erase takes seconds), else spinning (a word's
// programming, well under a millisecond). false: still busy
bool wait_idle(uint32_t ms, bool sleep) {
	const systime_t t0 = chVTGetSystemTimeX();
	while ((FLASH->SR2 & kBusy) != 0) {
		if (chVTTimeElapsedSinceX(t0) > TIME_MS2I(ms)) return (FLASH->SR2 & kBusy) == 0;
		if (sleep) chThdSleepMilliseconds(1);
	}
	return true;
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
	const systime_t t0 = chVTGetSystemTimeX();
	LastOp& op = start(last_erase, s, 0);
	if (const char* why = refused(s)) return finish(op, Status::flash, why, t0, FLASH->SR2);
	if (!unlock()) return finish(op, Status::flash, "locked", t0, FLASH->SR2);
	FLASH->CCR2 = kClearAll;
	// one sector of bank 2, 32-bit parallelism (any supply voltage)
	FLASH->CR2 = (FLASH->CR2 & ~(FLASH_CR_PSIZE | FLASH_CR_SNB | FLASH_CR_BER)) | FLASH_CR_PSIZE_1 |
	    (static_cast<uint32_t>(s) << FLASH_CR_SNB_Pos) | FLASH_CR_SER;
	FLASH->CR2 = FLASH->CR2 | FLASH_CR_START;
	__DSB();
	const bool idle = wait_idle(kEraseTimeoutMs, true);
	const uint32_t sr2 = FLASH->SR2;
	const bool ok = idle && (sr2 & kErrors) == 0;
	if (idle) { // (busy: CR2 is left as it is; refused() keeps every later write off until it's idle)
		FLASH->CR2 = FLASH->CR2 & ~(FLASH_CR_SER | FLASH_CR_SNB);
		FLASH->CCR2 = kClearAll;
		lock();
	}
	caches(s, 0, kSectorBytes);
	return finish(op, ok ? Status::ok : Status::flash, !idle ? "busy" : ok ? "ok" :
	                                                                         "error",
	    t0, sr2);
}

Status program(Sector s, uint32_t off, const uint8_t (&word)[kWord]) {
	if (!in_range(s, off, kWord) || off % kWord != 0) return Status::range;
	const systime_t t0 = chVTGetSystemTimeX();
	LastOp& op = start(last_program, s, off);
	if (const char* why = refused(s)) return finish(op, Status::flash, why, t0, FLASH->SR2);
	if (!unlock()) return finish(op, Status::flash, "locked", t0, FLASH->SR2);
	uint32_t w[kWord / 4];
	std::memcpy(w, word, sizeof w);
	FLASH->CCR2 = kClearAll;
	FLASH->CR2 = (FLASH->CR2 & ~FLASH_CR_PSIZE) | FLASH_CR_PSIZE_1 | FLASH_CR_PG;
	__ISB();
	__DSB();
	volatile uint32_t* dst = at<volatile uint32_t>(s, off);
	chSysLock(); // (the flash word's eight writes together)
	for (int k = 0; k < 8; k++) dst[k] = w[k];
	__DSB();
	chSysUnlock();
	const bool idle = wait_idle(kProgramTimeoutMs, false);
	const uint32_t sr2 = FLASH->SR2;
	const bool ok = idle && (sr2 & kErrors) == 0;
	if (idle) {
		FLASH->CR2 = FLASH->CR2 & ~FLASH_CR_PG;
		FLASH->CCR2 = kClearAll;
		lock();
	}
	caches(s, off, kWord);
	return finish(op, ok ? Status::ok : Status::flash, !idle ? "busy" : ok ? "ok" :
	                                                                         "error",
	    t0, sr2);
}

#else

Status erase(Sector) { return Status::off; }
Status program(Sector, uint32_t, const uint8_t (&)[kWord]) { return Status::off; }

#endif

void diag(Diag* d) {
	*d = Diag{};
	d->erase = last_erase;
	d->program = last_program;
	d->writes = kWrites;
	d->cr2 = FLASH->CR2;
	d->sr2 = FLASH->SR2;
	d->optsr = FLASH->OPTSR_CUR;
	d->wpsn2 = FLASH->WPSN_CUR2;
	d->prar2 = FLASH->PRAR_CUR2;
	d->scar2 = FLASH->SCAR_CUR2;
}

} // namespace bank2
