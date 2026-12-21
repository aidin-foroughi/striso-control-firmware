// A module that faults never takes the board down twice (src/synth/module_fault.hpp), on the virtual
// board: test modules (tests/fault_module/fault_module.c as this PC's library) that fault on purpose
// in init, in their first block or in their 100th, through the virtual board's fault entry (the
// PC's own faults aren't caught: virtual/board/module_image_host.cpp), the rest the board's code.
// The board resets once; the boot after it takes the record (RTC backup registers 24-29), marks the
// slot in its flash, doesn't load it, and starts as every boot does, on the first entry (strisy's;
// the settings' sound may open another). Stco and Stce say it faulted, with its kind, pc and cfsr; the
// next power on boots normally (the slot disabled by its mark); installing the engine again clears it.
// The board's CPU faults for real in the same modules on QEMU (tools/target_render/module_fault.cpp).
// The safe boot (the octave-down button held at power on: src/synth/module_loader.hpp) loads none.
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "nsc/nsc.h"
#include "striso_virtual.h"
#include "test_packages.h"

namespace {

namespace tp = test_packages;

bool has(const std::string& s, const std::string& what) { return s.find(what) != std::string::npos; }

std::string console(sv_board* b, const std::string& cmd) {
	(void)tp::read_all(b);
	const std::string bytes = "Stc" + cmd;
	sv_console_write(b, reinterpret_cast<const uint8_t*>(bytes.data()), static_cast<int32_t>(bytes.size()));
	sv_advance_ms(b, cmd[0] == 'z' ? 40 + 2200 : 40); // (an erase: the board's longest, 2.2 s)
	return tp::read_all(b);
}

sv_state state(sv_board* b) {
	sv_state st{};
	st.size = sizeof st;
	REQUIRE(sv_get_state(b, &st) == 0);
	return st;
}

// the first voice entry of an engine (Stcv), -1: not listed
int first_entry(sv_board* b, const std::string& engine) {
	const std::string list = console(b, "v");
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
		if (name.substr(0, name.find(':')) == engine) return std::atoi(line.c_str() + 2);
	}
	return -1;
}

struct Board {
	sv_board* b;
	explicit Board(const tp::Store& s) {
		const sv_options o = s.options();
		b = sv_create(&o);
		REQUIRE(b != nullptr);
		sv_test(b, SV_TEST_MOTION_OFF, 0);
		sv_advance_ms(b, 1000);
	}
	~Board() { sv_destroy(b); }
	Board(const Board&) = delete;
	Board& operator=(const Board&) = delete;
};

} // namespace

TEST_CASE("module faults: an engine faults in init: one reset, then strisy, the next power on boots so, reinstalled it plays") {
	// "va_fault": a module with the va's id that faults in its init
	const tp::Store s({"va_fault", "modal"});
	{
		Board a(s);
		const int n = first_entry(a.b, "va");
		REQUIRE(n > 0);
		CHECK(sv_select_voice(a.b, n) == 0);
		sv_advance_ms(a.b, 2000); // (the va starts and faults; the reset; the boot after it)
		const sv_state st = state(a.b);
		CHECK(st.resets == 1);
		CHECK(st.voice == 0); // strisy
		CHECK(first_entry(a.b, "strisy") == 0);
		CHECK(first_entry(a.b, "va") == -1);
		CHECK(first_entry(a.b, "modal") > 0);
		const std::string o = console(a.b, "o");
		INFO(o);
		CHECK(has(o, "slot 0 va test "));
		CHECK(has(o, " disabled: faulted (usagefault, pc 0x00000000, cfsr 0x00010000)\r\n"));
		CHECK(has(o, "slot 1 modal "));
		const std::string e = console(a.b, "e");
		INFO(e);
		CHECK(has(e, "e err faulted slot0|usagefault pc 0x00000000 cfsr 0x00010000\r\n"));
		CHECK(has(e, " modal slot1\r\n"));
		// playing on: no second reset
		const int blocks = state(a.b).blocks;
		sv_advance_ms(a.b, 3000);
		CHECK(state(a.b).resets == 1);
		CHECK(state(a.b).blocks > blocks);
	}
	{ // the next power on: the slot disabled by its mark, strisy at once, no reset
		Board a(s);
		sv_advance_ms(a.b, 1000);
		CHECK(state(a.b).resets == 0);
		CHECK(state(a.b).voice == 0);
		CHECK(has(console(a.b, "o"), " disabled: faulted (usagefault, pc 0x00000000, cfsr 0x00010000)\r\n"));
		// the va installed again: into its slot, the mark gone
		const std::string r = tp::install(a.b, tp::bytes(tp::path("va")));
		INFO(r);
		REQUIRE(has(r, "m ok 0 va "));
		const std::string o = console(a.b, "o");
		INFO(o);
		CHECK(!has(o, "faulted"));
		CHECK(has(o, "slot 0 va "));
	}
	Board a(s);
	sv_advance_ms(a.b, 1000);
	CHECK(state(a.b).resets == 0);
	const int va = first_entry(a.b, "va");
	REQUIRE(va > 0);
	CHECK(sv_select_voice(a.b, va) == 0);
	sv_advance_ms(a.b, 1000);
	CHECK(state(a.b).resets == 0); // (the real va: it plays)
	CHECK(state(a.b).voice == va);
}

