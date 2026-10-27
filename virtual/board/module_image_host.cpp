// The virtual board's engine-module images (src/synth/module_loader.hpp, the per-target part):
// a slot's image is this PC's library from the engine package, written to a temporary file for
// the OS loader (which can't load from memory) and opened there; the board runs its image in place
// instead (src/synth/module_image.cpp). Everything else, which slots, the checks, the regions (the
// synth's arenas), is the board's code. A library the OS won't load is refused in the OS's words.
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "module_host.hpp"
#include "module_loader.hpp"
#include "nsc/load.h"

namespace {

struct Image {
	void* handle = nullptr;
	const nsc_component* c = nullptr;
	std::filesystem::path file; // the slot's image as a file (deleted after the unload)
};
Image images[modules::kSlots];

Image& image(int slot) { return images[slot - modules::kFirstSlot]; }

void close_handle(void* h) {
#if defined(_WIN32)
	FreeLibrary(static_cast<HMODULE>(h));
#else
	dlclose(h);
#endif
}

void remove_file(const std::filesystem::path& p) {
	std::error_code ec;
	if (!p.empty()) std::filesystem::remove(p, ec);
}

// the OS's message for the last failed load (one line)
std::string os_error() {
#if defined(_WIN32)
	const DWORD e = GetLastError();
	char buf[512] = "";
	FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, e, 0, buf, sizeof buf, nullptr);
	std::string s = buf;
#else
	const char* m = dlerror();
	std::string s = m ? m : "";
#endif
	for (char& c : s)
		if (c == '\r' || c == '\n') c = ' ';
	while (!s.empty() && s.back() == ' ') s.pop_back();
	return s;
}

// a slot's image as a file the OS loader can open (empty: it couldn't be written)
std::filesystem::path slot_file(int slot, uint32_t size) {
	namespace fs = std::filesystem;
	static unsigned n = 0;
	std::error_code ec;
	const fs::path dir = fs::temp_directory_path(ec) / "striso_virtual";
	fs::create_directories(dir, ec);
#if defined(_WIN32)
	const char* ext = ".dll";
#elif defined(__APPLE__)
	const char* ext = ".dylib";
#else
	const char* ext = ".so";
#endif
	// (unique per loaded copy of the board's code, and per load)
	const fs::path p = dir / ("module_" + std::to_string(reinterpret_cast<uintptr_t>(&n)) + "_" + std::to_string(slot) + "_" + std::to_string(++n) + ext);
	std::vector<uint8_t> bytes(size);
	if (!modules::storage().read(slot, 0, bytes.data(), size)) return {};
	FILE* f = std::fopen(p.string().c_str(), "wb");
	if (!f) return {};
	const bool ok = std::fwrite(bytes.data(), 1, size, f) == size;
	if (std::fclose(f) != 0 || !ok) {
		remove_file(p);
		return {};
	}
	return p;
}

} // namespace

namespace modules {

nsc_entry_fn open_image(int slot, const nscpkg::ModuleHeader& h, Outcome& o) {
	Image& im = image(slot);
	im = Image{};
	im.file = slot_file(slot, h.image_size);
	if (im.file.empty()) {
		o.reason = "module";
		o.detail.s("its image couldn't be written for the loader");
		return nullptr;
	}
#if defined(_WIN32)
	im.handle = static_cast<void*>(LoadLibraryW(im.file.wstring().c_str()));
#else
	im.handle = dlopen(im.file.string().c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
	if (!im.handle) {
		o.reason = "library";
		o.detail.s(os_error().c_str());
		remove_file(im.file);
		im = Image{};
		return nullptr;
	}
#if defined(_WIN32)
	const auto f = reinterpret_cast<nsc_entry_fn>(reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(im.handle), "nsc_entry")));
#else
	const auto f = reinterpret_cast<nsc_entry_fn>(dlsym(im.handle, "nsc_entry"));
#endif
	if (!f) {
		o.reason = "entry";
		close_image(slot);
		return nullptr;
	}
	im.c = f();
	return f;
}

void close_image(int slot) {
	Image& im = image(slot);
	if (im.handle) close_handle(im.handle);
	remove_file(im.file);
	im = Image{};
}

// a loaded module's factory preset: a fresh instance of its own (the PC's heap), at the preset,
// saved under the preset's name
const char* factory_text(int slot, int preset) {
	static char text[8192];
	const nsc_component* c = image(slot).c;
	if (c == nullptr || preset < 0 || preset >= c->desc->num_presets) return nullptr;
	nsc_instance in{};
	if (nsc_instance_new(c, &in) != 0) return nullptr;
	uint32_t n = 0;
	const nsc_config cfg = {48000, 0, 1};
	if (c->init(in.state, in.stream, in.bulk, &cfg) == 0) {
		c->set_preset(in.state, preset);
		n = c->save_preset(in.state, c->desc->presets[preset].name, text, sizeof text);
	}
	nsc_instance_free(&in);
	return n > 0 ? text : nullptr;
}

} // namespace modules

extern "C" void svh_external_free(void) { modules::unload_all(); }
