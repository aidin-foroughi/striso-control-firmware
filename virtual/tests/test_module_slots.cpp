// The engine-module slots on the virtual board (M3 of research/board_engine_modules.md): a package
// (.awvapkg) installed over the console (Stci, its raw bytes), listed (Stco), erased (Stcz), kept in the
// slot file across boards (sv_options.module_store), loaded at boot after the compiled-in strisy
// and rendering bit for bit as the same engine from another slot (the factory store's); and every refusal, with the firmware's
// own words, before anything is erased (a damaged image too: it is received and checked before its
// slot is erased, D4). The packages are the components' libraries as this PC's
// image (virtual/tests/CMakeLists.txt, awva's packager awva-package); the refusals use them re-signed
// with one field changed (the checks would see nothing else).
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#if defined(__APPLE__)
#include <sys/sysctl.h>
#endif

#include "../../src/app/bank2_flash.h"
#include "controls_file.h"
#include "doctest/doctest.h"
#include "nsc/package.h"
#include "store_arch.h"
#include "striso_virtual.h"
#include "test_packages.h"

namespace {

// this process runs translated (Rosetta: the x86_64 slice on Apple silicon), where the PC's wall
// clock measures the translation, not the board's code
bool translated() {
#if defined(__APPLE__)
	int t = 0;
	size_t n = sizeof t;
	return sysctlbyname("sysctl.proc_translated", &t, &n, nullptr, 0) == 0 && t == 1;
#else
	return false;
#endif
}

namespace fs = std::filesystem;
namespace dsp = awva;
constexpr int SR = 48000, NV = 10, BLK = 32;

std::vector<uint8_t> read_file(const std::string& p) {
	std::ifstream f(p, std::ios::binary);
	REQUIRE(f.good());
	return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

std::string drain(sv_board* b) {
	uint8_t buf[8192];
	std::string out;
	int32_t n;
	while ((n = sv_console_read(b, buf, sizeof buf)) > 0) out.append(reinterpret_cast<char*>(buf), static_cast<size_t>(n));
	return out;
}

// the board's longest sector erase, which the virtual board's erases take (an install's, Stcz)
constexpr int kEraseMs = static_cast<int>(bank2::kEraseMsMax);

// a command's reply, after ms (default: 40, an erase's Stcz the erase's time more)
std::string console(sv_board* b, const std::string& cmd, int ms = -1) {
	if (ms < 0) ms = 40 + (cmd[0] == 'z' ? kEraseMs : 0);
	(void)drain(b);
	const std::string bytes = "Stc" + cmd;
	sv_console_write(b, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size()));
	sv_advance_ms(b, ms);
	return drain(b);
}

// Stci, then the package's bytes (announcing `announce` bytes; default: its size): the replies
// once the last line came ("m ok", "m err") and the console took every byte, or after ms (default:
// long enough for the slot's erase and the package; the virtual board's console takes about 15 KB/s)
std::string install(sv_board* b, const std::vector<uint8_t>& pkg, int64_t announce = -1, int ms = -1) {
	if (ms < 0) ms = kEraseMs + 1000 + static_cast<int>(pkg.size() / 8);
	(void)drain(b);
	const uint32_t n = static_cast<uint32_t>(announce < 0 ? static_cast<int64_t>(pkg.size()) : announce);
	std::string cmd = "Stcis";
	for (int i = 0; i < 4; i++) cmd += static_cast<char>((n >> (8 * i)) & 0xff);
	std::string out;
	test_packages::write_all(b, reinterpret_cast<const uint8_t*>(cmd.data()), cmd.size(), out);
	test_packages::write_all(b, pkg.data(), pkg.size(), out);
	for (int t = 0; t < ms; t += 100) {
		sv_advance_ms(b, 100);
		out += drain(b);
		if (out.find("m ok ") != std::string::npos) break;
		if (out.find("m err ") != std::string::npos) {
			sv_advance_ms(b, 200 + static_cast<int>(pkg.size() / 8)); // (the rest of its bytes, taken and dropped)
			out += drain(b);
			break;
		}
	}
	return out;
}

// a package's parts, to change one field and sign it again
struct Package {
	std::vector<uint8_t> b;
	explicit Package(const std::string& path) :
	    b(read_file(path)) {}
	nscpkg::Section section_at(int i) const {
		nscpkg::Section s;
		std::memcpy(&s, b.data() + 64 + 48 * i, sizeof s);
		return s;
	}
	// this PC's image section (a universal macOS package has one for each slice), else the first
	// image section (one whose tag a test changed)
	int image() const {
		const uint32_t n = nscpkg::rd32(b.data() + 16);
		int first = -1;
		for (uint32_t i = 0; i < n; i++) {
			const nscpkg::Section s = section_at(static_cast<int>(i));
			if (s.kind != nscpkg::KIND_IMAGE) continue;
			if (std::strncmp(s.tag, NSC_PACKAGE_TAG, sizeof s.tag) == 0) return static_cast<int>(i);
			if (first < 0) first = static_cast<int>(i);
		}
		return first;
	}
	nscpkg::ModuleHeader& header() { return *reinterpret_cast<nscpkg::ModuleHeader*>(b.data() + section_at(image()).offset); }
	// every crc again: the module header's, its payload's, the section's, the table's, the package header's
	void sign() {
		const nscpkg::Section s = section_at(image());
		uint8_t* p = b.data() + s.offset;
		nscpkg::ModuleHeader& m = header();
		m.payload_crc = nscpkg::crc32(0, p + 256, s.size - 256);
		m.header_crc = nscpkg::crc32(0, p, 252);
		nscpkg::Section t = s;
		t.crc = nscpkg::crc32(0, p, s.size);
		std::memcpy(b.data() + 64 + 48 * image(), &t, sizeof t);
		const uint32_t n = nscpkg::rd32(b.data() + 16);
		const uint32_t tc = nscpkg::crc32(0, b.data() + 64, 48 * n);
		std::memcpy(b.data() + 28, &tc, 4);
		const uint32_t hc = nscpkg::crc32(0, b.data(), 60);
		std::memcpy(b.data() + 60, &hc, 4);
	}
	// the image cut (or padded) to n bytes (no library any more: for the checks before it, and the install's own steps)
	// (the sections after it, the preset files', move with its end)
	Package& resize(uint32_t n) {
		const int k = image();
		const nscpkg::Section s = section_at(k);
		header().image_size = n;
		header().reloc_count = 0;
		std::vector<uint8_t> image_bytes(b.begin() + s.offset, b.begin() + s.offset + 256);
		image_bytes.resize(256 + n);
		b.erase(b.begin() + s.offset, b.begin() + s.offset + s.size);
		b.insert(b.begin() + s.offset, image_bytes.begin(), image_bytes.end());
		const int64_t delta = static_cast<int64_t>(256 + n) - static_cast<int64_t>(s.size);
		const uint32_t count = nscpkg::rd32(b.data() + 16);
		for (uint32_t i = 0; i < count; i++) {
			nscpkg::Section t = section_at(static_cast<int>(i));
			if (static_cast<int>(i) == k) t.size = 256 + n;
			else if (t.offset > s.offset) t.offset = static_cast<uint32_t>(t.offset + delta);
			std::memcpy(b.data() + 64 + 48 * i, &t, sizeof t);
		}
		const uint32_t size = static_cast<uint32_t>(b.size());
		std::memcpy(b.data() + 24, &size, 4);
		sign();
		return *this;
	}
	void set_tag(const char* tag) {
		nscpkg::Section s = section_at(image());
		std::memset(s.tag, 0, sizeof s.tag);
		std::strncpy(s.tag, tag, sizeof s.tag - 1);
		std::memcpy(b.data() + 64 + 48 * image(), &s, sizeof s);
	}
};

std::string pkg_path(const char* id) { return std::string(NSC_PACKAGE_DIR) + "/" + id + ".awvapkg"; }

struct Store {
	fs::path path;
	Store() {
		static int n = 0;
		std::error_code ec;
		// (unique across the test processes ctest runs at once)
		const auto t = std::chrono::steady_clock::now().time_since_epoch().count();
		path = fs::temp_directory_path(ec) / ("striso_slots_test_" + std::to_string(t) + "_" + std::to_string(++n) + ".bin");
		fs::remove(path, ec);
	}
	Store(const Store&) = delete;
	Store& operator=(const Store&) = delete;
	~Store() {
		std::error_code ec;
		fs::remove(path, ec);
	}
};

// a copy of the factory store: every awva engine, as the board's install leaves its slots
struct FactoryStore : Store {
	FactoryStore() {
		std::error_code ec;
		fs::copy_file(store_for_arch(STRISO_FACTORY_STORE), path, fs::copy_options::overwrite_existing, ec);
		REQUIRE(!ec);
	}
};

struct Board {
	sv_board* b;
	std::string store;
	explicit Board(const Store& s) :
	    store(s.path.string()) {
		sv_options o{};
		o.size = sizeof o;
		o.module_store = store.c_str();
		b = sv_create(&o);
		REQUIRE(b != nullptr);
		sv_test(b, SV_TEST_MOTION_OFF, 0);
	}
	~Board() { sv_destroy(b); }
	void to_block() {
		sv_state st{};
		st.size = sizeof st;
		sv_get_state(b, &st);
		if (st.to_block > 0) sv_render_taps(b, st.to_block, nullptr, nullptr, nullptr);
	}
};

// the voice entries of an engine (Stcv), in the board's order
std::vector<int> entries_of(sv_board* b, const std::string& engine) {
	const std::string list = console(b, "v");
	std::vector<int> e;
	size_t p = 0;
	while (p < list.size()) {
		size_t end = list.find("\r\n", p);
		if (end == std::string::npos) end = list.size();
		const std::string line = list.substr(p, end - p);
		p = end + 2;
		if (line.size() < 4) continue;
		const size_t sp = line.find(' ', 2);
		if (sp == std::string::npos) continue;
		const std::string name = line.substr(sp + 1);
		if (name.substr(0, name.find(':')) == engine) e.push_back(std::atoi(line.c_str() + 2));
	}
	return e;
}

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

void render_pair(Board& a, int ea, Board& x, int ex, const striso::controls::File& player, double seconds, const std::string& what) {
	a.to_block();
	x.to_block();
	sv_select_voice(a.b, ea);
	sv_select_voice(x.b, ex);
	std::vector<dsp::NoteControls> vc(NV, dsp::note_at_rest);
	dsp::InstrumentControls g = dsp::instrument_at_rest;
	const int blocks = static_cast<int>(seconds * SR / BLK);
	std::vector<float> oa(static_cast<size_t>(blocks) * BLK), ox(oa.size());
	for (int k = 0; k < blocks; k++) {
		player.apply(static_cast<size_t>(k), vc.data(), NV, g);
		for (int v = 0; v < NV; v++) {
			const float c[6] = {vc[v].pitch, vc[v].pressure, vc[v].pressure_rate, 0.0f, vc[v].timbre, static_cast<float>(vc[v].starts)};
			sv_set_engine_controls(a.b, v, c);
			sv_set_engine_controls(x.b, v, c);
		}
		const float gv[8] = {g.motion.accel_g, 0.0f, 0.0f, -1.0f, g.motion.spin[0], g.motion.spin[1], g.motion.spin[2], g.sustain};
		sv_set_engine_controls(a.b, -1, gv);
		sv_set_engine_controls(x.b, -1, gv);
		REQUIRE(sv_render_taps(a.b, BLK, nullptr, &oa[static_cast<size_t>(k) * BLK], nullptr) == BLK);
		REQUIRE(sv_render_taps(x.b, BLK, nullptr, &ox[static_cast<size_t>(k) * BLK], nullptr) == BLK);
	}
	INFO(what);
	CHECK(std::memcmp(oa.data(), ox.data(), oa.size() * sizeof(float)) == 0);
	double e2 = 0;
	for (float s : oa) e2 += static_cast<double>(s) * s;
	CHECK(e2 > 0.0);
}

// (Stco's first line: the board's limits, module_host.hpp)
// (image: a slot here holds a PC library, module_store_host.cpp: 16 MB less the trailer)
const std::string kLimits =
    "slot limits hot 24576 stream 204800 bulk 327680 stack 3072 voices 10 abi " + std::to_string(NSC_ABI) + " image 16776896\r\n";
const std::string kEmpty = [] {
	std::string e = kLimits;
	for (int k = 0; k < 15; k++) e += "slot " + std::to_string(k) + " empty\r\n";
	return e + "slot end\r\n";
}();

} // namespace

