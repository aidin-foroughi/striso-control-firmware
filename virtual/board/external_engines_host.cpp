// The virtual board's loaded engines (src/synth/synth_external.h): every library file in
// sv_options.engine_dir (.dll / .dylib / .so), tried at the synth's first look (its voice list
// at boot) in file name order, after the compiled-in engines, then the module of every
// engine-module slot that passes its checks (module_store.cpp inspect(): "ok" in Stco), in slot
// order: its image, this PC's library from the package, written to a temporary file for the OS
// loader, and refused ("module") if it isn't the component its module header describes. A file
// loads, or is refused for one reason, kept with the OS's own words when the OS would not load
// it; Stce reports them all (synth_engines_report: striso-live docs/flows.md section 10; a slot's
// as "slot <k>"). The loaded ones get their regions from the heap (this is the PC) and are freed
// with the board.
#include <algorithm>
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

#include "chprintf.h"
#include "fw_api.h"
#include "module_host.hpp"
#include "nsc/load.h"
#include "sv_host.h"
#include "synth.h"
#include "synth_external.h"

namespace {

struct Loaded {
	void* handle = nullptr;
	nsc_instance in{};
	std::vector<strisy::ParamDesc> params;
	std::vector<float> values;
	SynthExternal x{};
	std::filesystem::path temp; // a slot's image as a file (deleted after the unload)
};

// one library file's outcome
struct Outcome {
	std::string file;
	Loaded* loaded = nullptr; // (ok)
	const char* reason = nullptr;
	std::string detail;
};

std::vector<Outcome> outcomes;
std::vector<Loaded*> loaded;
bool scanned = false;

void close(void* h) {
#if defined(_WIN32)
	FreeLibrary(static_cast<HMODULE>(h));
#else
	dlclose(h);
#endif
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

void remove_file(const std::filesystem::path& p) {
	std::error_code ec;
	if (!p.empty()) std::filesystem::remove(p, ec);
}

// a slot's module header against the component its library gives
bool described(const nsc_desc& d, const nscpkg::ModuleHeader& h) {
	return std::strncmp(d.id, h.id, sizeof h.id) == 0 && d.schema_hash == h.schema_hash && d.state_bytes == h.state_bytes &&
	    d.fast_bytes == h.fast_bytes && d.large_bytes == h.large_bytes && d.max_voices == h.max_voices && d.channels == h.channels;
}

// header: a slot's module header (nullptr: a library of engine_dir); temp: the slot's file
void try_load(Outcome& o, const std::filesystem::path& p, const nscpkg::ModuleHeader* header = nullptr,
    const std::filesystem::path& temp = {}) {
#if defined(_WIN32)
	void* h = static_cast<void*>(LoadLibraryW(p.wstring().c_str()));
#else
	void* h = dlopen(p.string().c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
	if (!h) {
		o.reason = "library";
		o.detail = os_error();
		remove_file(temp);
		return;
	}
#if defined(_WIN32)
	const auto f = reinterpret_cast<nsc_entry_fn>(reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(h), "nsc_entry")));
#else
	const auto f = reinterpret_cast<nsc_entry_fn>(dlsym(h, "nsc_entry"));
#endif
	const nsc_component* c = f ? f() : nullptr;
	if (!f) o.reason = "entry";
	else if (!c || !c->desc || c->desc->magic != NSC_MAGIC) o.reason = "component";
	else if (c->desc->abi != NSC_ABI) {
		o.reason = "abi";
		o.detail = std::to_string(c->desc->abi) + " " + std::to_string(NSC_ABI);
	} else if (c->desc->max_voices < VOICECOUNT) {
		o.reason = "voices";
		o.detail = std::to_string(c->desc->max_voices) + " " + std::to_string(VOICECOUNT);
	} else if (header && !described(*c->desc, *header)) {
		o.reason = "module";
		o.detail = "not the component its header describes";
	}
	if (o.reason) {
		close(h);
		remove_file(temp);
		return;
	}
	auto* l = new Loaded{};
	l->handle = h;
	l->temp = temp;
	if (nsc_instance_new(c, &l->in) != 0) {
		o.reason = "memory";
		close(h);
		remove_file(temp);
		delete l;
		return;
	}
	const nsc_desc& d = *c->desc;
	for (int i = 0; i < d.num_params; i++)
		l->params.push_back({d.params[i].name, d.params[i].group, d.params[i].min, d.params[i].max, static_cast<strisy::ParamKind>(d.params[i].kind)});
	l->values.assign(static_cast<size_t>(d.num_params) + 1, 0.0f);
	l->x = {c, l->in.state, l->in.fast, l->in.large, l->params.data(), l->values.data(), -1, 0, 0};
	o.loaded = l;
	loaded.push_back(l);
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
	std::vector<uint8_t> image(size);
	if (!modules::storage().read(slot, 0, image.data(), size)) return {};
	FILE* f = std::fopen(p.string().c_str(), "wb");
	if (!f) return {};
	const bool ok = std::fwrite(image.data(), 1, size, f) == size;
	if (std::fclose(f) != 0 || !ok) {
		remove_file(p);
		return {};
	}
	return p;
}

void scan() {
	scanned = true;
	if (!svh_shared) return;
	namespace fs = std::filesystem;
	if (svh_shared->engine_dir[0] != '\0') {
		std::error_code ec;
		std::vector<fs::path> libs;
		for (const auto& f : fs::directory_iterator(fs::u8path(svh_shared->engine_dir), ec)) {
			const std::string ext = f.path().extension().string();
			if (ext == ".dll" || ext == ".dylib" || ext == ".so") libs.push_back(f.path());
		}
		std::sort(libs.begin(), libs.end(), [](const fs::path& a, const fs::path& b) { return a.filename().string() < b.filename().string(); });
		for (const fs::path& p : libs) {
			Outcome o;
			o.file = p.filename().string();
			try_load(o, p);
			outcomes.push_back(o);
		}
	}
	for (int k = modules::kFirstSlot; k < modules::kFirstSlot + modules::kSlots; k++) {
		const modules::SlotInfo in = modules::inspect(modules::storage(), k, modules::target());
		if (in.state != modules::SlotState::ok) continue;
		Outcome o;
		o.file = "slot " + std::to_string(k);
		const fs::path p = slot_file(k, in.header.image_size);
		if (p.empty()) {
			o.reason = "module";
			o.detail = "its image couldn't be written for the loader";
		} else {
			try_load(o, p, &in.header, p);
		}
		outcomes.push_back(o);
	}
}

} // namespace

