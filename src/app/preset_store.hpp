// The board's preset store (doc/preset_store.md): the user's sound presets, each an awva-preset/1
// text (awva/preset.h) as the host sent it or the board saved it, in two flash sectors that take
// turns. HAL free: the flash is a template parameter (the board's bank 2, bank2_flash.h; the
// virtual board's RAM; the tests' simulated flash with power cuts, tests/test_preset_store.cpp).
//
// A sector: a header word, then records, each a header word and its text in whole flash words,
// appended in order. A flash word (32 bytes, the H7's programming unit with its ECC) is written
// once between erases. The header word of a sector is written last, after the records copied into
// it, so a sector without a valid header is not in use; of two valid ones the higher generation is.
// Power can fail at any point: an append that didn't finish is not there after the restart (its
// text's CRC fails), a compaction that didn't finish leaves the old sector in use.
//
// Record kinds: a preset (its text), or "erased" (a preset deleted: its id, no text). The ids are
// 1..kMaxId, never given twice (the next id is kept in the sector header).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace preset_store {

inline constexpr uint32_t kWord = 32;                 // a flash word
inline constexpr uint32_t kSectorMagic = 0x31535041u; // "APS1"
inline constexpr uint32_t kRecordMagic = 0x52535041u; // "APSR"
inline constexpr uint32_t kFormat = 1;
inline constexpr uint32_t kMaxText = 8192; // a preset's text, at most
inline constexpr int kMaxPresets = 128;
inline constexpr uint16_t kMaxId = 0x7fff;

enum class Kind : uint8_t { preset = 1,
	erased = 2 };

enum class Status : uint8_t {
	ok,
	empty,     // no text
	too_long,  // more than kMaxText
	too_many,  // kMaxPresets presets, or every id given
	full,      // no room even after compaction
	no_preset, // no such id
	flash,     // the flash refused or didn't read back (writes off, or a fault)
};

[[nodiscard]] constexpr const char* status_name(Status s) {
	switch (s) {
	case Status::ok: return "ok";
	case Status::empty: return "empty";
	case Status::too_long: return "too long";
	case Status::too_many: return "too many";
	case Status::full: return "full";
	case Status::no_preset: return "no preset";
	case Status::flash: return "flash";
	}
	return "?";
}

// CRC-32 (IEEE, reflected 0xEDB88320), continued from crc (0 to start)
[[nodiscard]] constexpr uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0) {
	crc = ~crc;
	for (size_t i = 0; i < n; i++) {
		crc ^= p[i];
		for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
	}
	return ~crc;
}

struct SectorHeader {
	uint32_t magic, format, generation, next_id;
	uint32_t reserved[3];
	uint32_t crc; // of the 28 bytes before it
};
struct RecordHeader {
	uint32_t magic;
	uint16_t id;
	uint8_t kind, reserved0;
	uint32_t len;      // the text's bytes (0 for erased)
	uint32_t text_crc; // crc32 of the text
	uint32_t reserved[3];
	uint32_t crc; // of the 28 bytes before it
};
static_assert(sizeof(SectorHeader) == kWord && sizeof(RecordHeader) == kWord);

[[nodiscard]] constexpr uint32_t words(uint32_t bytes) { return (bytes + kWord - 1) / kWord * kWord; }

// Flash (static members):
//   kSectorBytes                                   a sector's size (a multiple of kWord)
//   bool read(int s, uint32_t off, void* dst, uint32_t n)   false: a word there doesn't read (ECC)
//   bool erase(int s)                              the sector to 0xFF
//   bool program(int s, uint32_t off, const void* word)     one erased flash word (off % kWord == 0)
// with sectors 0 and 1.
template <class Flash>
class Store {
public:
	static constexpr uint32_t kSectorBytes = Flash::kSectorBytes;
	static_assert(kSectorBytes % kWord == 0 && kSectorBytes >= 4 * kWord);

	struct Entry {
		uint16_t id;
		uint32_t off; // of its text in the active sector
		uint32_t len;
	};

	// reads what the flash holds: the sector in use, its presets
	void mount() {
		n_ = 0;
		active_ = -1;
		dirty_ = false;
		incomplete_ = false;
		end_ = kWord;
		next_id_ = 1;
		SectorHeader h[2];
		bool valid[2];
		for (int s = 0; s < 2; s++) valid[s] = read_header(s, h[s]);
		if (valid[0] && valid[1]) active_ = h[1].generation > h[0].generation ? 1 : 0;
		else if (valid[0] || valid[1]) active_ = valid[0] ? 0 : 1;
		if (active_ < 0) return;
		generation_ = h[active_].generation;
		next_id_ = h[active_].next_id;
		scan();
	}

