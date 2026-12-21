// The preset store (src/app/preset_store.hpp) on a simulated flash with the H7's rules: a flash
// word is written once between erases (the store never writes one twice: counted, must be 0), and
// a power cut can stop any erase or word write half done (the word's bits partly written, and it
// reads or doesn't: ECC). The fuzz cuts the power at random writes through random adds, deletes
// and compactions, restarts, and checks the store holds what was confirmed before the cut, plus or
// minus the one operation it cut short, and works on.
#include <cstdint>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "preset_store.hpp"

namespace {

using preset_store::kWord;
using preset_store::Status;

// the flash: two sectors of Bytes, power cuts on request
template <uint32_t Bytes>
struct SimFlash {
	static constexpr uint32_t kSectorBytes = Bytes;
	static inline std::vector<uint8_t> mem = std::vector<uint8_t>(2 * Bytes, 0xff);
	static inline std::vector<uint8_t> bad = std::vector<uint8_t>(2 * Bytes / kWord, 0);
	static inline long cut_in = -1;    // the write the power fails at (-1: never)
	static inline bool off = false;    // the power is gone: nothing more is written
	static inline long violations = 0; // a word written twice, an unaligned or out of range write
	static inline long writes = 0;
	static inline std::mt19937 rng{1};

	static void reset() {
		mem.assign(2 * Bytes, 0xff);
		bad.assign(2 * Bytes / kWord, 0);
		cut_in = -1;
		off = false;
		violations = 0;
		writes = 0;
	}
	static bool cut() {
		writes++;
		if (off) return true;
		if (cut_in >= 0 && cut_in-- == 0) {
			off = true;
			return true;
		}
		return false;
	}
	static bool read(int s, uint32_t o, void* dst, uint32_t n) {
		if (s < 0 || s > 1 || o > Bytes || n > Bytes - o) return false;
		const uint32_t a = static_cast<uint32_t>(s) * Bytes + o;
		for (uint32_t w = a / kWord; w * kWord < a + n; w++)
			if (bad[w]) return false;
		std::memcpy(dst, &mem[a], n);
		return true;
	}
	static bool erase(int s) {
		if (s < 0 || s > 1) return false;
		const uint32_t a = static_cast<uint32_t>(s) * Bytes;
		const bool was_off = off;
		if (cut()) {
			if (!was_off) // half done
				for (uint32_t w = 0; w < Bytes / kWord; w++) {
					if (rng() & 1) {
						std::memset(&mem[a + w * kWord], 0xff, kWord);
						bad[a / kWord + w] = 0;
					} else if (rng() & 1) {
						bad[a / kWord + w] = 1;
					}
				}
			return false;
		}
		std::memset(&mem[a], 0xff, Bytes);
		std::memset(&bad[a / kWord], 0, Bytes / kWord);
		return true;
	}
	static bool program(int s, uint32_t o, const void* word) {
		if (off) {
			writes++;
			return false;
		}
		if (s < 0 || s > 1 || o % kWord != 0 || o + kWord > Bytes) {
			violations++;
			return false;
		}
		const uint32_t a = static_cast<uint32_t>(s) * Bytes + o;
		bool erased = !bad[a / kWord];
		for (uint32_t i = 0; i < kWord; i++) erased = erased && mem[a + i] == 0xff;
		if (!erased) violations++;
		const uint8_t* w = static_cast<const uint8_t*>(word);
		if (cut()) { // half written
			for (uint32_t i = 0; i < kWord; i++)
				if (rng() & 1) mem[a + i] &= w[i];
			bad[a / kWord] = rng() & 1;
			return false;
		}
		if (!erased) {
			bad[a / kWord] = 1;
			return false;
		}
		std::memcpy(&mem[a], w, kWord);
		return true;
	}
};

template <class F>
std::map<uint16_t, std::string> contents(const preset_store::Store<F>& st) {
	std::map<uint16_t, std::string> m;
	for (int i = 0; i < st.count(); i++) {
		const auto& e = st.entry(i);
		std::string t(e.len, '\0');
		REQUIRE(st.read_text(e, 0, t.data(), e.len));
		m[e.id] = t;
	}
	return m;
}

std::string text_of(std::mt19937& rng, uint32_t len) {
	std::string t(len, ' ');
	for (auto& c : t) c = static_cast<char>('a' + rng() % 26);
	return t;
}

} // namespace

