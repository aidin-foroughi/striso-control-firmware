// A fixture engine component: an engine component of the engines repository's (NSC_FIXTURE_BASE, a
// library) under another id (NSC_FIXTURE_ID), title (NSC_FIXTURE_NAME), short name
// (NSC_FIXTURE_SHORT) and colour (NSC_FIXTURE_COLOUR), so the virtual board has an engine that no
// other one of the same id shadows: loadedva (va, the voice keys' tests) and modal2 (modal, the
// preset tests). Everything but the descriptor's id, uid, title, short name and colour, and the
// engine id in the preset texts it saves, is the base component's own.
#include <cstring>
#include <string>

#include "nsc/nsc.h"

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace {
const nsc_component* base = nullptr;
std::string base_id_field;

// the base's text with its engine id ("id": "<base>") as the fixture's
uint32_t save_preset(const void* state, const char* title, char* out, uint32_t capacity) {
	std::string t(capacity + 64, '\0');
	const uint32_t n = base->save_preset(state, title, t.data(), static_cast<uint32_t>(t.size()));
	if (n == 0) return 0;
	t.resize(n);
	const size_t at = t.find(base_id_field);
	if (at != std::string::npos) t.replace(at, base_id_field.size(), "\"id\": \"" NSC_FIXTURE_ID "\"");
	if (t.size() + 1 > capacity) return 0;
	std::memcpy(out, t.c_str(), t.size() + 1);
	return static_cast<uint32_t>(t.size());
}
} // namespace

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
	base = f ? f() : nullptr;
	if (!base) return nullptr;
	c = *base;
	d = *base->desc;
	base_id_field = std::string("\"id\": \"") + base->desc->id + "\"";
	if (base->save_preset) c.save_preset = save_preset;
	d.id = NSC_FIXTURE_ID;
	d.uid = "test.fixture." NSC_FIXTURE_ID;
	d.name = NSC_FIXTURE_NAME;
	d.short_name = NSC_FIXTURE_SHORT;
	d.colour = NSC_FIXTURE_COLOUR;
	c.desc = &d;
	return &c;
}