TEST_CASE("module slots: an empty store lists fifteen empty slots, and erase names the slots there are") {
	Store s;
	Board a(s);
	CHECK(console(a.b, "o") == kEmpty);
	CHECK(console(a.b, "z00") == "m erased 0\r\n");
	CHECK(console(a.b, "z14") == "m erased 14\r\n");
	CHECK(has(console(a.b, "z15"), "m err no slot 15 (slots 00..14)"));
	CHECK(has(console(a.b, "z-1"), "m err no slot -1"));
	CHECK(has(console(a.b, "zx1"), "m err no slot x1"));
	CHECK(has(console(a.b, std::string("it\x10\0\0\0", 6)), "m err dest t: only 's' (a slot)"));
}

TEST_CASE("module slots: install, list, persist, load at boot, render bit for bit as from another slot, erase") {
	Store s;
	const std::vector<uint8_t> pkg = read_file(pkg_path("accordion"));
	{
		Board a(s);
		const std::string r = install(a.b, pkg);
		INFO(r);
		CHECK(has(r, std::string("m begin ok ") + NSC_PACKAGE_TAG + " 15\r\n"));
		CHECK(has(r, "\r\nm 4096 "));
		CHECK(has(r, "m ok 0 accordion "));
		const std::string l = console(a.b, "o");
		INFO(l);
		CHECK(has(l, "slot 0 accordion "));
		CHECK(has(l, " ok\r\nslot 1 empty\r\n"));
	}
	// a new board with the same store: the module's entries after strisy's; the factory store's
	// accordion (slot 6) plays the same
	const FactoryStore fs_;
	Board a(s), factory(fs_);
	const std::vector<int> e = entries_of(a.b, "accordion"), f = entries_of(factory.b, "accordion");
	REQUIRE(!e.empty());
	REQUIRE(f.size() == e.size());
	CHECK(e[0] == static_cast<int>(entries_of(a.b, "strisy").size()));
	const striso::controls::File perf = striso::controls::read(AWVA_PERFORMANCE_DIR "/default.ctl");
	REQUIRE(perf.blocks() > 0);
	for (size_t p = 0; p < e.size(); p++)
		render_pair(a, e[p], factory, f[p], perf, 3.0, "accordion preset " + std::to_string(p) + ": slot 0 vs the factory store's slot 6");
	CHECK(console(a.b, "z00") == "m erased 0\r\n");
	CHECK(console(a.b, "o") == kEmpty);
}

