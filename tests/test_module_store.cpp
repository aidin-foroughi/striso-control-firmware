// The module slots' erase and inspection (src/synth/module_store.cpp) on a simulated flash shaped as
// the board's (three slots to an erase unit) with its failures on request: an erase refused (the
// writes off, the controller's refusal: nothing touched), an erase that wipes only part of the
// sector and fails, a word whose program fails, a word that doesn't read (ECC: a program a power
// cut cut short). What is checked: which modules the store retires (their engines never run again),
// which slots are still whole, and what a slot with an unreadable word lists as.
#include <cstdint>
#include <cstring>
#include <set>
#include <vector>

#include "doctest/doctest.h"
#include "module_store.hpp"

namespace {

using modules::kFaultAt;
using modules::kHeaderAt;
using modules::kRecordAt;
using modules::kSlots;
using modules::kWord;
using modules::SlotState;

constexpr uint32_t kS = 2048; // a slot (small: the store reads it whole, crcs it)
constexpr int kPer = 3;
constexpr uint32_t kImage = 1000;

const nscpkg::Target kTarget = {"test", "armv7em", "fpv5-d16", "softfp", 1u << 20, 1u << 20, 1u << 20, 0, 1, kS - modules::kFaultAt};

struct Flash final : modules::Storage {
	enum class EraseMode { done,
		refused,
		half };
	std::vector<uint8_t> mem = std::vector<uint8_t>(static_cast<size_t>(kSlots) * kS, 0xff);
	std::set<std::pair<int, uint32_t>> ecc;         // words that don't read (slot, offset)
	std::set<std::pair<int, uint32_t>> program_err; // words whose program fails
	EraseMode erase_mode = EraseMode::done;
	int erases = 0;
	long read_bytes = 0;

	uint32_t slot_bytes() const override { return kS; }
	uint32_t base(int slot) const override { return 0x08140000u + static_cast<uint32_t>(slot) * kS; }
	int slots_per_sector() const override { return kPer; }

	uint8_t* at(int slot, uint32_t o) { return &mem[static_cast<size_t>(slot) * kS + o]; }

private:
	bool do_erase_sector(int sector) override {
		erases++;
		if (erase_mode == EraseMode::refused) return false;
		const int first = sector * kPer;
		// half: the sector's first slot and a half wiped, then the controller gives up
		const uint32_t n = erase_mode == EraseMode::half ? kS * 3 / 2 : kS * kPer;
		std::memset(at(first, 0), 0xff, n);
		for (auto it = ecc.begin(); it != ecc.end();)
			it = it->first >= first && it->first < first + kPer && static_cast<uint32_t>(it->first - first) * kS + it->second < n ? ecc.erase(it) : std::next(it);
		return erase_mode == EraseMode::done;
	}
	bool do_program(int slot, uint32_t o, const uint8_t* word) override {
		if (program_err.count({slot, o})) return false;
		for (uint32_t i = 0; i < kWord; i++)
			if (*at(slot, o + i) != 0xff) return false; // (flash: a word once between erases)
		std::memcpy(at(slot, o), word, kWord);
		return true;
	}
	bool do_read(int slot, uint32_t o, void* out, uint32_t n) override {
		read_bytes += n;
		for (uint32_t w = o / kWord * kWord; w < o + n; w += kWord)
			if (ecc.count({slot, w})) return false;
		std::memcpy(out, at(slot, o), n);
		return true;
	}
};

struct Guard final : modules::EraseGuard {
	std::vector<uint8_t> buf = std::vector<uint8_t>((kPer - 1) * kS);
	std::set<int> retired;
	int holds = 0, releases = 0;
	uint8_t* hold(uint32_t bytes) override {
		holds++;
		return bytes <= buf.size() ? buf.data() : nullptr;
	}
	void retire(int slot) override { retired.insert(slot); }
	void release() override { releases++; }
};

template <size_t N> void set(char (&field)[N], const char* text) {
	const size_t n = std::strlen(text);
	REQUIRE(n < N);
	std::memcpy(field, text, n + 1);
}

// a whole module in slot k, as an install leaves it: the image, the record, the header
void put_module(Flash& f, int k, const char* id) {
	for (uint32_t i = 0; i < kImage; i++) *f.at(k, i) = static_cast<uint8_t>(i * 7 + k);
	nscpkg::ModuleHeader m;
	std::memset(&m, 0, sizeof m);
	m.magic = nscpkg::MODULE_MAGIC;
	m.format = nscpkg::FORMAT;
	m.header_size = sizeof m;
	m.abi = NSC_ABI;
	set(m.arch, kTarget.arch);
	set(m.fpu, kTarget.fpu);
	set(m.float_abi, kTarget.float_abi);
	set(m.id, id);
	set(m.version, "1");
	m.image_size = kImage;
	m.entry_offset = 1;
	m.max_voices = 1;
	m.channels = 1;
	m.header_crc = nscpkg::crc32(0, &m, 252);
	modules::SlotRecord r;
	std::memset(&r, 0xff, sizeof r);
	r.magic = modules::kRecordMagic;
	r.base = f.base(k);
	r.image_size = kImage;
	r.image_crc = nscpkg::crc32(0, f.at(k, 0), kImage);
	r.crc = nscpkg::crc32(0, &r, 28);
	std::memcpy(f.at(k, kS - kRecordAt), &r, sizeof r);
	std::memcpy(f.at(k, kS - kHeaderAt), &m, sizeof m);
}

SlotState state(Flash& f, int k) { return modules::inspect(f, k, kTarget).state; }

// slots 3, 4, 5 (sector 1) each with a module
Flash sector_of_three() {
	Flash f;
	put_module(f, 3, "a");
	put_module(f, 4, "b");
	put_module(f, 5, "c");
	return f;
}

} // namespace

