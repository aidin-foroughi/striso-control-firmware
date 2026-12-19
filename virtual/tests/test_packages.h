// Engine packages for the virtual board's tests: a slot store (sv_options.module_store) with
// packages installed into it as Striso Live installs them (Stci over the console of a board booted
// on the store); a board made on the store afterwards lists their engines after the compiled-in
// ones. The packages are virtual/tests/CMakeLists.txt's (NSC_PACKAGE_DIR/<name>.awvapkg).
#pragma once

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "striso_virtual.h"

// this PC's image tag (module_store_host.cpp's): per slice, so a universal macOS build's x86_64
// slice, run under Rosetta, has its own
#if defined(_WIN32) && (defined(_M_ARM64) || defined(__aarch64__))
#define NSC_PACKAGE_TAG "arm64-windows"
#elif defined(_WIN32)
#define NSC_PACKAGE_TAG "x86_64-windows"
#elif defined(__APPLE__) && defined(__aarch64__)
#define NSC_PACKAGE_TAG "arm64-macos"
#elif defined(__APPLE__)
#define NSC_PACKAGE_TAG "x86_64-macos"
#elif defined(__linux__) && defined(__aarch64__)
#define NSC_PACKAGE_TAG "arm64-linux"
#else
#define NSC_PACKAGE_TAG "x86_64-linux"
#endif

namespace test_packages {

// a test package by its name, or a package file given by its path (a name ending in .awvapkg)
inline std::string path(const std::string& name) {
	if (name.size() > 8 && name.compare(name.size() - 8, 8, ".awvapkg") == 0) return name;
	return std::string(NSC_PACKAGE_DIR) + "/" + name + ".awvapkg";
}

inline std::vector<uint8_t> bytes(const std::string& file) {
	std::ifstream f(file, std::ios::binary);
	REQUIRE_MESSAGE(f.good(), file);
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

// what the board sent so far
inline std::string read_all(sv_board* b) {
	uint8_t buf[8192];
	std::string out;
	int32_t n;
	while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
	return out;
}

// bytes to the console as a host writes a large upload: in pieces its buffer takes (4 MB at most
// unsent), the board running while it waits; what the board said meanwhile goes to out
inline void write_all(sv_board* b, const uint8_t* p, size_t n, std::string& out) {
	for (size_t at = 0; at < n;) {
		const auto k = static_cast<int32_t>(std::min<size_t>(n - at, 256 * 1024));
		if (sv_console_write(b, p + at, k) == k) {
			at += static_cast<size_t>(k);
			continue;
		}
		sv_advance_ms(b, 50);
		out += read_all(b);
	}
}

// Stci with a package's bytes: the replies, once its last line came ("m ok", "m err")
inline std::string install(sv_board* b, const std::vector<uint8_t>& pkg) {
	uint8_t buf[8192];
	(void)read_all(b);
	std::string cmd = "Stcis";
	for (int i = 0; i < 4; i++) cmd += static_cast<char>((pkg.size() >> (8 * i)) & 0xff);
	std::string out;
	write_all(b, reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), out);
	write_all(b, pkg.data(), pkg.size(), out);
	// (the slot's erase: the board's longest, 2.2 s; then the console takes about 64 KB/s)
	for (int ms = 0; ms < 2200 + 2000 + static_cast<int>(pkg.size() / 16); ms += 20) {
		sv_advance_ms(b, 20);
		int32_t n;
		while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
		if (out.find("m ok ") != std::string::npos || out.find("m err ") != std::string::npos) break;
	}
	return out;
}

// a slot store with these packages installed, in this order (slots 0, 1, ...); the file goes
// with it
struct Store {
	std::string file;
	explicit Store(std::initializer_list<std::string> packages) {
		static int n = 0;
		std::error_code ec;
		const auto t = std::chrono::steady_clock::now().time_since_epoch().count();
		file = (std::filesystem::temp_directory_path(ec) / ("striso_test_store_" + std::to_string(t) + "_" + std::to_string(++n) + ".bin")).string();
		if (packages.size() == 0) return;
		sv_options o{};
		o.size = sizeof o;
		o.module_store = file.c_str();
		sv_board* b = sv_create(&o);
		REQUIRE(b != nullptr);
		for (const std::string& p : packages) {
			const std::string r = install(b, bytes(path(p)));
			INFO(p << ": " << r);
			REQUIRE(r.find("m ok ") != std::string::npos);
		}
		sv_destroy(b);
	}
	~Store() {
		std::error_code ec;
		std::filesystem::remove(file, ec);
	}
	Store(const Store&) = delete;
	Store& operator=(const Store&) = delete;
	// options for a board on this store
	sv_options options() const {
		sv_options o{};
		o.size = sizeof o;
		o.module_store = file.c_str();
		return o;
	}
};

} // namespace test_packages