namespace {
// the engine's output energy over `seconds` of a held chord on entry n (selected first)
double energy(Board& a, int n, double seconds) {
	a.to_block();
	sv_select_voice(a.b, n);
	double e2 = 0;
	std::vector<float> out(BLK);
	for (int k = 0; k < static_cast<int>(seconds * SR / BLK); k++) {
		for (int v = 0; v < 3; v++) {
			const float c[6] = {60.0f + 4.0f * static_cast<float>(v), 0.5f, 0.0f, 0.0f, 0.0f, 1.0f};
			sv_set_engine_controls(a.b, v, c);
		}
		REQUIRE(sv_render_taps(a.b, BLK, nullptr, out.data(), nullptr) == BLK);
		for (float x : out) e2 += static_cast<double>(x) * x;
	}
	return e2;
}
} // namespace

TEST_CASE("module slots: a loaded module's slot erased under it: its entries are listed as erased, silent until the next start") {
	Store s;
	{
		Board a(s);
		REQUIRE(has(install(a.b, read_file(pkg_path("accordion"))), "m ok 0 accordion "));
	}
	Board a(s);
	const std::vector<int> e = entries_of(a.b, "accordion");
	REQUIRE(!e.empty());
	const size_t presets = e.size();
	CHECK(energy(a, e[0], 0.5) > 0.0); // (the module's first entry, playing)
	CHECK(console(a.b, "z00") == "m erased 0\r\n");
	// the voice that played is an erased entry: what the console says of it reads nothing of the
	// module (its descriptor, presets and heroes were in the slot)
	CHECK(has(console(a.b, "H"), "H " + std::to_string(e[0]) + " |"));
	CHECK(has(console(a.b, "p"), "params 0 erased:erased 0\r\n"));
	CHECK(entries_of(a.b, "accordion").empty());
	CHECK(entries_of(a.b, "erased").size() == presets);
	CHECK(has(console(a.b, "e"), "e err erased slot0\r\n")); // (not an engine: no "e ok ... erased")
	CHECK(energy(a, e[0], 0.5) == 0.0);
	CHECK(energy(a, 0, 0.5) > 0.0); // (another engine, strisy, plays on)
	// the next start: gone
	Board b(s);
	CHECK(entries_of(b.b, "accordion").empty());
	CHECK(entries_of(b.b, "erased").empty());
}