TEST_CASE("module faults: a module that faults in its first block: one reset, then strisy") {
	const tp::Store s({"va", "fault_first", "modal"});
	{
		Board a(s);
		CHECK(state(a.b).resets == 0);
		const int n = first_entry(a.b, "fault_first");
		REQUIRE(n > 0);
		CHECK(sv_select_voice(a.b, n) == 0);
		sv_advance_ms(a.b, 2000);
		CHECK(state(a.b).resets == 1);
		CHECK(first_entry(a.b, "fault_first") == -1);
		CHECK(state(a.b).voice == 0); // (the first entry, as every boot)
		const std::string o = console(a.b, "o");
		INFO(o);
		CHECK(has(o, "slot 1 fault_first test "));
		CHECK(has(o, " disabled: faulted (busfault, pc 0x00000000, cfsr 0x00008200)\r\n"));
		CHECK(has(console(a.b, "e"), "e err faulted slot1|busfault pc 0x00000000 cfsr 0x00008200\r\n"));
		sv_advance_ms(a.b, 2000);
		CHECK(state(a.b).resets == 1);
	}
	// the next power on: as always
	Board a(s);
	CHECK(state(a.b).resets == 0);
	CHECK(state(a.b).voice == 0);
	CHECK(first_entry(a.b, "fault_first") == -1);
}

TEST_CASE("module faults: a module that faults later, the last that runs: one reset, then round to strisy") {
	const tp::Store s({"va", "fault_later"});
	Board a(s);
	const int n = first_entry(a.b, "fault_later");
	REQUIRE(n > 0);
	CHECK(sv_select_voice(a.b, n) == 0);
	sv_advance_ms(a.b, 50); // (fewer than its 100 blocks)
	CHECK(state(a.b).resets == 0);
	sv_advance_ms(a.b, 2000);
	CHECK(state(a.b).resets == 1);
	CHECK(state(a.b).voice == 0);
	CHECK(has(console(a.b, "o"), "slot 1 fault_later test " + std::to_string(NSC_ABI) + " "));
	CHECK(has(console(a.b, "o"), " disabled: faulted (usagefault, pc 0x00000000, cfsr 0x00020000)\r\n"));
	CHECK(first_entry(a.b, "va") > 0); // (the others play on)
}

TEST_CASE("module faults: a faulted slot's record is taken once, and erasing the slot forgets it") {
	const tp::Store s({"fault_init"});
	Board a(s);
	// (fault_init isn't the power-on engine: it faults when it is chosen)
	const int n = first_entry(a.b, "fault_init");
	REQUIRE(n > 0);
	CHECK(sv_select_voice(a.b, n) == 0);
	sv_advance_ms(a.b, 2000);
	CHECK(state(a.b).resets == 1);
	CHECK(has(console(a.b, "o"), "slot 0 fault_init test "));
	CHECK(console(a.b, "z00").find("m erased 0") != std::string::npos);
	sv_advance_ms(a.b, 3000);
	CHECK(has(console(a.b, "o"), "slot 0 empty\r\n"));
	CHECK(state(a.b).resets == 1);
}

TEST_CASE("the safe boot: octave down held at power on loads no module, strisy plays, the next power on loads them") {
	const tp::Store s({"va", "modal"});
	{
		sv_options o = s.options();
		o.octave_down_held = 1;
		sv_board* b = sv_create(&o);
		REQUIRE(b != nullptr);
		sv_test(b, SV_TEST_MOTION_OFF, 0);
		sv_advance_ms(b, 1000);
		CHECK(state(b).resets == 0);
		CHECK(state(b).voice == 0); // strisy
		CHECK(first_entry(b, "strisy") == 0);
		CHECK(first_entry(b, "va") == -1);
		CHECK(first_entry(b, "modal") == -1);
		const std::string e = console(b, "e");
		INFO(e);
		CHECK(has(e, "e err safe slot0|safe boot: no module is loaded\r\n"));
		CHECK(has(e, "e err safe slot1|safe boot: no module is loaded\r\n"));
		CHECK(!has(e, "e ok"));
		const std::string sl = console(b, "o");
		INFO(sl);
		CHECK(has(sl, "slot 0 va "));
		CHECK(has(sl, "slot 1 modal "));
		CHECK(!has(sl, "disabled")); // (the slots as they were: nothing written)
		sv_advance_ms(b, 3000);
		CHECK(state(b).resets == 0);
		sv_destroy(b);
	}
	Board a(s);
	CHECK(state(a.b).voice == 0);
	CHECK(first_entry(a.b, "va") > 0);
	CHECK(first_entry(a.b, "modal") > 0);
}
