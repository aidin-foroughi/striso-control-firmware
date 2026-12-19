// The user's settings page as a CONFIG UF2, built by the firmware: "Save to Striso" (console Stcc,
// Striso Live; the board tool's save-touch, tools/striso) copies it to the bootloader drive's NEWCFG.UF2.
//
// The page's records in order, with a save's updates applied: an updated or removed key leaves its
// place and an updated one goes at the end (as the config editor and the Python tool's update did), between
// the header (MConfig v1.0) and the end record (MCfgEnd), padded to whole 256-byte payloads; every
// block a UF2 block of the Striso family inside the config area. Streamed a block at a time: the
// console runs on the main thread, whose stack has no room for a page.
//
// HAL free: tests/test_config_uf2.cpp.
#pragma once

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

#include "config_table.hpp"

namespace settings::uf2 {

inline constexpr uint32_t kMagicStart0 = 0x0A324655, kMagicStart1 = 0x9E5D5157, kMagicEnd = 0x0AB16F30;
inline constexpr uint32_t kFlagFamily = 0x2000, kFamily = 0xA21E1295; // (the Striso bootloader's family)
inline constexpr unsigned kBlock = 512, kPayload = 256, kRecord = 16, kPerBlock = kPayload / kRecord;

// A value of at most 8 characters that parse_float reads back as f: the shortest decimal that does,
// else (f needs more digits than 8 characters hold) the one of the most decimals that fits.
inline std::array<char, 8> format_float(float f) {
	std::array<char, 8> best;
	best.fill(' ');
	best[0] = '0';
	const bool neg = f < 0;
	const double x = neg ? -static_cast<double>(f) : static_cast<double>(f);
	double scale = 1;
	for (int d = 0; d <= 7; d++, scale *= 10) {
		const double r = std::floor(x * scale + 0.5);
		if (r >= 1.0e8) break; // more than 8 digits: no longer fits (more decimals only get longer)
		uint32_t v = static_cast<uint32_t>(r);
		// the digits, last first: d decimals, then the integer part
		char rev[10];
		int nd = 0;
		for (int i = 0; i < d; i++, v /= 10) rev[nd++] = static_cast<char>('0' + v % 10);
		do {
			rev[nd++] = static_cast<char>('0' + v % 10);
			v /= 10;
		} while (v > 0);
		const int len = (neg ? 1 : 0) + nd + (d > 0 ? 1 : 0);
		if (len > 8) break;
		std::array<char, 8> cand;
		cand.fill(' ');
		int n = 0;
		if (neg) cand[n++] = '-';
		for (int i = nd - 1; i >= 0; i--) {
			cand[static_cast<std::size_t>(n++)] = rev[i];
			if (d > 0 && i == d) cand[static_cast<std::size_t>(n++)] = '.';
		}
		best = cand;
		const auto back = parse_float(std::string_view(cand.data(), 8));
		if (back && *back == f) return cand; // exact: the shortest such
	}
	return best;
}

// A save's change of one record: set the key to value (its 8 characters), or remove the key.
struct Update {
	KeyName key;
	std::array<char, 8> value;
	bool remove = false;
};

// A fixed capacity list of updates, a key at most once (the last change of a key is the one kept,
// in the place of its first).
template <std::size_t N>
class Updates {
public:
	bool set(KeyName key, std::array<char, 8> value) { return put({key, value, false}); }
	bool set(KeyName key, std::string_view text) {
		std::array<char, 8> v;
		v.fill(' ');
		if (text.size() > 8) return false;
		std::memcpy(v.data(), text.data(), text.size());
		return set(key, v);
	}
	bool remove(KeyName key) {
		std::array<char, 8> v;
		v.fill(' ');
		return put({key, v, true});
	}
	std::span<const Update> list() const { return {items_.data(), n_}; }
	void clear() { n_ = 0; }

private:
	bool put(const Update& u) {
		for (std::size_t i = 0; i < n_; i++) {
			if (items_[i].key == u.key) {
				items_[i] = u;
				return true;
			}
		}
		if (n_ == N) return false;
		items_[n_++] = u;
		return true;
	}
	std::array<Update, N> items_{};
	std::size_t n_ = 0;
};

// The UF2 of a page with updates, a block at a time (block(0), block(1) ... in order).
class Builder {
public:
	Builder(std::span<const ConfigParam> page, std::span<const Update> updates) :
	    page_(records(page)), updates_(updates) {
		kept_ = 0;
		for (const ConfigParam& r : page_)
			if (!updated(KeyName::from(r.key))) kept_++;
		sets_ = 0;
		for (const Update& u : updates_)
			if (!u.remove) sets_++;
	}

