// A virtual board's engine-module store with packages installed, as Striso Live installs them:
// a board booted on the store file, each package streamed over its console (Stci), in order
// (slots 0, 1, ...). The render tests' boards boot on it (virtual_render --store).
// Usage: virtual_store <out.store> <package.awvapkg>...
// Prints each install's last line ("m ok <slot> <id> ..."); exits 1 at the first that isn't ok.
#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include "striso_virtual.h"

namespace {

std::string read_all(sv_board* b) {
	uint8_t buf[8192];
	std::string out;
	int32_t n;
	while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
	return out;
}

// the bytes to the console as a host writes a large upload, the board running while it waits
void write_all(sv_board* b, const uint8_t* p, size_t n, std::string& out) {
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

} // namespace

int main(int argc, char** argv) {
	if (argc < 3) {
		std::fprintf(stderr, "usage: virtual_store <out.store> <package.awvapkg>...\n");
		return 2;
	}
	std::remove(argv[1]); // (afresh: every slot erased)
	sv_options o{};
	o.size = sizeof o;
	o.module_store = argv[1];
	sv_board* b = sv_create(&o);
	if (!b) {
		std::fprintf(stderr, "sv_create: %s\n", sv_last_error());
		return 2;
	}
	int rc = 0;
	for (int i = 2; i < argc && rc == 0; i++) {
		std::ifstream f(argv[i], std::ios::binary);
		const std::vector<uint8_t> pkg((std::istreambuf_iterator<char>(f)), {});
		if (pkg.empty()) {
			std::fprintf(stderr, "virtual_store: cannot read %s\n", argv[i]);
			rc = 1;
			break;
		}
		(void)read_all(b);
		std::string cmd = "Stcis";
		for (int k = 0; k < 4; k++) cmd += static_cast<char>((pkg.size() >> (8 * k)) & 0xff);
		std::string out;
		write_all(b, reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), out);
		write_all(b, pkg.data(), pkg.size(), out);
		for (int ms = 0; ms < 2000 + static_cast<int>(pkg.size() / 16); ms += 20) {
			sv_advance_ms(b, 20);
			out += read_all(b);
			if (out.find("m ok ") != std::string::npos || out.find("m err ") != std::string::npos) break;
		}
		const size_t at = out.find("m ok ") != std::string::npos ? out.find("m ok ") : out.find("m err ");
		const std::string last = at == std::string::npos ? "no answer" : out.substr(at, out.find('\r', at) - at);
		std::printf("%s: %s\n", argv[i], last.c_str());
		if (last.rfind("m ok ", 0) != 0) rc = 1;
	}
	sv_destroy(b);
	return rc;
}