TEST_CASE("module slots: the same engine again replaces its slot, another takes the next, a full store refuses") {
	Store s;
	Board a(s);
	const std::vector<uint8_t> acc = Package(pkg_path("accordion")).resize(4096).b, bw = Package(pkg_path("bowed")).resize(4096).b;
	CHECK(has(install(a.b, acc), "m ok 0 accordion "));
	CHECK(has(install(a.b, bw), "m ok 1 bowed "));
	CHECK(has(install(a.b, acc), "m ok 0 accordion "));
	for (int x = 1; x <= 13; x++) {
		const std::string id = "x" + std::to_string(x);
		Package p(pkg_path("bowed"));
		p.resize(4096);
		std::memset(p.header().id, 0, sizeof p.header().id);
		std::strcpy(p.header().id, id.c_str());
		p.sign();
		CHECK(has(install(a.b, p.b), "m ok " + std::to_string(x + 1) + " " + id + " "));
	}
	Package p(pkg_path("bowed"));
	p.resize(4096);
	std::strcpy(p.header().id, "x14");
	p.sign();
	const std::string r = install(a.b, p.b);
	INFO(r);
	CHECK(has(r, "m err no free slot (erase one: Stcz<slot>)"));
	// nothing was erased for it
	const std::string l = console(a.b, "o");
	INFO(l);
	CHECK(has(l, "slot 0 accordion"));
	CHECK(has(l, "slot 1 bowed"));
	for (int x = 1; x <= 13; x++) CHECK(has(l, "slot " + std::to_string(x + 1) + " x" + std::to_string(x) + " "));
}

