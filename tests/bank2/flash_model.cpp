// The H743 flash controller model: see flash_model.hpp.
#include "flash_model.hpp"

#include <sys/mman.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace fm {

namespace {

constexpr uint32_t kBusy = (1u << 0) | (1u << 2); // BSY, QW
constexpr uint32_t kEop = 1u << 16, kWrperr = 1u << 17;
constexpr uint32_t kLock = 1u << 0, kPg = 1u << 1, kSer = 1u << 2, kBer = 1u << 3, kStart = 1u << 7;

enum class Op : uint8_t { none,
	erase,
	program };

struct State {
	Options o;
	uint32_t reg[kRegs] = {};
	int key = 0;       // KEYR2: the first key came
	bool dead = false; // a wrong key: locked until a reset
	Op op = Op::none;
	uint64_t now = 0, end = 0;
	bool never = false;
	uint32_t sector = 0, word = 0; // (the erase's sector, the word programmed: its offset in the bank)
	uint8_t data[kWord] = {};
	std::vector<uint8_t> shadow;
	std::vector<std::string> violations, log;
	Caches caches;
};
State st;

uint8_t* mem() { return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(kBank2)); } // NOLINT(performance-no-int-to-ptr)

void violation(const char* fmt, uint32_t a = 0, uint32_t b = 0) {
	char s[160];
	std::snprintf(s, sizeof s, fmt, a, b);
	st.violations.emplace_back(s);
}

void map_flash() {
	static bool mapped = false;
	if (mapped) return;
	void* p = mmap(mem(), kBank2Bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p != mem()) {
		std::fprintf(stderr, "flash model: can't map bank 2 at 0x%08x\n", kBank2);
		std::abort();
	}
	// what a board's bank 2 might hold: presets, a slot written, the devspec (sector 7)
	for (uint32_t i = 0; i < kBank2Bytes; i++) mem()[i] = static_cast<uint8_t>(i * 13 + (i >> 9));
	std::memset(mem() + 3 * kSectorBytes, 0xff, kSectorBytes); // (sector 3 erased)
	mapped = true;
}

// an operation's end, once the clock reached it
void complete() {
	if (st.op == Op::none || st.never || st.now < st.end) return;
	if (st.op == Op::erase) {
		if (st.o.fail_erase_with) {
			st.reg[SR2] |= st.o.fail_erase_with;
			st.o.fail_erase_with = 0;
		} else {
			std::memset(mem() + st.sector * kSectorBytes, 0xff, kSectorBytes);
			std::memset(st.shadow.data() + st.sector * kSectorBytes, 0xff, kSectorBytes);
		}
		st.reg[CR2] &= ~kStart;
	} else {
		bool erased = true;
		for (uint32_t i = 0; i < kWord; i++) erased = erased && st.shadow[st.word + i] == 0xff;
		if (!erased) violation("flash word at %08x programmed twice (not erased)", kBank2 + st.word);
		std::memcpy(st.shadow.data() + st.word, st.data, kWord);
	}
	st.op = Op::none;
	st.reg[SR2] = (st.reg[SR2] & ~kBusy) | kEop;
}

// The CPU's writes to the flash since the last look: a flash word programmed, if the controller
// takes it; else the write is undone (on the board: an error, nothing programmed).
void sync() {
	if (std::memcmp(mem(), st.shadow.data(), kBank2Bytes) == 0) return;
	std::vector<uint32_t> words;
	for (uint32_t w = 0; w < kBank2Bytes; w += kWord)
		if (std::memcmp(mem() + w, st.shadow.data() + w, kWord) != 0) words.push_back(w);
	const auto undo = [&] {
		for (const uint32_t w : words)
			if (!(st.op == Op::program && w == st.word)) std::memcpy(mem() + w, st.shadow.data() + w, kWord);
	};
	if (st.op == Op::program && words.size() == 1 && words[0] == st.word) return; // (the word being programmed)
	const uint32_t cr = st.reg[CR2];
	if ((cr & kPg) == 0 || (cr & kLock) != 0) {
		violation("flash written at %08x without PG (CR2 %08x)", kBank2 + words[0], cr);
		return undo();
	}
	if (st.op != Op::none) {
		violation("flash written at %08x while bank 2 is busy", kBank2 + words[0]);
		return undo();
	}
	if (words.size() != 1) {
		violation("%u flash words written at once (from %08x)", static_cast<uint32_t>(words.size()), kBank2 + words[0]);
		return undo();
	}
	const uint32_t w = words[0], sector = w / kSectorBytes;
	if (sector >= 7) {
		violation("flash written in sector 7 (the devspec) at %08x", kBank2 + w);
		return undo();
	}
	if ((st.o.wpsn2 & (1u << sector)) == 0) {
		st.reg[SR2] |= kWrperr;
		return undo();
	}
	st.op = Op::program;
	st.word = w;
	std::memcpy(st.data, mem() + w, kWord);
	st.end = st.now + st.o.program_us;
	st.never = false;
	st.reg[SR2] |= kBusy;
}

} // namespace