int synth_external_count(void) {
	if (!scanned) scan();
	return static_cast<int>(loaded.size());
}

SynthExternal* synth_external(int i) {
	if (!scanned) scan();
	return i >= 0 && i < static_cast<int>(loaded.size()) ? &loaded[static_cast<size_t>(i)]->x : nullptr;
}

uint32_t synth_external_preset_text(int i, int preset, char* out, uint32_t cap) {
	const SynthExternal* x = synth_external(i);
	if (x == nullptr || preset < 0 || preset >= x->c->desc->num_presets) return 0;
	// a fresh instance of its own (the PC's heap), at the preset, saved under the preset's name
	nsc_instance in{};
	if (nsc_instance_new(x->c, &in) != 0) return 0;
	uint32_t n = 0;
	if (x->c->init(in.state, in.fast, in.large, 48000, 1) == 0) {
		x->c->set_preset(in.state, preset);
		n = x->c->save_preset(in.state, x->c->desc->presets[preset].name, out, cap);
	}
	nsc_instance_free(&in);
	return n;
}

// Stce: "e engines <abi> <files>", a line per file ("e ok <first> <count> <rrggbb> <id> <file>" or
// "e err <reason> <file>|<detail>"), "e end"
void synth_engines_report(void* chp) {
	auto* out = static_cast<BaseSequentialStream*>(chp);
	if (!scanned) scan();
	chprintf(out, "e engines %d %d\r\n", NSC_ABI, static_cast<int>(outcomes.size()));
	for (const Outcome& o : outcomes) {
		if (o.loaded) {
			const SynthExternal& x = o.loaded->x;
			const nsc_desc& d = *x.c->desc;
			if (x.count > 0) {
				const uint32_t led = d.led; // ABI 3: every engine declares its colour
				chprintf(out, "e ok %d %d %06lx %s %s\r\n", x.first, x.count, static_cast<unsigned long>(led & 0xffffffu), d.id, o.file.c_str());
			}
			if (x.left_out > 0) chprintf(out, "e err full %s|%d\r\n", o.file.c_str(), x.left_out);
		} else {
			chprintf(out, "e err %s %s|%s\r\n", o.reason, o.file.c_str(), o.detail.c_str());
		}
	}
	chprintf(out, "e end\r\n");
}

extern "C" void svh_external_free(void) {
	for (Loaded* l : loaded) {
		nsc_instance_free(&l->in);
		close(l->handle);
		remove_file(l->temp);
		delete l;
	}
	loaded.clear();
	outcomes.clear();
	scanned = false;
}
