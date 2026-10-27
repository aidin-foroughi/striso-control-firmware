// settings::uf2 (src/app/config_uf2.hpp): Save to Striso's CONFIG UF2, as the firmware builds it for
// Stcc. The UF2 is read back as the bootloader and the old tools did: every block's header, the
// records of the payloads in address order up to the end record.
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "config_uf2.hpp"
#include "doctest/doctest.h"

namespace {
using settings::KeyName;
namespace uf2 = settings::uf2;

ConfigParam rec(const char* k, const char* v) {
	ConfigParam p;
	std::memset(p.key, ' ', 8);
	std::memset(p.value, ' ', 8);
	std::memcpy(p.key, k, std::strlen(k));
	std::memcpy(p.value, v, std::strlen(v));
	return p;
}

std::string text8(const char* p) {
	std::string s(p, 8);
	while (!s.empty() && s.back() == ' ') s.pop_back();
	return s;
}

uint32_t word(const uint8_t* p) {
	uint32_t w;
	std::memcpy(&w, p, 4);
	return w;
}

// the UF2's records, checking every block as the bootloader would take it
std::vector<std::pair<std::string, std::string>> read_back(uf2::Builder& b) {
	std::vector<uint8_t> data;
	for (unsigned n = 0; n < b.blocks(); n++) {
		uint8_t blk[uf2::kBlock];
		b.block(n, blk);
		CHECK(word(blk) == uf2::kMagicStart0);
		CHECK(word(blk + 4) == uf2::kMagicStart1);
		CHECK(word(blk + 8) == uf2::kFlagFamily);
		const uint32_t addr = word(blk + 12);
		CHECK(addr == config_schema::kFlashAddress + uf2::kPayload * n);
		CHECK(addr >= 0x08020000u);
		CHECK(addr + uf2::kPayload <= 0x08040000u);
		CHECK(word(blk + 16) == uf2::kPayload);
		CHECK(word(blk + 20) == n);
		CHECK(word(blk + 24) == b.blocks());
		CHECK(word(blk + 28) == uf2::kFamily);
		CHECK(word(blk + uf2::kBlock - 4) == uf2::kMagicEnd);
		data.insert(data.end(), blk + 32, blk + 32 + uf2::kPayload);
	}
	std::vector<std::pair<std::string, std::string>> out;
	REQUIRE(data.size() >= 32);
	CHECK(text8(reinterpret_cast<const char*>(data.data())) == "MConfig");
	for (std::size_t o = 16; o + 16 <= data.size(); o += 16) {
		const char* k = reinterpret_cast<const char*>(data.data() + o);
		if (std::memcmp(k, config_schema::kEndKey, 8) == 0) return out;
		REQUIRE(k[0] >= 32);
		out.emplace_back(text8(k), text8(k + 8));
	}
	FAIL("no end record");
	return out;
}
} // namespace

TEST_CASE("config uf2: a value reads back as the same float when 8 characters can hold it, the shortest such") {
	for (float f : {0.0f, 1.0f, 0.5f, 1.25f, 0.875f, 2.375f, -0.125f, 0.1f, 1.5f, 3.0f, 0.0625f}) {
		const std::array<char, 8> v = uf2::format_float(f);
		CAPTURE(f);
		CAPTURE(std::string(v.data(), 8));
		const auto back = settings::parse_float(std::string_view(v.data(), 8));
		REQUIRE(back);
		CHECK(*back == f);
	}
	CHECK(text8(uf2::format_float(1.0f).data()) == "1");
	CHECK(text8(uf2::format_float(0.5f).data()) == "0.5");
	// more digits than 8 characters hold: the closest that fits, within a decimal of the 7th
	const float g = 1.01234567f;
	const auto v = uf2::format_float(g);
	const auto back = settings::parse_float(std::string_view(v.data(), 8));
	REQUIRE(back);
	CHECK(std::fabs(*back - g) < 1e-6f);
}

TEST_CASE("config uf2: the page's records kept in order, an updated key moved to the end, a removed one gone") {
	const std::array<char, 8> fac = KeyName::calibration("fac", 18).chars();
	const ConfigParam page[] = {rec("MConfig", "v1.0"), rec("sGjack2", "midi"), rec("fP1presS", "0.5"),
	    rec(std::string(fac.data(), 8).c_str(), "0.9"), rec("iP2Mint", "3"), rec("MCfgEnd", ""), rec("xNotRead", "1")};
	uf2::Updates<8> up;
	up.set(KeyName::general("preset"), std::string_view("1"));
	up.set(KeyName::preset(1, "presS"), uf2::format_float(1.25f));
	up.remove(KeyName::calibration("fac", 18));
	uf2::Builder b(page, up.list());
	CHECK(b.record_count() == 1 + 2 + 2 + 1);
	CHECK(b.fits());
	const auto r = read_back(b);
	const std::vector<std::pair<std::string, std::string>> want = {
	    {"sGjack2", "midi"}, {"iP2Mint", "3"}, {"iGpreset", "1"}, {"fP1presS", "1.25"}};
	CHECK(r == want);
}

TEST_CASE("config uf2: a page without the header (erased, never written) gives the updates alone") {
	std::vector<ConfigParam> erased(4);
	std::memset(erased.data(), 0xff, erased.size() * sizeof(ConfigParam));
	uf2::Updates<4> up;
	up.set(KeyName::general("preset"), std::string_view("1"));
	uf2::Builder b(erased, up.list());
	const auto r = read_back(b);
	REQUIRE(r.size() == 1);
	CHECK(r[0].first == "iGpreset");
}

TEST_CASE("config uf2: a key changed twice keeps its first place and its last value, blocks of 16 records") {
	uf2::Updates<4> up;
	up.set(KeyName::general("preset"), std::string_view("2"));
	up.set(KeyName::preset(1, "thres"), std::string_view("0.1"));
	up.set(KeyName::general("preset"), std::string_view("1"));
	CHECK(up.list().size() == 2);
	CHECK(text8(up.list()[0].value.data()) == "1");
	std::vector<ConfigParam> page = {rec("MConfig", "v1.0")};
	for (int i = 0; i < 40; i++) page.push_back(rec(("iT" + std::to_string(i % 8 + 1) + "z" + std::to_string(i)).c_str(), "1"));
	page.push_back(rec("MCfgEnd", ""));
	uf2::Builder b(page, up.list());
	CHECK(b.record_count() == 1 + 40 + 2 + 1);
	CHECK(b.blocks() == 3); // 44 records of 16 bytes: 3 payloads of 256
	CHECK(b.bytes() == 3 * 512);
	CHECK(read_back(b).size() == 42);
}
