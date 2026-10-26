// A fixture engine component for the voice keys' tests (test_voice_keys.cpp): the va component
// (NSC_FIXTURE_BASE, a library of the engines repository's) under another id, short name and
// colour, so the virtual board has an engine with presets that is only loaded, not linked in.
// Everything but the descriptor's id, uid, title, short name and colour is the va component's own.
#include <cstring>

#include "nsc/nsc.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

extern "C" NSC_EXPORT const nsc_component* nsc_entry(void) {
	static nsc_component c;
	static nsc_desc d;
	static bool done = false;
	if (done) return d.magic ? &c : nullptr;
	done = true;
#if defined(_WIN32)
	HMODULE h = LoadLibraryA(NSC_FIXTURE_BASE);
	const auto f = h ? reinterpret_cast<nsc_entry_fn>(reinterpret_cast<void*>(GetProcAddress(h, "nsc_entry"))) : nullptr;
#else
	void* h = dlopen(NSC_FIXTURE_BASE, RTLD_NOW | RTLD_LOCAL);
	const auto f = h ? reinterpret_cast<nsc_entry_fn>(dlsym(h, "nsc_entry")) : nullptr;
#endif
	const nsc_component* base = f ? f() : nullptr;
	if (!base) return nullptr;
	c = *base;
	d = *base->desc;
	d.id = "loadedva";
	d.uid = "test.fixture.loadedva";
	d.name = "Loaded VA";
	d.short_name = "ldva";
	d.colour = 0x103040;
	c.desc = &d;
	return &c;
}