TEST_CASE("an erase that is refused retires nothing and changes nothing") {
	Flash f = sector_of_three();
	const std::vector<uint8_t> was = f.mem;
	f.erase_mode = Flash::EraseMode::refused;
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 4, g, kTarget);
	CHECK_FALSE(e.erased);
	CHECK(e.lost == 0);
	CHECK(g.retired.empty()); // (the engine of slot 4 kept running after a refusal: "erased" until reboot)
	CHECK(f.mem == was);
	CHECK(g.holds == 1);
	CHECK(g.releases == 1);
	CHECK(state(f, 4) == SlotState::ok);
}

TEST_CASE("an erase retires the slot's module and keeps its neighbours whole") {
	Flash f = sector_of_three();
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 4, g, kTarget);
	CHECK(e.erased);
	CHECK(e.lost == 0);
	CHECK(g.retired == std::set<int>{4});
	CHECK(state(f, 3) == SlotState::ok);
	CHECK(state(f, 4) == SlotState::empty);
	CHECK(state(f, 5) == SlotState::ok);
}

TEST_CASE("a neighbour word that won't program: the others are still restored, the broken one retired, without its header") {
	Flash f = sector_of_three();
	f.program_err.insert({3, 64});
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 4, g, kTarget);
	CHECK(e.erased); // (the slot was erased: only a neighbour was lost, and is named)
	CHECK(e.lost == 1u << 3);
	CHECK(g.retired == std::set<int>{3, 4});
	CHECK(state(f, 3) == SlotState::partial); // (no header: never runs, lists as an unfinished install)
	CHECK(state(f, 5) == SlotState::ok);      // (before: never programmed back, and its engine kept running over 0xff)
}

TEST_CASE("an erase that fails part way: what it wiped is restored, what it didn't is kept") {
	Flash f = sector_of_three();
	f.erase_mode = Flash::EraseMode::half;
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 5, g, kTarget);
	CHECK_FALSE(e.erased);
	CHECK(e.lost == 0);
	CHECK(state(f, 3) == SlotState::ok);
	CHECK(state(f, 4) == SlotState::ok);
	CHECK(state(f, 5) == SlotState::ok); // (not reached by the erase: still the module it was)
	CHECK(g.retired.empty());
}

TEST_CASE("a neighbour that doesn't read can't be staged: lost with the erase, so retired, and lists as empty") {
	Flash f = sector_of_three();
	f.ecc.insert({5, 128});
	REQUIRE(state(f, 5) == SlotState::disabled); // ("flash error, reinstall": it never ran)
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 4, g, kTarget);
	CHECK(e.erased);
	CHECK(e.lost == 1u << 5);
	CHECK(g.retired == std::set<int>{4, 5});
	CHECK(state(f, 3) == SlotState::ok);
	CHECK(state(f, 5) == SlotState::empty); // (erased with the sector: nothing of it was staged)
}

