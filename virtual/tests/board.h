// The virtual board in the tests: a board, console commands with their replies, renders.
#pragma once

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "striso_virtual.h"

namespace vt {

struct Board {
	sv_board* b = nullptr;
	explicit Board(const sv_options* o = nullptr) : b(sv_create(o)) {}
	~Board() { sv_destroy(b); }
	Board(const Board&) = delete;
	Board& operator=(const Board&) = delete;

	// everything the board sent to the host so far
	std::string read() {
		std::string out;
		uint8_t buf[4096];
		int32_t n;
		while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
		return out;
	}
	// sends bytes, runs the board for ms of virtual time, returns what came back
	std::string send(const std::string& bytes, int ms = 20) {
		read();
		sv_console_write(b, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size()));
		sv_advance_ms(b, ms);
		return read();
	}
	std::string cmd(const std::string& c, int ms = 20) { return send("Stc" + c, ms); }
	void run_ms(int ms) { sv_advance_ms(b, ms); }
};

inline std::vector<std::string> lines(const std::string& s) {
	std::vector<std::string> out;
	size_t p = 0;
	while (p < s.size()) {
		size_t e = s.find("\r\n", p);
		if (e == std::string::npos) {
			out.push_back(s.substr(p));
			break;
		}
		out.push_back(s.substr(p, e - p));
		p = e + 2;
	}
	return out;
}

// a config UF2 (tools/striso.py config_uf2): records between "MConfig v1.0" and "MCfgEnd"
inline std::vector<uint8_t> config_uf2(const std::vector<std::pair<std::string, std::string>>& recs) {
	std::string data;
	auto field = [&](std::string s) {
		s.resize(8, ' ');
		data += s;
	};
	field("MConfig ");
	field("v1.0");
	for (const auto& [k, v] : recs) {
		field(k);
		field(v);
	}
	field("MCfgEnd ");
	field("");
	data.resize((data.size() + 255) / 256 * 256, '\xff');
	const uint32_t n = static_cast<uint32_t>(data.size() / 256);
	std::vector<uint8_t> out(n * 512, 0);
	auto w32 = [&](size_t o, uint32_t v) {
		for (int k = 0; k < 4; k++) out[o + k] = static_cast<uint8_t>(v >> (8 * k));
	};
	for (uint32_t i = 0; i < n; i++) {
		const size_t o = i * 512;
		w32(o, 0x0A324655);
		w32(o + 4, 0x9E5D5157);
		w32(o + 8, 0x2000);
		w32(o + 12, SV_FLASH_ADDR + 256 * i);
		w32(o + 16, 256);
		w32(o + 20, i);
		w32(o + 24, n);
		w32(o + 28, 0xA21E1295);
		std::memcpy(&out[o + 32], data.data() + 256 * i, 256);
		w32(o + 508, 0x0AB16F30);
	}
	return out;
}


} // namespace vt