TEST_CASE("module slots: refusals in the firmware's words, before anything is erased") {
	Store s;
	Board a(s);
	REQUIRE(has(install(a.b, Package(pkg_path("bowed")).resize(4096).b), "m ok 0 bowed "));
	const std::string before = console(a.b, "o");
	const std::string abi_reply = "m err accordion: abi " + std::to_string(NSC_ABI + 1) + ", the host has " + std::to_string(NSC_ABI);
	struct Case {
		const char* what;
		void (*change)(Package&);
		const char* reply;
	};
	const Case cases[] = {
	    {"abi", [](Package& p) { p.header().abi = NSC_ABI + 1; }, abi_reply.c_str()},
	    {"arch", [](Package& p) {
		     std::memset(p.header().arch, 0, sizeof p.header().arch);
		     std::strcpy(p.header().arch, "armv7em");
	     },
	        "m err accordion: arch armv7em, this is "},
	    {"float abi", [](Package& p) { std::strcpy(p.header().float_abi, "hard"); }, "m err accordion: float abi hard, this is none"},
	    {"hot", [](Package& p) { p.header().hot_bytes = 130 * 1024; }, "m err accordion: hot 130 KB > 24 KB"},
	    {"stream", [](Package& p) { p.header().stream_bytes = 250 * 1024; }, "m err accordion: stream 250 KB > 200 KB"},
	    {"bulk", [](Package& p) { p.header().bulk_bytes = 400 * 1024; }, "m err accordion: bulk 400 KB > 320 KB"},
	    {"voices", [](Package& p) { p.header().max_voices = 4; }, "m err accordion: voices 4 < 10"},
	    {"channels", [](Package& p) { p.header().channels = 3; }, "m err accordion: channels 3"},
	    {"relocations", [](Package& p) { p.header().reloc_count = 5000; }, "m err accordion: relocations 5000 > 4096"},
	};
	for (const Case& c : cases) {
		Package p(pkg_path("accordion"));
		p.resize(4096);
		c.change(p);
		p.sign();
		const std::string r = install(a.b, p.b);
		const std::string ctx = std::string(c.what) + ": " + r;
		INFO(ctx);
		CHECK(has(r, c.reply));
		CHECK_FALSE(has(r, "m ok"));
		CHECK(console(a.b, "o") == before);
	}
	// the package itself
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		p.set_tag("armv7em-fpv5-d16-softfp");
		p.sign();
		const std::string r = install(a.b, p.b);
		INFO(r);
		CHECK(has(r, std::string("m err no image for ") + NSC_PACKAGE_TAG));
	}
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		p.b[0] ^= 1;
		CHECK(has(install(a.b, p.b), "m err not a package"));
	}
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		p.b[13] ^= 1; // (the schema hash: the package header's crc)
		CHECK(has(install(a.b, p.b), "m err package header crc"));
	}
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		p.b[64 + 40] ^= 1; // (a section's size: the table's crc)
		CHECK(has(install(a.b, p.b), "m err section table crc"));
	}
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		CHECK(has(install(a.b, p.b, static_cast<int64_t>(p.b.size()) - 8), "m err package size"));
	}
	{ // an image section of 0 bytes, the module after it (was installed from outside its section)
		Package p(pkg_path("accordion"));
		p.resize(4096);
		nscpkg::Section s = p.section_at(p.image());
		s.size = 0;
		s.crc = 0; // (crc32 of nothing)
		std::memcpy(p.b.data() + 64 + 48 * p.image(), &s, sizeof s);
		const uint32_t n = nscpkg::rd32(p.b.data() + 16);
		const uint32_t tc = nscpkg::crc32(0, p.b.data() + 64, 48 * n);
		std::memcpy(p.b.data() + 28, &tc, 4);
		const uint32_t hc = nscpkg::crc32(0, p.b.data(), 60);
		std::memcpy(p.b.data() + 60, &hc, 4);
		const std::string r = install(a.b, p.b);
		INFO(r);
		CHECK(has(r, "m err bad image section"));
		CHECK_FALSE(has(r, "m ok"));
	}
	CHECK(console(a.b, "o") == before);
}