	// the records written: the header, the page's kept ones, the set ones, the end record
	[[nodiscard]] unsigned record_count() const { return 1 + kept_ + sets_ + 1; }
	[[nodiscard]] unsigned blocks() const { return (record_count() + kPerBlock - 1) / kPerBlock; }
	[[nodiscard]] unsigned bytes() const { return blocks() * kBlock; }
	// it fits the config area
	[[nodiscard]] bool fits() const { return blocks() * kPayload <= config_schema::kFlashSize; }

	// block n of the UF2 (n = 0, 1, ... in order: the records are read as a stream)
	void block(unsigned n, uint8_t (&out)[kBlock]) {
		std::memset(out, 0, kBlock);
		const uint32_t head[8] = {kMagicStart0, kMagicStart1, kFlagFamily, config_schema::kFlashAddress + kPayload * n, kPayload, n, blocks(),
		    kFamily};
		std::memcpy(out, head, sizeof head);
		uint8_t* payload = out + 32;
		std::memset(payload, 0xff, kPayload);
		for (unsigned i = 0; i < kPerBlock; i++) {
			char rec[kRecord];
			if (!next(rec)) break;
			std::memcpy(payload + i * kRecord, rec, kRecord);
		}
		const uint32_t end = kMagicEnd;
		std::memcpy(out + kBlock - 4, &end, 4);
	}

private:
	// the page's records after its header, up to its end record or a key that isn't text (as
	// ConfigTable reads them); none when the page doesn't start with the header
	static std::span<const ConfigParam> records(std::span<const ConfigParam> page) {
		if (page.empty() || !same8(page[0].key, config_schema::kHeaderKey) || !same8(page[0].value, config_schema::kHeaderValue)) return {};
		std::size_t n = 1;
		const KeyName end = KeyName::from(config_schema::kEndKey);
		while (n < page.size() && !end.matches(page[n].key) && page[n].key[0] >= 32 && page[n].key[0] < 127) n++;
		return page.subspan(1, n - 1);
	}
	bool updated(KeyName key) const {
		for (const Update& u : updates_)
			if (u.key == key) return true;
		return false;
	}
	// the next record of the stream, false past the end record
	bool next(char (&rec)[kRecord]) {
		switch (phase_) {
		case 0:
			std::memcpy(rec, config_schema::kHeaderKey, 8);
			std::memcpy(rec + 8, config_schema::kHeaderValue, 8);
			phase_ = 1;
			return true;
		case 1:
			while (at_ < page_.size()) {
				const ConfigParam& r = page_[at_++];
				if (updated(KeyName::from(r.key))) continue;
				std::memcpy(rec, r.key, 8);
				std::memcpy(rec + 8, r.value, 8);
				return true;
			}
			phase_ = 2;
			at_ = 0;
			[[fallthrough]];
		case 2:
			while (at_ < updates_.size()) {
				const Update& u = updates_[at_++];
				if (u.remove) continue;
				const std::array<char, 8> k = u.key.chars();
				std::memcpy(rec, k.data(), 8);
				std::memcpy(rec + 8, u.value.data(), 8);
				return true;
			}
			phase_ = 3;
			[[fallthrough]];
		case 3:
			std::memcpy(rec, config_schema::kEndKey, 8);
			std::memcpy(rec + 8, config_schema::kEndValue, 8);
			phase_ = 4;
			return true;
		default: return false;
		}
	}

	std::span<const ConfigParam> page_;
	std::span<const Update> updates_;
	unsigned kept_ = 0, sets_ = 0;
	int phase_ = 0;
	std::size_t at_ = 0;
};

} // namespace settings::uf2
