// src/app/bank2_flash.cpp, the board's bank-2 flash driver, against a model of the H743's flash
// controller (flash_model.hpp): every register access and flash write checked as RM0433 has them,
// the erase's time the board's (2.2 s at most), and the controller's refusals. The driver had run
// only on the virtual board (which has its own bank2_flash_host.cpp) before the first install on
// the board; this is its register sequence, its waits and its refusals on the PC.
//
// Built twice: with STRISO_BANK2_WRITES (bank2.*) and without it (bank2_off.*: no write reaches a
// register).
#include <cstring>
#include <string>
#include <vector>

#include "bank2_flash.h"
#include "doctest/doctest.h"
#include "flash_model.hpp"
#include "hal.h"

namespace {

using bank2::Sector;
using bank2::Status;

[[maybe_unused]] const uint8_t* flash_at(Sector s, uint32_t off) {
	return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(bank2::address(s) + off)); // NOLINT(performance-no-int-to-ptr)
}

[[maybe_unused]] bool all_ff(const uint8_t* p, uint32_t n) {
	for (uint32_t i = 0; i < n; i++)
		if (p[i] != 0xff) return false;
	return true;
}

std::string joined(const std::vector<std::string>& v) {
	std::string s;
	for (const auto& x : v) s += x + "\n";
	return s;
}

bank2::Diag diag() {
	bank2::Diag d{};
	bank2::diag(&d);
	return d;
}

constexpr uint32_t kLock = 1u << 0, kPg = 1u << 1, kSer = 1u << 2, kSnb = 7u << 8, kWrperr = 1u << 17, kPgserr = 1u << 18;

} // namespace

#if defined(STRISO_BANK2_WRITES) && STRISO_BANK2_WRITES

TEST_CASE("bank2 erase: one sector of bank 2, unlocked and locked again, in the H743's 2.2 s, the caches after") {
	fm::reset();
	const std::vector<uint8_t> before = fm::shadow();
	const uint32_t at = static_cast<uint32_t>(Sector::module_2) * bank2::kSectorBytes;
	REQUIRE_FALSE(all_ff(before.data() + at, bank2::kSectorBytes));
	const uint64_t t0 = fm::now_us();
	CHECK(bank2::erase(Sector::module_2) == Status::ok);
	INFO(joined(fm::log()));
	CHECK(fm::violations().empty());
	CHECK(joined(fm::violations()) == "");
	const uint64_t took = fm::now_us() - t0;
	CHECK(took >= 2200000);
	CHECK(took < 2210000); // (polled every millisecond)
	// sector 2 erased, every other byte of bank 2 (sector 7, the devspec, too) as it was
	CHECK(all_ff(fm::shadow().data() + at, bank2::kSectorBytes));
	CHECK(std::memcmp(fm::shadow().data(), before.data(), at) == 0);
	CHECK(std::memcmp(fm::shadow().data() + at + bank2::kSectorBytes, before.data() + at + bank2::kSectorBytes,
	          fm::kBank2Bytes - at - bank2::kSectorBytes) == 0);
	// the controller as it was: locked, SER and the sector number cleared; the caches over it
	const bank2::Diag d = diag();
	CHECK((d.cr2 & kLock) != 0);
	CHECK((d.cr2 & (kSer | kSnb | kPg)) == 0);
	CHECK(fm::caches().icache == 1);
	CHECK(fm::caches().dcache_from == bank2::address(Sector::module_2));
	CHECK(fm::caches().dcache_bytes == bank2::kSectorBytes);
	// and what Stcb reports of it
	CHECK(d.writes);
	CHECK(d.erase.count >= 1);
	CHECK(d.erase.sector == 2);
	CHECK(d.erase.status == Status::ok);
	CHECK(std::string(d.erase.why) == "ok");
	CHECK(d.erase.ms >= 2200);
	CHECK(d.erase.ms <= 2210);
	CHECK((d.erase.sr2_end & (kWrperr | kPgserr)) == 0);
}