TEST_CASE("a refused erase of a slot whose module faulted this boot keeps its fault: it still lists as faulted") {
	Flash f = sector_of_three();
	f.erase_mode = Flash::EraseMode::refused;
	modules::note_fault(4, 1, 0x1234, 0x5678);
	REQUIRE(modules::inspect(f, 4, kTarget).faulted);
	Guard g;
	const modules::Erased e = modules::erase_slot(f, 4, g, kTarget);
	CHECK_FALSE(e.erased);
	CHECK(g.retired.empty()); // (before: retired, and its note cleared, though nothing was erased)
	CHECK(modules::noted_fault().slot == 4);
	const modules::SlotInfo& in = modules::inspect(f, 4, kTarget);
	CHECK(in.state == SlotState::disabled); // (before: "ok", its fault forgotten)
	CHECK(in.faulted);
	// erased after all: gone, and its fault with it
	f.erase_mode = Flash::EraseMode::done;
	CHECK(modules::erase_slot(f, 4, g, kTarget).erased);
	CHECK(modules::noted_fault().slot == -1);
	CHECK(state(f, 4) == SlotState::empty);
	modules::note_fault(-1, 0, 0, 0);
}

TEST_CASE("a slot with a word that doesn't read keeps its header's id (a reinstall finds it)") {
	SUBCASE("the record") {
		Flash f = sector_of_three();
		f.ecc.insert({4, kS - kRecordAt});
		const modules::SlotInfo& in = modules::inspect(f, 4, kTarget);
		CHECK(in.state == SlotState::disabled);
		CHECK(std::strcmp(in.header.id, "b") == 0);
	}
	SUBCASE("the image's first word") {
		Flash f = sector_of_three();
		f.ecc.insert({4, 0});
		const modules::SlotInfo& in = modules::inspect(f, 4, kTarget);
		CHECK(in.state == SlotState::disabled);
		CHECK(std::strcmp(in.header.id, "b") == 0);
	}
	SUBCASE("the fault mark (its program cut short: the module faulted)") {
		Flash f = sector_of_three();
		f.ecc.insert({4, kS - kFaultAt});
		const modules::SlotInfo& in = modules::inspect(f, 4, kTarget);
		CHECK(in.state == SlotState::disabled);
		CHECK(in.faulted);
		CHECK(std::strcmp(in.header.id, "b") == 0);
	}
	SUBCASE("a header word: an unfinished install, the next install there takes it") {
		Flash f = sector_of_three();
		f.ecc.insert({4, kS - kHeaderAt + 32});
		CHECK(state(f, 4) == SlotState::partial);
	}
	SUBCASE("an empty slot's image word") {
		Flash f;
		f.ecc.insert({7, 0});
		CHECK(state(f, 7) == SlotState::partial);
	}
}

TEST_CASE("a slot's image crc is checked once until the slot is written") {
	Flash f = sector_of_three();
	REQUIRE(state(f, 4) == SlotState::ok);
	f.read_bytes = 0;
	CHECK(state(f, 4) == SlotState::ok);
	CHECK(f.read_bytes < static_cast<long>(kImage)); // (before: the whole image again, each time)
	uint8_t w[kWord];
	std::memset(w, 0x11, sizeof w);
	REQUIRE(f.program(4, 1024, w)); // (a word past the image: the slot written all the same)
	f.read_bytes = 0;
	CHECK(state(f, 4) == SlotState::ok);
	CHECK(f.read_bytes >= static_cast<long>(kImage));
	// a neighbour's erase: slot 4 programmed back, checked again, whole
	Guard g;
	REQUIRE(modules::erase_slot(f, 3, g, kTarget).erased);
	f.read_bytes = 0;
	CHECK(state(f, 4) == SlotState::ok);
	CHECK(f.read_bytes >= static_cast<long>(kImage));
}

TEST_CASE("an unreadable padding word in a healthy neighbour blocks erasure before touching flash") {
	Flash f = sector_of_three();
	f.ecc.insert({5, 1024});
	REQUIRE(state(f, 5) == SlotState::ok);
	const auto before = f.mem;
	Guard g;
	const auto e = modules::erase_slot(f, 4, g, kTarget);
	CHECK_FALSE(e.erased);
	CHECK(e.lost == 0);
	CHECK(f.erases == 0);
	CHECK(f.mem == before);
	CHECK(g.retired.empty());
	CHECK(g.releases == 1);
}
