// The preset store's flash on the virtual board (preset_flash.h): the front's sv_shared, which a
// reset leaves alone, with the board's rules: a flash word is programmed once between erases (a
// second write leaves it unreadable, as ECC would), and a word a power cut left half written reads
// as an error. SV_TEST_PRESET_CUT makes the power fail at a chosen write: the word or the erase is
// left half done, then the board resets (NVIC_SystemReset).
#include <cstdint>
#include <cstring>

#include "ch.h"
#include "hal.h"

#include "fw_api.h"
#include "preset_flash.h"
#include "sv_host.h"

namespace {

constexpr uint32_t kWord = 32;
static_assert(2 * PresetFlash::kSectorBytes == SV_PRESETS_SIZE);

bool in_range(int s, uint32_t off, uint32_t n) {
	return (s == 0 || s == 1) && off <= PresetFlash::kSectorBytes && n <= PresetFlash::kSectorBytes - off;
}
uint8_t* at(int s, uint32_t off) { return svh_shared->presets + static_cast<uint32_t>(s) * PresetFlash::kSectorBytes + off; }
uint8_t& bad(int s, uint32_t off) { return svh_shared->presets_bad[(static_cast<uint32_t>(s) * PresetFlash::kSectorBytes + off) / kWord]; }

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
	svh_shared->presets_ops++;
	if (svh_shared->presets_cut <= 0) return false;
	return --svh_shared->presets_cut == 0;
}

[[noreturn]] void power_lost() {
	NVIC_SystemReset();
	for (;;) {
	}
}

} // namespace

bool PresetFlash::read(int s, uint32_t off, void* dst, uint32_t n) {
	if (!in_range(s, off, n)) return false;
	for (uint32_t w = off / kWord * kWord; w < off + n; w += kWord)
		if (bad(s, w)) return false;
	std::memcpy(dst, at(s, off), n);
	return true;
}

bool PresetFlash::erase(int s) {
	if (!in_range(s, 0, kSectorBytes)) return false;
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
	return true;
}

bool PresetFlash::program(int s, uint32_t off, const void* word) {
	if (!in_range(s, off, kWord) || off % kWord != 0) return false;
	uint8_t* p = at(s, off);
	if (cut_now()) {
		// half written: some of its bytes, and it reads or doesn't
		const uint8_t* w = static_cast<const uint8_t*>(word);
		for (uint32_t i = 0; i < kWord; i++)
			if (noise() & 1) p[i] &= w[i];
		bad(s, off) = noise() & 1;
		power_lost();
	}
	bool erased = !bad(s, off);
	for (uint32_t i = 0; i < kWord; i++) erased = erased && p[i] == 0xff;
	if (!erased) {
		bad(s, off) = 1; // (written twice: its ECC no longer matches)
		return false;
	}
	std::memcpy(p, word, kWord);
	return true;
}