TEST_CASE("module slots: a damaged image is refused at its end and leaves every slot as it was (D4)") {
	Store s;
	Board a(s);
	Package p(pkg_path("accordion"));
	p.resize(8192);
	const nscpkg::Section sec = p.section_at(p.image());
	p.b[sec.offset + sec.size - 100] ^= 0x40; // (in the image, after the checks that come first)
	// into an empty store: nothing written
	std::string r = install(a.b, p.b);
	INFO(r);
	CHECK(has(r, "m err crc (image section)"));
	CHECK_FALSE(has(r, "m write"));
	CHECK(has(console(a.b, "o"), "slot 0 empty\r\n"));
	// over the engine installed: it stays, whole
	REQUIRE(has(install(a.b, Package(pkg_path("accordion")).resize(8192).b), "m write 0\r\nm ok 0 accordion "));
	const std::string before = console(a.b, "o");
	r = install(a.b, p.b);
	CHECK(has(r, "m err crc (image section)"));
	CHECK(console(a.b, "o") == before);
	CHECK(has(before, "slot 0 accordion "));
	CHECK(has(before, " ok\r\n"));
}

TEST_CASE("module slots: an upload that stops is given up after 2 s (m err timeout), the slots as they were, and the console works again") {
	Store s;
	Board a(s);
	Package p(pkg_path("accordion"));
	const std::vector<uint8_t> pkg = p.resize(16384).b;
	REQUIRE(has(install(a.b, pkg), "m ok 0 accordion "));
	const std::string before = console(a.b, "o");
	// up to the middle of this PC's image (in a universal macOS package it may come after another's)
	const nscpkg::Section im = p.section_at(p.image());
	const std::vector<uint8_t> half(pkg.begin(), pkg.begin() + static_cast<long>(im.offset + im.size / 2));
	// (time for what is sent, at the console's 64 KB/s, and the 2 s after it)
	const std::string r = install(a.b, half, static_cast<int64_t>(pkg.size()), 4000 + static_cast<int>(half.size() / 32));
	INFO(r);
	CHECK(has(r, "m err timeout"));
	CHECK(console(a.b, "o") == before);
	CHECK(has(console(a.b, "V"), "\r\n"));
}

TEST_CASE("module slots: a module that faulted is listed disabled with the fault, and isn't loaded") {
	Store s;
	{
		Board a(s);
		REQUIRE(has(install(a.b, Package(pkg_path("accordion")).resize(4096).b), "m ok 0 accordion "));
		CHECK(sv_test(a.b, SV_TEST_MODULE_FAULT, 0) == 0);
		CHECK(has(console(a.b, "o"), "slot 0 accordion "));
		CHECK(has(console(a.b, "o"), " disabled: faulted (memmanage, pc 0x00001234, cfsr 0x00005678)\r\n"));
	}
	Board a(s);
	CHECK(entries_of(a.b, "accordion").empty()); // (not loaded)
	// reinstalled: it runs again
	CHECK(has(install(a.b, Package(pkg_path("accordion")).resize(4096).b), "m ok 0 accordion "));
	CHECK(has(console(a.b, "o"), " ok\r\n"));
}

TEST_CASE("module slots: a module whose header doesn't describe its library is not loaded") {
	Store s;
	{
		Board a(s);
		Package p(pkg_path("accordion"));
		p.header().schema_hash ^= 1;
		p.sign();
		REQUIRE(has(install(a.b, p.b), "m ok 0 accordion "));
	}
	Board a(s);
	CHECK(entries_of(a.b, "accordion").empty()); // (not loaded)
}