void reset(const Options& o) {
	map_flash();
	const std::vector<uint8_t> flash(mem(), mem() + kBank2Bytes);
	st = State{};
	st.o = o;
	st.shadow = flash;
	st.reg[CR2] = 0x31; // LOCK, PSIZE x64: the reset value
	st.reg[CR1] = 0x31;
	st.reg[OPTSR_CUR] = o.optsr;
	st.reg[WPSN_CUR2] = o.wpsn2;
	st.reg[PRAR_CUR2] = 0xff;
	st.reg[SCAR_CUR2] = 0xff;
}

uint32_t read(RegId r) {
	sync();
	if (r == SR2) {
		st.now += 1; // (a spin's poll takes time: a busy controller's operation ends)
		complete();
	}
	return st.reg[r];
}

void write(RegId r, uint32_t v) {
	sync();
	static const char* const names[kRegs] = {"KEYR1", "CR1", "SR1", "CCR1", "OPTKEYR", "OPTCR", "OPTSR_CUR", "KEYR2", "CR2", "SR2",
	    "CCR2", "PRAR_CUR2", "SCAR_CUR2", "WPSN_CUR2"};
	char s[40];
	std::snprintf(s, sizeof s, "%s=%08x", names[r], v);
	st.log.emplace_back(s);
	switch (r) {
	case KEYR1:
	case CR1:
	case SR1:
	case CCR1: st.violations.push_back(std::string("a bank-1 register written: ") + names[r]); return;
	case OPTKEYR:
	case OPTCR: st.violations.push_back(std::string("an option register written: ") + names[r]); return;
	case OPTSR_CUR:
	case SR2:
	case PRAR_CUR2:
	case SCAR_CUR2:
	case WPSN_CUR2: st.violations.push_back(std::string("a read-only register written: ") + names[r]); return;
	case KEYR2:
		if (st.dead) {
			violation("KEYR2 written after a wrong key");
		} else if (st.key == 0 && v == 0x45670123u) {
			st.key = 1;
		} else if (st.key == 1 && v == 0xCDEF89ABu) {
			st.key = 0;
			st.reg[CR2] &= ~kLock;
		} else {
			violation("a wrong key sequence in KEYR2 (%08x): bank 2 locked until a reset", v);
			st.dead = true;
			st.reg[CR2] |= kLock;
		}
		return;
	case CR2: {
		if (st.op != Op::none) {
			violation("CR2 written while bank 2 is busy (%08x)", v);
			return;
		}
		if ((st.reg[CR2] & kLock) != 0) return; // (locked: ignored)
		if ((v & kPg) != 0 && (v & (kSer | kBer)) != 0) violation("CR2 with PG and SER or BER (%08x): a program and an erase at once", v);
		const bool start = (v & kStart) != 0 && (st.reg[CR2] & kStart) == 0;
		st.reg[CR2] = v;
		if (!start) return;
		if ((v & kBer) != 0) violation("a bank erase started (CR2 %08x)", v);
		if ((v & kSer) == 0) {
			violation("START without SER (CR2 %08x)", v);
			return;
		}
		st.sector = (v >> 8) & 7;
		if (st.sector == 7) {
			violation("sector 7 (the devspec) erased (CR2 %08x)", v);
			return;
		}
		if ((st.o.wpsn2 & (1u << st.sector)) == 0) {
			st.reg[SR2] |= kWrperr;
			st.reg[CR2] &= ~kStart;
			return;
		}
		st.op = Op::erase;
		st.end = st.now + st.o.erase_us;
		st.never = st.o.erase_never_ends;
		st.o.erase_never_ends = false;
		st.reg[SR2] |= kBusy;
		return;
	}
	case CCR2: st.reg[SR2] &= ~(v & 0x1fff0000u); return;
	case kRegs: return;
	}
}

const std::vector<uint8_t>& shadow() { return st.shadow; }
const std::vector<std::string>& violations() { return st.violations; }
const std::vector<std::string>& log() { return st.log; }
uint64_t now_us() { return st.now; }
void advance_us(uint64_t us) {
	sync();
	st.now += us;
	complete();
}
void finish_busy() {
	st.never = false;
	st.end = st.now;
	complete();
}
const Caches& caches() { return st.caches; }
void dcache_invalidate(uintptr_t addr, int32_t bytes) {
	st.caches.dcache_from = static_cast<uint32_t>(addr);
	st.caches.dcache_bytes = static_cast<uint32_t>(bytes);
}
void icache_invalidate() { st.caches.icache++; }

} // namespace fm