	[[nodiscard]] int count() const { return n_; }
	[[nodiscard]] const Entry& entry(int i) const { return index_[i]; }
	[[nodiscard]] const Entry* find(uint16_t id) const {
		for (int i = 0; i < n_; i++)
			if (index_[i].id == id) return &index_[i];
		return nullptr;
	}
	// n bytes of e's text from pos; false if the flash didn't read
	bool read_text(const Entry& e, uint32_t pos, void* dst, uint32_t n) const {
		if (pos > e.len || n > e.len - pos) return false;
		return Flash::read(active_, e.off + pos, dst, n);
	}

	// a new preset with this text: its id
	Status add(const char* text, uint32_t len, uint16_t* id) {
		if (incomplete_) return Status::flash;
		if (len == 0) return Status::empty;
		if (len > kMaxText) return Status::too_long;
		if (n_ >= kMaxPresets || next_id_ > kMaxId) return Status::too_many;
		const Status s = room(kWord + words(len));
		if (s != Status::ok) return s;
		const uint16_t new_id = static_cast<uint16_t>(next_id_);
		if (!append(active_, end_, Kind::preset, new_id, reinterpret_cast<const uint8_t*>(text), len)) {
			dirty_ = true; // (what is there now is unknown: the next write compacts first)
			return Status::flash;
		}
		index_[n_++] = {new_id, end_ + kWord, len};
		end_ += kWord + words(len);
		next_id_++;
		*id = new_id;
		return Status::ok;
	}

	// the preset id deleted: an "erased" record, or (no room for one) a compaction without it
	Status remove(uint16_t id) {
		if (incomplete_) return Status::flash;
		const Entry* e = find(id);
		if (e == nullptr) return Status::no_preset;
		if (dirty_ || end_ + kWord > kSectorBytes) return compact(id);
		if (!append(active_, end_, Kind::erased, id, nullptr, 0)) {
			dirty_ = true;
			return Status::flash;
		}
		end_ += kWord;
		drop(id);
		return Status::ok;
	}

	// the presets (but `without`) into the other sector, then that one in use (the old one is
	// erased by the next compaction, before it is written). A preset whose text no longer reads is
	// dropped.
	Status compact(uint16_t without = 0) {
		if (incomplete_) return Status::flash;
		const int to = active_ == 0 ? 1 : 0;
		if (!Flash::erase(to)) return Status::flash;
		uint32_t at = kWord;
		for (int i = 0; i < n_; i++) {
			if (index_[i].id == without) continue;
			const int c = copy(index_[i], to, at);
			if (c == 0) continue;            // (its text no longer reads: dropped)
			if (c < 0) return Status::flash; // (the old sector stays in use)
			at += kWord + words(index_[i].len);
		}
		SectorHeader h{kSectorMagic, kFormat, generation_ + 1, next_id_, {0xffffffffu, 0xffffffffu, 0xffffffffu}, 0};
		h.crc = crc32(reinterpret_cast<const uint8_t*>(&h), offsetof(SectorHeader, crc));
		if (!Flash::program(to, 0, &h)) return Status::flash;
		mount();
		return active_ == to ? Status::ok : Status::flash;
	}

	[[nodiscard]] int active() const { return active_; } // -1: none yet (the store is empty)
	[[nodiscard]] uint32_t generation() const { return generation_; }
	[[nodiscard]] uint32_t used() const { return active_ < 0 ? 0 : end_; } // bytes of the sector in use
	[[nodiscard]] bool dirty() const { return dirty_; }                    // a record that doesn't read: compaction drops it
	[[nodiscard]] uint32_t next_id() const { return next_id_; }

private:
	static bool read_header(int s, SectorHeader& h) {
		if (!Flash::read(s, 0, &h, sizeof h)) return false;
		return h.magic == kSectorMagic && h.format == kFormat && h.crc == crc32(reinterpret_cast<const uint8_t*>(&h), offsetof(SectorHeader, crc)) &&
		    h.next_id >= 1;
	}

