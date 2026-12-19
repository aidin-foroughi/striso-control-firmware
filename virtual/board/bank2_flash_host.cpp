// Flash bank 2 on the virtual board (bank2_flash.h): the front's sv_shared, which a reset leaves
// alone, with the board's rules. A flash word is programmed once between erases: a second write
// leaves it unreadable, as ECC would. A word a power cut left half written reads as Status::ecc.
// Every erase and word write is counted per sector (SV_TEST_FLASH_ERASES / _WRITES: the tests
// assert where the writes went). SV_TEST_FLASH_CUT makes the power fail at a chosen write: the
// word or the erase is left half done, then the board resets (NVIC_SystemReset). Writes are on:
// the virtual board is what STRISO_BANK2_WRITES builds. An erase takes the board's longest
// (kEraseMsMax, 2.2 s; SV_TEST_FLASH_ERASE_MS): the calling thread sleeps through it, as on the board. diag() answers as the
// board's controller does when nothing is protected or swapped.
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "bank2_flash.h"
#include "fw_api.h"
#include "sv_host.h"

namespace bank2 {

namespace {

static_assert(kSectors * kSectorBytes == SV_BANK2_SIZE);

bool in_range(Sector s, uint32_t off, uint32_t n) {
	return static_cast<int>(s) < kSectors && off <= kSectorBytes && n <= kSectorBytes - off;
}
uint32_t pos(Sector s, uint32_t off) { return static_cast<uint32_t>(s) * kSectorBytes + off; }
uint8_t* at(Sector s, uint32_t off) { return svh_shared->bank2 + pos(s, off); }
uint8_t& bad(Sector s, uint32_t off) { return svh_shared->bank2_bad[pos(s, off) / kWord]; }

// a deterministic stream of bytes for what a cut leaves behind
uint32_t noise_state = 0x9e3779b9u;
uint8_t noise() {
	noise_state ^= noise_state << 13;
	noise_state ^= noise_state >> 17;
	noise_state ^= noise_state << 5;
	return static_cast<uint8_t>(noise_state);
}

// this write is the one the power fails at
bool cut_now() {
	svh_shared->flash_ops++;
	if (svh_shared->flash_cut <= 0) return false;
	return --svh_shared->flash_cut == 0;
}

// the last erase() and program() (diag())
LastOp last_erase{}, last_program{};
LastOp& start(LastOp& op, Sector s, uint32_t off) {
	op.count++;
	op.sector = static_cast<uint8_t>(s);
	op.offset = off;
	return op;
}
Status finish(LastOp& op, Status st, uint32_t ms) {
	op.status = st;
	op.why = st == Status::ok ? "ok" : "error";
	op.sr2_end = st == Status::ok ? 0 : 1u << 18; // (PGSERR: a word written twice)
	op.ms = ms;
	if (st != Status::ok) op.failures++;
	return st;
}

[[noreturn]] void power_lost() {
	NVIC_SystemReset();
	for (;;) {
	}
}

} // namespace

Status read(Sector s, uint32_t off, void* dst, uint32_t n) {
	if (!in_range(s, off, n)) return Status::range;
	for (uint32_t w = off / kWord * kWord; w < off + n; w += kWord)
		if (bad(s, w)) return Status::ecc;
	std::memcpy(dst, at(s, off), n);
	return Status::ok;
}

Status blank(Sector s, bool* erased) {
	*erased = false;
	if (!in_range(s, 0, kSectorBytes)) return Status::range;
	for (uint32_t off = 0; off < kSectorBytes; off += kWord) {
		if (bad(s, off)) return Status::ecc;
		for (uint32_t i = 0; i < kWord; i++)
			if (at(s, off)[i] != 0xff) return Status::ok;
	}
	*erased = true;
	return Status::ok;
}

Status erase(Sector s) {
	if (!in_range(s, 0, kSectorBytes)) return Status::range;
	LastOp& op = start(last_erase, s, 0);
	const uint32_t ms = static_cast<uint32_t>(svh_shared->erase_ms); // (the board's longest erase: sv_create's)
	if (ms) chThdSleepMilliseconds(ms);
	svh_shared->bank2_erases[static_cast<int>(s)]++;
	if (cut_now()) {
		// half erased: some words erased, the others unreadable
		for (uint32_t w = 0; w < kSectorBytes; w += kWord) {
			if (noise() & 1) {
				std::memset(at(s, w), 0xff, kWord);
				bad(s, w) = 0;
			} else {
				bad(s, w) = 1;
			}
		}
		power_lost();
	}
	std::memset(at(s, 0), 0xff, kSectorBytes);
	std::memset(&bad(s, 0), 0, kSectorBytes / kWord);
	return finish(op, Status::ok, ms);
}

Status program(Sector s, uint32_t off, const uint8_t (&word)[kWord]) {
	if (!in_range(s, off, kWord) || off % kWord != 0) return Status::range;
	LastOp& op = start(last_program, s, off);
	svh_shared->bank2_writes[static_cast<int>(s)]++;
	uint8_t* p = at(s, off);
	if (cut_now()) {
		// half written: some of its bytes, and it reads or doesn't
		for (uint32_t i = 0; i < kWord; i++)
			if (noise() & 1) p[i] &= word[i];
		bad(s, off) = noise() & 1;
		power_lost();
	}
	bool erased = !bad(s, off);
	for (uint32_t i = 0; i < kWord; i++) erased = erased && p[i] == 0xff;
	if (!erased) {
		bad(s, off) = 1; // (written twice: its ECC no longer matches)
		return finish(op, Status::flash, 0);
	}
	std::memcpy(p, word, kWord);
	return finish(op, Status::ok, 0);
}

// the board's registers as its controller shows them, locked and idle: no bank swap, no sector
// write protected, no PCROP or secure area (start > end)
void diag(Diag* d) {
	*d = Diag{};
	d->erase = last_erase;
	d->program = last_program;
	d->writes = true;
	d->cr2 = 0x00000021; // LOCK, PSIZE x32: as the driver leaves it after a write
	d->sr2 = 0;
	d->optsr = 0;
	d->wpsn2 = 0xff;
	d->prar2 = 0xff;
	d->scar2 = 0xff;
}

} // namespace bank2