TEST_CASE("module slots: a refused upload's bytes are taken and dropped, never run as commands") {
	Store s;
	Board a(s);
	REQUIRE(has(install(a.b, Package(pkg_path("accordion")).resize(4096).b), "m ok 0 accordion "));
	// commands a host could send after a refusal it didn't wait for: StcV (a reply), Stcz00 (an erase)
	const std::string cmds = "StcVStcz00StcoStcz00StcV";
	// refused at once (a dest that isn't a slot)
	{
		std::string b = "Stcit";
		for (int i = 0; i < 4; i++) b += static_cast<char>((cmds.size() >> (8 * i)) & 0xff);
		b += cmds;
		(void)drain(a.b);
		sv_console_write(a.b, reinterpret_cast<const uint8_t*>(b.data()), static_cast<int32_t>(b.size()));
		sv_advance_ms(a.b, 300);
		const std::string r = drain(a.b);
		INFO(r);
		CHECK(r == "m err dest t: only 's' (a slot)\r\n");
	}
	// refused by its checks (not a package), with the commands among its announced bytes
	{
		Package p(pkg_path("accordion"));
		p.resize(4096);
		p.b[0] ^= 1;
		p.b.insert(p.b.end(), cmds.begin(), cmds.end());
		const std::string r = install(a.b, p.b);
		INFO(r);
		CHECK(has(r, "m err not a package"));
		CHECK_FALSE(has(r, "m erased"));
		CHECK_FALSE(has(r, "slot end"));
	}
	// nothing ran: the slot is still there, and the console takes commands again
	CHECK(has(console(a.b, "o"), "slot 0 accordion "));
}

// (the console takes about 64 KB/s: two 256-byte USB buffers, 256 bytes a pass of the main loop;
// this PC's image is cut to 64 KB, whatever its library weighs; the package's other sections,
// another slice's image (on macOS the other architecture's Rust library: about 1.6 MB) and the
// preset files, come with it. The slot's erase comes at the package's end, once its crcs are
// checked, 2.2 s, the console's next bytes queued meanwhile)
TEST_CASE("module slots: the slot's erase holds the console: a host's write waits for it (sv_console_unsent), a cancel drops the rest") {
	Store s;
	Package p(pkg_path("accordion"));
	REQUIRE(p.header().image_size >= 64 * 1024);
	const std::vector<uint8_t> pkg = p.resize(64 * 1024).b;
	std::string cmd = "Stcis";
	for (int i = 0; i < 4; i++) cmd += static_cast<char>((pkg.size() >> (8 * i)) & 0xff);
	// the install's command, the package and after it 4 KB the console drops (zeros) and StcV, at
	// once: the board takes the bytes as its console reads them until the package's last starts the
	// slot's erase; then it takes none (its queue full) until the erase is done, and the rest waits
	// on the host. The board runs until every byte is taken, or until bytes have waited `until` ms
	// with none taken; returns the longest such wait.
	std::vector<uint8_t> all = pkg;
	all.resize(all.size() + 4096, 0);
	for (const char c : std::string("StcV")) all.push_back(static_cast<uint8_t>(c));
	const auto run = [&](sv_board* b, int until) {
		(void)drain(b);
		REQUIRE(sv_console_write(b, reinterpret_cast<const uint8_t*>(cmd.data()), static_cast<int32_t>(cmd.size())) > 0);
		REQUIRE(sv_console_write(b, all.data(), static_cast<int32_t>(all.size())) == static_cast<int32_t>(all.size()));
		int longest = 0;
		int32_t last = -1;
		for (int ms = 0, still = 0; ms < 60000 && sv_console_unsent(b) > 0 && (until == 0 || still < until); ms += 10) {
			sv_advance_ms(b, 10);
			const int32_t u = sv_console_unsent(b);
			still = u > 0 && u == last ? still + 10 : 0;
			longest = std::max(longest, still);
			last = u;
		}
		return longest;
	};
	{
		Board a(s);
		const int longest = run(a.b, 0);
		CHECK(sv_console_unsent(a.b) == 0);
		CHECK(sv_console_cancel(a.b) == 0);
		// the erase: for its time the board took none of the bytes waiting
		CHECK(longest >= kEraseMs - 50);
		CHECK(longest <= kEraseMs + 100);
		sv_advance_ms(a.b, 200);
		const std::string r = drain(a.b);
		CHECK(has(r, "m write 0\r\nm ok 0 accordion "));
		CHECK(has(r, sv_firmware_version())); // (StcV's answer: its bytes were taken after the erase)
	}
	Board a(s);
	CHECK(run(a.b, 1000) >= 1000);
	const int32_t left = sv_console_unsent(a.b);
	CHECK(left > 0);
	CHECK(sv_console_cancel(a.b) == left);
	CHECK(sv_console_unsent(a.b) == 0);
	// the install ends as it was going to, and the console works again
	sv_advance_ms(a.b, kEraseMs + 500);
	CHECK(has(drain(a.b), "m ok 0 accordion "));
	CHECK(has(console(a.b, "V"), "\r\n"));
}