TEST_CASE("preset store: empty, add, read, delete, and what a restart finds") {
	using F = SimFlash<4096>;
	F::reset();
	preset_store::Store<F> st;
	st.mount();
	CHECK(st.count() == 0);
	CHECK(st.active() == -1);
	CHECK(F::writes == 0); // (mounting writes nothing)
	uint16_t a = 0, b = 0;
	REQUIRE(st.add("first", 5, &a) == Status::ok);
	REQUIRE(st.add("second one", 10, &b) == Status::ok);
	CHECK(a == 1);
	CHECK(b == 2);
	CHECK(st.active() == 0);
	CHECK(contents(st) == std::map<uint16_t, std::string>{{1, "first"}, {2, "second one"}});
	CHECK(st.remove(1) == Status::ok);
	CHECK(st.remove(1) == Status::no_preset);
	preset_store::Store<F> again;
	again.mount();
	CHECK(contents(again) == std::map<uint16_t, std::string>{{2, "second one"}});
	uint16_t c = 0;
	REQUIRE(again.add("third", 5, &c) == Status::ok);
	CHECK(c == 3); // (ids are never given twice)
	CHECK(again.add("", 0, &c) == Status::empty);
	const std::string big(preset_store::kMaxText + 1, 'x');
	CHECK(again.add(big.data(), static_cast<uint32_t>(big.size()), &c) == Status::too_long);
	CHECK(F::violations == 0);
}

TEST_CASE("preset store: compaction keeps every preset and the ids, into the other sector") {
	using F = SimFlash<4096>;
	F::reset();
	preset_store::Store<F> st;
	st.mount();
	std::mt19937 rng(7);
	std::map<uint16_t, std::string> model;
	uint16_t last = 0;
	for (int i = 0; i < 400; i++) {
		if (!model.empty() && rng() % 3 == 0) {
			auto it = model.begin();
			std::advance(it, static_cast<long>(rng() % model.size()));
			REQUIRE(st.remove(it->first) == Status::ok);
			model.erase(it);
			continue;
		}
		const std::string t = text_of(rng, 1 + rng() % 300);
		uint16_t id = 0;
		const Status s = st.add(t.data(), static_cast<uint32_t>(t.size()), &id);
		if (s == Status::full) continue;
		REQUIRE(s == Status::ok);
		CHECK(id > last);
		last = id;
		model[id] = t;
	}
	CHECK(st.generation() > 3); // (it compacted, more than once)
	CHECK(contents(st) == model);
	preset_store::Store<F> again;
	again.mount();
	CHECK(contents(again) == model);
	CHECK(again.next_id() == static_cast<uint32_t>(last) + 1);
	CHECK(F::violations == 0);
}

TEST_CASE("preset store: full, and too many") {
	using F = SimFlash<4096>;
	F::reset();
	preset_store::Store<F> st;
	st.mount();
	const std::string t(1000, 'p');
	uint16_t id = 0;
	int n = 0;
	while (st.add(t.data(), static_cast<uint32_t>(t.size()), &id) == Status::ok) n++;
	CHECK(n == 3); // (4096 bytes: a header word, then 3 x (32 + 1024))
	CHECK(st.add(t.data(), static_cast<uint32_t>(t.size()), &id) == Status::full);
	CHECK(st.remove(2) == Status::ok); // (no room for an "erased" record: a compaction without it)
	CHECK(st.count() == 2);
	CHECK(st.add(t.data(), static_cast<uint32_t>(t.size()), &id) == Status::ok);
	using G = SimFlash<0x20000>;
	G::reset();
	preset_store::Store<G> big;
	big.mount();
	int m = 0;
	while (big.add("x", 1, &id) == Status::ok) m++;
	CHECK(m == preset_store::kMaxPresets);
	CHECK(big.add("x", 1, &id) == Status::too_many);
	CHECK(G::violations == 0);
}

TEST_CASE("preset store: the board's sectors, 2 KB presets until full, half deleted, filled again") {
	using F = SimFlash<0x20000>;
	F::reset();
	preset_store::Store<F> st;
	st.mount();
	std::mt19937 rng(3);
	std::map<uint16_t, std::string> model;
	uint16_t id = 0;
	for (;;) {
		const std::string t = text_of(rng, 2048);
		if (st.add(t.data(), static_cast<uint32_t>(t.size()), &id) != Status::ok) break;
		model[id] = t;
	}
	CHECK(model.size() == 63); // ((128 KB - 32) / (32 + 2048))
	for (auto it = model.begin(); it != model.end();) {
		if (it->first % 2 == 0) {
			REQUIRE(st.remove(it->first) == Status::ok);
			it = model.erase(it);
		} else {
			++it;
		}
	}
	for (int i = 0; i < 31; i++) {
		const std::string t = text_of(rng, 2048);
		REQUIRE(st.add(t.data(), static_cast<uint32_t>(t.size()), &id) == Status::ok);
		model[id] = t;
	}
	preset_store::Store<F> again;
	again.mount();
	CHECK(contents(again) == model);
	CHECK(F::violations == 0);
}