	// A torn header at the append point has no following data (the header
	// is programmed first). A gap before programmed words is damaged history.
	// Salvage later, independently checked records and tombstones for reading,
	// but never compact an incomplete index or allocate ids from it.
	void scan() {
		uint32_t off = kWord;
		while (off + kWord <= kSectorBytes) {
			RecordHeader r;
			const bool readable = Flash::read(active_, off, &r, sizeof r);
			if (readable && erased(&r)) {
				// An erased-looking interior header must not hide its text or a later deletion.
				const uint32_t next = off + kWord;
				if (next + kWord > kSectorBytes || (Flash::read(active_, next, &r, sizeof r) && erased(&r))) break;
				dirty_ = true;
				incomplete_ = true;
				off = next;
				continue;
			}
			if (!readable || r.magic != kRecordMagic || r.crc != crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(RecordHeader, crc)) ||
			    r.len > kMaxText || off + kWord + words(r.len) > kSectorBytes || r.id == 0 || r.id > kMaxId) {
				dirty_ = true;
				off += kWord;
				if (off + kWord <= kSectorBytes && (!Flash::read(active_, off, &r, sizeof r) || !erased(&r))) incomplete_ = true;
				continue;
			}
			const uint32_t size = kWord + words(r.len);
			if (r.id >= next_id_) next_id_ = static_cast<uint32_t>(r.id) + 1u;
			if (r.kind == static_cast<uint8_t>(Kind::erased)) {
				drop(r.id);
			} else if (r.kind == static_cast<uint8_t>(Kind::preset) && text_ok(off + kWord, r.len, r.text_crc)) {
				drop(r.id);
				if (n_ < kMaxPresets) index_[n_++] = {r.id, off + kWord, r.len};
			} // (else: a text cut off by a power loss, or a kind of a later format: skipped)
			off += size;
		}
		end_ = off;
	}

	static bool erased(const RecordHeader* r) {
		const uint8_t* p = reinterpret_cast<const uint8_t*>(r);
		for (uint32_t i = 0; i < kWord; i++)
			if (p[i] != 0xff) return false;
		return true;
	}

	bool text_ok(uint32_t off, uint32_t len, uint32_t want) const {
		uint8_t buf[kWord];
		uint32_t crc = 0;
		for (uint32_t pos = 0; pos < len; pos += kWord) {
			const uint32_t n = len - pos < kWord ? len - pos : kWord;
			if (!Flash::read(active_, off + pos, buf, n)) return false;
			crc = crc32(buf, n, crc);
		}
		return crc == want;
	}

	void drop(uint16_t id) {
		for (int i = 0; i < n_; i++)
			if (index_[i].id == id) {
				for (int k = i + 1; k < n_; k++) index_[k - 1] = index_[k];
				n_--;
				return;
			}
	}

	// bytes free at the end of the active sector, compacting first if needed
	Status room(uint32_t need) {
		if (active_ < 0) {
			// the first write: sector 0 becomes the store, empty
			const Status s = compact();
			if (s != Status::ok) return s;
		}
		if (dirty_ || end_ + need > kSectorBytes) {
			const Status s = compact();
			if (s != Status::ok) return s;
		}
		return end_ + need <= kSectorBytes ? Status::ok : Status::full;
	}

	// a record at off of sector s: its header word, then its text; read back to check
	static bool append(int s, uint32_t off, Kind kind, uint16_t id, const uint8_t* text, uint32_t len) {
		RecordHeader r{kRecordMagic, id, static_cast<uint8_t>(kind), 0xff, len, crc32(text, len), {0xffffffffu, 0xffffffffu, 0xffffffffu}, 0};
		r.crc = crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(RecordHeader, crc));
		if (!Flash::program(s, off, &r)) return false;
		uint8_t w[kWord];
		for (uint32_t pos = 0; pos < len; pos += kWord) {
			const uint32_t n = len - pos < kWord ? len - pos : kWord;
			std::memset(w, 0xff, kWord);
			std::memcpy(w, text + pos, n);
			if (!Flash::program(s, off + kWord + pos, w)) return false;
		}
		RecordHeader back;
		if (!Flash::read(s, off, &back, sizeof back) || std::memcmp(&back, &r, sizeof r) != 0) return false;
		uint32_t crc = 0;
		for (uint32_t pos = 0; pos < len; pos += kWord) {
			const uint32_t n = len - pos < kWord ? len - pos : kWord;
			if (!Flash::read(s, off + kWord + pos, w, n)) return false;
			crc = crc32(w, n, crc);
		}
		return crc == r.text_crc;
	}

	// e (of the active sector) into sector to at off, word by word: 1 done, 0 its text doesn't
	// read (checked before anything is written), -1 a write failed
	int copy(const Entry& e, int to, uint32_t off) const {
		RecordHeader r;
		if (!Flash::read(active_, e.off - kWord, &r, sizeof r) || !text_ok(e.off, e.len, r.text_crc)) return 0;
		if (!Flash::program(to, off, &r)) return -1;
		uint8_t w[kWord];
		for (uint32_t pos = 0; pos < e.len; pos += kWord) {
			if (!Flash::read(active_, e.off + pos, w, kWord) || !Flash::program(to, off + kWord + pos, w)) return -1;
		}
		return 1;
	}

	Entry index_[kMaxPresets] = {};
	int n_ = 0;
	int active_ = -1;
	bool dirty_ = false;
	bool incomplete_ = false;
	uint32_t end_ = kWord;
	uint32_t generation_ = 0;
	uint32_t next_id_ = 1;
};

} // namespace preset_store