TEST_CASE("module slots: a package installs at 48 KB/s of board time or more besides its erase, within 4 s of the PC's") {
	Store s;
	Board a(s);
	Package p(pkg_path("accordion"));
	REQUIRE(p.header().image_size >= 64 * 1024);
	const std::vector<uint8_t> pkg = p.resize(64 * 1024).b;
	std::string cmd = "Stcis";
	for (int i = 0; i < 4; i++) cmd += static_cast<char>((pkg.size() >> (8 * i)) & 0xff);
	(void)drain(a.b);
	sv_console_write(a.b, reinterpret_cast<const uint8_t*>(cmd.data()), static_cast<int32_t>(cmd.size()));
	sv_console_write(a.b, pkg.data(), static_cast<int32_t>(pkg.size()));
	std::string out;
	int ms = 0;
	const auto t0 = std::chrono::steady_clock::now();
	for (; ms < 120000 && !has(out, "m ok ") && !has(out, "m err "); ms += 10) {
		sv_advance_ms(a.b, 10);
		out += drain(a.b);
	}
	INFO(out);
	const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
	MESSAGE(pkg.size() << " bytes installed in " << ms << " ms of board time, " << wall << " s of the PC's");
	CHECK(has(out, "m ok 0 accordion "));
	CHECK(ms > kEraseMs);
	CHECK(static_cast<double>(pkg.size()) / (ms - kEraseMs) >= 48.0 * 1024 / 1000);
	if (!translated()) CHECK(wall < 4.0); // (GitHub's macOS runner: 4.2 s under Rosetta, alone)
}

TEST_CASE("module slots: one package for every target: this PC's image installed, the board's and the presets skipped") {
	Store s;
	{
		Board a(s);
		const std::string r = install(a.b, read_file(pkg_path("accordion_all")));
		INFO(r);
		CHECK(has(r, std::string("m begin ok ") + NSC_PACKAGE_TAG));
		CHECK(has(r, "m ok 0 accordion "));
	}
	// it lists as the accordion's own package does (the factory store's)
	const FactoryStore fs_;
	Board a(s), factory(fs_);
	CHECK(entries_of(a.b, "accordion").size() == entries_of(factory.b, "accordion").size());
}

TEST_CASE("module slots: a presets-only package has nothing for a slot, and is refused before an erase") {
	Store s;
	Board a(s);
	const std::string r = install(a.b, read_file(pkg_path("bowed_presets")));
	INFO(r);
	CHECK(has(r, std::string("m err no image for ") + NSC_PACKAGE_TAG));
	CHECK(console(a.b, "o") == kEmpty);
}

TEST_CASE("module slots: a library of a few MB (a sanitizer's build) has room in a slot, and its package goes in pieces past the host's 4 MB buffer") {
	Store s;
	Board a(s);
	Package p(pkg_path("accordion"));
	p.resize(5 * 1024 * 1024); // (more than the host buffers at once: the upload goes in pieces)
	const std::string r = install(a.b, p.b);
	INFO(r.substr(r.size() > 200 ? r.size() - 200 : 0));
	CHECK(has(r, "m ok 0 accordion "));
	CHECK(has(console(a.b, "o"), "slot 0 accordion "));
	CHECK(has(console(a.b, "z00"), "m erased 0"));
	CHECK(console(a.b, "o") == kEmpty);
}

TEST_CASE("module slots: StcP right after a slot's erase, before a voice runs again, answers that there is no profile") {
	Store s;
	Board a(s);
	sv_advance_ms(a.b, 100); // (strisy, the only engine: its blocks profiled)
	REQUIRE(sv_console_write(a.b, reinterpret_cast<const uint8_t*>("Stcz14StcP"), 10) == 10);
	sv_advance_ms(a.b, kEraseMs + 200);
	const std::string r = drain(a.b);
	CHECK(has(r, "m erased 14\r\n"));
	CHECK(has(r, "profile: none")); // (before: read entries[-1], the voice of a held synth)
}