TEST_CASE("preset store fuzz: power cuts at random writes, and after the restart what was confirmed is there") {
	using F = SimFlash<2048>;
	std::mt19937 rng(20261025);
	long cuts = 0, applied = 0, dropped = 0;
	for (int round = 0; round < 300; round++) {
		F::reset();
		F::rng.seed(static_cast<uint32_t>(round));
		std::map<uint16_t, std::string> model; // what the store confirmed
		uint16_t top = 0;                      // the highest id it confirmed
		for (int op = 0; op < 60; op++) {
			preset_store::Store<F> st;
			st.mount();
			REQUIRE(contents(st) == model);
			// the next operation, maybe with the power failing within it
			const bool cut = rng() % 3 == 0;
			F::cut_in = cut ? static_cast<long>(rng() % 40) : -1;
			std::map<uint16_t, std::string> after = model;
			Status s;
			uint16_t id = 0;
			const int kind = static_cast<int>(rng() % 10);
			if (kind < 6 || model.empty()) {
				const std::string t = text_of(rng, 1 + rng() % 400);
				s = st.add(t.data(), static_cast<uint32_t>(t.size()), &id);
				if (s == Status::ok || F::off) after[static_cast<uint16_t>(st.next_id() - (s == Status::ok ? 1 : 0))] = t;
			} else if (kind < 9) {
				auto it = model.begin();
				std::advance(it, static_cast<long>(rng() % model.size()));
				id = it->first;
				s = st.remove(id);
				after.erase(id);
			} else {
				s = st.compact();
			}
			const bool power_lost = F::off;
			F::off = false;
			F::cut_in = -1;
			if (!power_lost) {
				// no cut: the operation did what it said
				if (s == Status::ok) {
					if (kind < 6 || model.empty()) {
						CHECK(id > top);
						top = id;
					}
					model = after;
				} else {
					REQUIRE(s == Status::full);
				}
				continue;
			}
			cuts++;
			// the restart: the operation is there whole, or not at all
			preset_store::Store<F> re;
			re.mount();
			const auto got = contents(re);
			if (got == model) {
				dropped++;
			} else {
				REQUIRE_MESSAGE(got == after, "round " << round << " op " << op << ": neither before nor after the cut operation");
				applied++;
				model = after;
				for (const auto& [k, v] : model) top = k > top ? k : top;
			}
			// and it works on: a write goes in (compacting first if a cut left a record half written)
			uint16_t nid = 0;
			const std::string t = "after the cut";
			const Status w = re.add(t.data(), static_cast<uint32_t>(t.size()), &nid);
			if (w == Status::ok) {
				CHECK(nid > top);
				top = nid;
				model[nid] = t;
			} else {
				REQUIRE(w == Status::full);
			}
		}
		CHECK(F::violations == 0);
	}
	// (a cut always lands on a write of the operation, so it is nearly always dropped; a torn word
	// that reads as written applies it)
	CHECK(cuts > 1000);
	CHECK(applied + dropped == cuts);
}

TEST_CASE("a damaged interior header cannot hide later ids or deletions or trigger destructive compaction") {
	using F = SimFlash<131072>;
	F::reset();
	preset_store::Store<F> st;
	st.mount();
	uint16_t a, b, c, x;
	REQUIRE(st.add("A", 1, &a) == Status::ok);
	REQUIRE(st.add("B", 1, &b) == Status::ok);
	REQUIRE(st.add("C", 1, &c) == Status::ok);
	REQUIRE(st.remove(a) == Status::ok);
	F::bad[3] = 1;
	st.mount();
	CHECK(st.dirty());
	CHECK(st.next_id() > c);
	CHECK(st.find(a) == nullptr);
	CHECK(st.find(c) != nullptr);
	const auto writes = F::writes;
	CHECK(st.add("D", 1, &x) == Status::flash);
	CHECK(st.remove(c) == Status::flash);
	CHECK(st.compact() == Status::flash);
	CHECK(F::writes == writes);
	F::bad[3] = 0;
	const auto intact = F::mem;
	std::memset(&F::mem[3 * kWord], 0xff, kWord);
	st.mount();
	CHECK(st.find(a) == nullptr);
	CHECK(st.find(c) != nullptr);
	CHECK(st.add("D", 1, &x) == Status::flash);
	CHECK(F::writes == writes);
	F::mem = intact;
	st.mount();
	REQUIRE(st.find(b) != nullptr);
	REQUIRE(st.add("D", 1, &x) == Status::ok);
	CHECK(x > c);
}
