// The virtual board in the tests: a board, console commands with their replies, renders.
#pragma once

#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

#include "../../src/app/bank2_flash.h"
#include "store_arch.h"
#include "striso_virtual.h"

namespace vt {

// the wait for an upload's reply (StcF): a write that starts or compacts the preset store erases a
// bank-2 sector first, which takes the board's longest erase on the virtual board (2.2 s)
inline constexpr int kUploadMs = 60 + static_cast<int>(bank2::kEraseMsMax);

// A board on a slot store: the options' (o->module_store), else a copy of the factory store (the
// board's install: every awva engine a module, STRISO_FACTORY_STORE, virtual/tests/CMakeLists.txt),
// removed with the board
struct Board {
	sv_board* b = nullptr;
	std::string store;
	explicit Board(const sv_options* o = nullptr) {
		sv_options d{};
		if (o) d = *o;
		d.size = sizeof d;
#ifdef STRISO_FACTORY_STORE
		if (!d.module_store) {
			static int n = 0;
			std::error_code ec;
			const auto t = std::chrono::steady_clock::now().time_since_epoch().count();
			store = (std::filesystem::temp_directory_path(ec) / ("striso_board_" + std::to_string(t) + "_" + std::to_string(++n) + ".store")).string();
			std::filesystem::copy_file(store_for_arch(STRISO_FACTORY_STORE), store, std::filesystem::copy_options::overwrite_existing, ec);
			d.module_store = store.c_str();
		}
#endif
		b = sv_create(&d);
	}
	~Board() {
		sv_destroy(b);
		if (!store.empty()) {
			std::error_code ec;
			std::filesystem::remove(store, ec);
		}
	}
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

// a config UF2 (the board tool's config check, tools/striso): records between "MConfig v1.0" and "MCfgEnd"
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