TEST_CASE("bank2 program: one flash word onto erased flash, then refused over it as the controller would fail it") {
	fm::reset();
	REQUIRE(bank2::erase(Sector::module_3) == Status::ok); // (erased already in the model's flash: erased again)
	uint8_t w[bank2::kWord];
	for (uint32_t i = 0; i < bank2::kWord; i++) w[i] = static_cast<uint8_t>(0xa0 + i);
	const auto erases = diag().erase.count, programs = diag().program.count;
	const int icache = fm::caches().icache;
	CHECK(bank2::program(Sector::module_3, 0x40, w) == Status::ok);
	INFO(joined(fm::log()));
	CHECK(joined(fm::violations()) == "");
	const uint32_t at = static_cast<uint32_t>(Sector::module_3) * bank2::kSectorBytes + 0x40;
	CHECK(std::memcmp(fm::shadow().data() + at, w, sizeof w) == 0);
	CHECK(std::memcmp(flash_at(Sector::module_3, 0x40), w, sizeof w) == 0);
	CHECK((diag().cr2 & (kLock | kPg)) == kLock);
	CHECK(diag().program.count == programs + 1);
	CHECK(diag().erase.count == erases);
	// read back through the driver
	uint8_t r[bank2::kWord];
	CHECK(bank2::read(Sector::module_3, 0x40, r, sizeof r) == Status::ok);
	CHECK(std::memcmp(r, w, sizeof w) == 0);
	// the data cache over the word, the instruction cache not (only an erase needs it)
	CHECK(fm::caches().icache == icache);
	CHECK(fm::caches().dcache_from == bank2::address(Sector::module_3) + 0x40);
	CHECK(fm::caches().dcache_bytes == bank2::kWord);
}

TEST_CASE("bank2 writes are refused before any register is written: a sector write protected, the banks swapped") {
	uint8_t w[bank2::kWord];
	std::memset(w, 0x55, sizeof w);
	SUBCASE("sector 4 write protected (WPSN2 bit 4 clear)") {
		fm::Options o;
		o.wpsn2 = 0xff & ~(1u << 4);
		fm::reset(o);
		const std::vector<uint8_t> before = fm::shadow();
		const auto failures = diag().erase.failures + diag().program.failures;
		CHECK(bank2::erase(Sector::module_4) == Status::flash);
		CHECK(std::string(diag().erase.why) == "write protected");
		CHECK(bank2::program(Sector::module_4, 0, w) == Status::flash);
		CHECK(std::string(diag().program.why) == "write protected");
		CHECK(diag().erase.failures + diag().program.failures == failures + 2);
		CHECK(fm::log().empty()); // (not even unlocked)
		CHECK(fm::shadow() == before);
		// the others aren't
		CHECK(bank2::erase(Sector::module_5) == Status::ok);
		CHECK(joined(fm::violations()) == "");
	}
	SUBCASE("the banks swapped (OPTSR SWAP_BANK_OPT): bank 2's registers would reach the code's bank") {
		fm::Options o;
		o.optsr = 1u << 31;
		fm::reset(o);
		const std::vector<uint8_t> before = fm::shadow();
		CHECK(bank2::erase(Sector::module_2) == Status::flash);
		CHECK(std::string(diag().erase.why) == "banks swapped");
		CHECK(bank2::program(Sector::presets_a, 0, w) == Status::flash);
		CHECK(fm::log().empty());
		CHECK(fm::shadow() == before);
	}
}

TEST_CASE("bank2 erase: the controller's error flag fails it, reported with SR2, the flags cleared and locked after") {
	fm::Options o;
	o.fail_erase_with = kPgserr;
	fm::reset(o);
	const std::vector<uint8_t> before = fm::shadow();
	CHECK(bank2::erase(Sector::module_6) == Status::flash);
	const bank2::Diag d = diag();
	CHECK(std::string(d.erase.why) == "error");
	CHECK((d.erase.sr2_end & kPgserr) != 0);
	CHECK((d.sr2 & kPgserr) == 0); // (cleared after)
	CHECK((d.cr2 & (kLock | kSer | kSnb)) == kLock);
	CHECK(fm::shadow() == before);
	CHECK(joined(fm::violations()) == "");
	// the next one works
	CHECK(bank2::erase(Sector::module_6) == Status::ok);
}

