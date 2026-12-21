// The engine modules the synth loads: see module_loader.hpp. The same code on the board and on the
// virtual board; only opening an image is the target's (open_image).
#include "module_loader.hpp"

#include <string.h>

#include "module_fault.hpp"
#include "module_host.hpp"

namespace modules {

namespace {

Outcome outcomes[kSlots];
int loaded = -1; // outcomes so far; -1: not looked yet

// a slot's module header against the component its image gives
bool described(const nsc_desc& d, const nscpkg::ModuleHeader& h) {
	return strncmp(d.id, h.id, sizeof h.id) == 0 && d.schema_hash == h.schema_hash && d.hot_bytes == h.hot_bytes &&
	    d.stream_bytes == h.stream_bytes && d.bulk_bytes == h.bulk_bytes && d.max_voices == h.max_voices && d.channels == h.channels;
}

} // namespace

int load_all(bool safe) {
	if (loaded >= 0) return loaded;
	loaded = 0;
	// the module the last reset was for, marked in its slot's flash (module_fault.hpp)
	(void)mark_noted_fault(storage());
	for (int k = 0; k < kSlots; k++) {
		const SlotInfo& in = inspect(storage(), k, target());
		if (in.faulted) { // (Stce: "e err faulted slot<k>|<kind> pc 0x.. cfsr 0x..")
			Outcome& o = outcomes[loaded++];
			o = Outcome{};
			o.slot = k;
			o.reason = "faulted";
			hex(hex(o.detail.s(fault_name(in.kind)).s(" pc "), in.pc).s(" cfsr "), in.cfsr);
			continue;
		}
		if (in.state != SlotState::ok) continue;
		Outcome& o = outcomes[loaded++];
		o = Outcome{};
		o.slot = k;
		if (safe) { // (Stce: "e err safe slot<k>|safe boot: no module is loaded")
			o.reason = "safe";
			o.detail.s("safe boot: no module is loaded");
			continue;
		}
		const nsc_entry_fn f = open_image(k, in.header, o);
		if (!f) {
			if (!o.reason) o.reason = "module";
			continue;
		}
		// (its code, and its descriptor read through its pointers: a fault here is the module's)
		running_enter(k);
		const nsc_component* c = f();
		if (!c || !c->desc || c->desc->magic != NSC_MAGIC) {
			o.reason = "component";
		} else if (c->desc->abi != NSC_ABI) {
			o.reason = "abi";
			o.detail.u(c->desc->abi).s(" ").u(NSC_ABI);
		} else if (c->desc->max_voices < target().voices) {
			o.reason = "voices";
			o.detail.u(static_cast<uint32_t>(c->desc->max_voices)).s(" ").u(static_cast<uint32_t>(target().voices));
		} else if (!described(*c->desc, in.header)) {
			o.reason = "module";
			o.detail.s("not the component its header describes");
		} else {
			running_leave();
			o.c = c;
			continue;
		}
		running_leave();
		close_image(k);
	}
	return loaded;
}

int outcome_count() { return loaded > 0 ? loaded : 0; }

const Outcome& outcome(int i) { return outcomes[i]; }

void unload_all() {
	for (int i = 0; i < loaded; i++)
		if (outcomes[i].c) close_image(outcomes[i].slot);
	loaded = -1;
}

} // namespace modules
