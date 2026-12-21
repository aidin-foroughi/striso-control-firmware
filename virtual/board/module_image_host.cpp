// The virtual board's engine-module images (src/synth/module_loader.hpp, the per-target part):
// a slot's image is this PC's library from the engine package, written to a temporary file for
// the OS loader (which can't load from memory) and opened there; the board runs its image in place
// instead (src/synth/module_image.cpp). Everything else, which slots, the checks, the regions (the
// synth's arenas), is the board's code. A library the OS won't load is refused in the OS's words.
//
// And the virtual board's part of a module's fault (src/synth/module_fault.hpp): the record in the
// RTC backup registers 24-29 (sv_shared's: a reset keeps them), the reset. The PC's own faults
// aren't caught (a library that crashes takes its process with it); a test module stands for the
// CPU's fault instead: a library that exports `nsc_test_fault` (a function pointer, NULL until
// set) gets the virtual board's fault entry there, and calls it with the CFSR the board's fault
// would have (tests: virtual/tests/test_module_faults.cpp, the module tests/fault_module/).
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

#include "ch.h"
#include "hal.h"

#include "module_fault.hpp"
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

Image& image(int slot) { return images[slot]; }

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
#if defined(_WIN32)
	const unsigned long process = GetCurrentProcessId();
#else
	const unsigned long process = static_cast<unsigned long>(getpid());
#endif
	// Unique per process, per loaded copy of the board's code and per load. (The copy's address
	// alone was not unique across processes: two at once, under ctest -j, could pick the same name
	// and one rewrote the library the other had mapped, in place. On macOS that killed the other
	// process, or under Rosetta gave a render low bits apart: a different test each run.) A file
	// left at the name by a process gone (its pid reused) is removed first, never written over in
	// place: the new image is a new file.
	const fs::path p = dir / ("module_" + std::to_string(process) + "_" + std::to_string(reinterpret_cast<uintptr_t>(&n)) + "_" + std::to_string(slot) + "_" + std::to_string(++n) + ext);
	std::vector<uint8_t> bytes(size);
	if (!modules::storage().read(slot, 0, bytes.data(), size)) return {};
	remove_file(p);
	FILE* f = std::fopen(p.string().c_str(), "wb");
	if (!f) return {};
	const bool ok = std::fwrite(bytes.data(), 1, size, f) == size;
	if (std::fclose(f) != 0 || !ok) {
		remove_file(p);
		return {};
	}
	return p;
}

// a test module's fault (nsc_test_fault): as the board's fault handler takes the CPU's fault in
// the module's code, on the thread that runs it (module_fault_cm7.cpp; no pc here: 0), then the
// reset; a fault nothing blames stops the board, as there
void test_fault(uint32_t cfsr) {
	const int slot = modules::blame(0, true, modules::current_thread());
	if (slot < 0) chSysHalt("fault");
	modules::record(slot, modules::fault_kind(cfsr), 0, cfsr);
	modules::fault_reset();
}

void* symbol(void* handle, const char* name) {
#if defined(_WIN32)
	return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle), name));
#else
	return dlsym(handle, name);
#endif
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
	const auto f = reinterpret_cast<nsc_entry_fn>(symbol(im.handle, "nsc_entry"));
	if (auto* hook = static_cast<void (**)(uint32_t)>(symbol(im.handle, "nsc_test_fault"))) *hook = &test_fault;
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

// --- a module's fault (module_fault.hpp) ---------------------------------------------------------

void backup_write(const uint32_t (&w)[kBackupWords]) {
	PWR->CR1 = PWR->CR1 | PWR_CR1_DBP;
	for (int i = 0; i < kBackupWords; i++) (&RTC->BKP24R)[i] = w[i];
}

void backup_read(uint32_t (&w)[kBackupWords]) {
	for (int i = 0; i < kBackupWords; i++) w[i] = (&RTC->BKP24R)[i];
}

const void* current_thread() { return chThdGetSelfX(); }

bool flash_busy() { return false; } // (the virtual board's flash runs no code: nothing stalls)

void fault_reset() { NVIC_SystemReset(); }
// (no MPU here: a module on the virtual board is this PC's code, its stack the host thread's)
void stack_guard_on(const void* /*base*/) {}

// (never: the codec's interrupt comes between threads here, never while a module's call runs)
void hang() {
	if (running_slot() >= 0) record(running_slot(), FaultKind::hang, 0, 0);
	fault_reset();
}

} // namespace modules

extern "C" void svh_external_free(void) { modules::unload_all(); }