TEST_CASE("bank2 erase: a controller that stays busy fails it after kEraseTimeoutMs, and every write after is refused until it's idle") {
	fm::Options o;
	o.erase_never_ends = true;
	fm::reset(o);
	const uint64_t t0 = fm::now_us();
	CHECK(bank2::erase(Sector::module_2) == Status::flash);
	CHECK(std::string(diag().erase.why) == "busy");
	const uint64_t took = fm::now_us() - t0;
	CHECK(took >= 1000ull * bank2::kEraseTimeoutMs);
	CHECK(took < 1000ull * (bank2::kEraseTimeoutMs + 10));
	uint8_t w[bank2::kWord];
	std::memset(w, 0, sizeof w);
	const size_t writes = fm::log().size();
	CHECK(bank2::program(Sector::module_3, 0, w) == Status::flash);
	CHECK(std::string(diag().program.why) == "busy");
	CHECK(bank2::erase(Sector::module_3) == Status::flash);
	CHECK(fm::log().size() == writes);     // (refused before any register)
	CHECK(joined(fm::violations()) == ""); // (CR2 was not touched while it was busy)
	fm::finish_busy();
	CHECK(bank2::erase(Sector::module_3) == Status::ok);
	CHECK(bank2::program(Sector::module_3, 0, w) == Status::ok);
	CHECK(joined(fm::violations()) == "");
}

TEST_CASE("bank2: an erase given up on leaves nothing of itself in the next operation: a program after it is a program only") {
	fm::Options o;
	o.erase_never_ends = true;
	fm::reset(o);
	CHECK(bank2::erase(Sector::module_2) == Status::flash);
	CHECK((diag().cr2 & (kSer | kSnb)) != 0); // (left as it was: CR2 is never written while busy)
	fm::finish_busy();
	uint8_t w[bank2::kWord];
	std::memset(w, 0x5a, sizeof w);
	CHECK(bank2::program(Sector::module_3, 0x20, w) == Status::ok);
	CHECK(std::memcmp(fm::shadow().data() + static_cast<uint32_t>(Sector::module_3) * bank2::kSectorBytes + 0x20, w, sizeof w) == 0);
	CHECK((diag().cr2 & (kLock | kPg | kSer | kSnb)) == kLock);
	CHECK(joined(fm::violations()) == "");
}

TEST_CASE("bank2 read: a word at a time with the bus faults ignored, whatever the length, the ECC flags cleared around it") {
	fm::reset();
	std::vector<uint8_t> r(3 * bank2::kWord + 7); // (bytes 13..115: four flash words)
	faultmask_sets = 0;
	CHECK(bank2::read(Sector::module_4, 13, r.data(), static_cast<uint32_t>(r.size())) == Status::ok);
	CHECK(faultmask_sets == 4);
	CHECK(std::memcmp(r.data(), flash_at(Sector::module_4, 13), r.size()) == 0);
	CHECK((scb_registers.CCR & SCB_CCR_BFHFNMIGN_Msk) == 0);
	CHECK(joined(fm::violations()) == "");
}

TEST_CASE("bank2: an offset outside the sector or not a whole flash word: range, no register touched") {
	fm::reset();
	uint8_t w[bank2::kWord] = {};
	CHECK(bank2::program(Sector::module_2, 16, w) == Status::range);
	CHECK(bank2::program(Sector::module_2, bank2::kSectorBytes, w) == Status::range);
	CHECK(bank2::program(Sector::module_2, bank2::kSectorBytes - 16, w) == Status::range);
	CHECK(bank2::erase(static_cast<Sector>(7)) == Status::range); // (the devspec: not a Sector, refused all the same)
	CHECK(bank2::program(static_cast<Sector>(7), 0, w) == Status::range);
	CHECK(fm::log().empty());
	CHECK(fm::violations().empty());
}

#else

TEST_CASE("bank2 without STRISO_BANK2_WRITES: erase and program are off, no register is written, diag reads") {
	fm::reset();
	const std::vector<uint8_t> before = fm::shadow();
	uint8_t w[bank2::kWord] = {};
	CHECK(bank2::erase(Sector::module_2) == Status::off);
	CHECK(bank2::program(Sector::module_2, 0, w) == Status::off);
	CHECK(fm::shadow() == before);
	const bank2::Diag d = diag();
	CHECK_FALSE(d.writes);
	CHECK(d.erase.count + d.program.count == 0);
	CHECK((d.cr2 & kLock) != 0);
	CHECK(d.wpsn2 == 0xff);
	// (read() clears the ECC flags in CCR2 around its loads: the only register it writes)
	uint8_t r[8];
	CHECK(bank2::read(Sector::presets_a, 0, r, sizeof r) == Status::ok);
	for (const std::string& l : fm::log()) CHECK(l.rfind("CCR2=", 0) == 0);
	CHECK(joined(fm::violations()) == "");
}

#endif
