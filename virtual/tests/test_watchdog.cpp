// The board's watchdog (src/app/app.cpp: the H7's IWDG1, 32.8 s at its LSI's 32 kHz), on the
// virtual board (its IWDG: virtual/hal/hal.c): started at the boot, fed by the main loop once the
// synth has rendered a block since the last feed, so the board resets when either stops (the main
// loop held, or no block: SV_TEST_CODEC_STALL), and never while the main loop is held by an erase
// (the board gives its wait up at 6 s, bank2::kEraseTimeoutMs, but its read-back stalls until the
// erase ends) of up to ten times the H743's longest (bank2::kEraseMsMax).
#include <string>

#include "doctest/doctest.h"
#include "striso_virtual.h"
#include "test_packages.h"

namespace {

namespace tp = test_packages;

sv_state state(sv_board* b) {
	sv_state st{};
	st.size = sizeof st;
	REQUIRE(sv_get_state(b, &st) == 0);
	return st;
}

struct Board {
	sv_board* b;
	explicit Board(const sv_options* o = nullptr) {
		b = sv_create(o);
		REQUIRE(b != nullptr);
		sv_test(b, SV_TEST_MOTION_OFF, 0);
	}
	~Board() { sv_destroy(b); }
	Board(const Board&) = delete;
	Board& operator=(const Board&) = delete;
};

// a module slot erased over the console (Stcz: the main thread waits for it)
std::string erase_slot(sv_board* b, int ms) {
	(void)tp::read_all(b);
	const std::string cmd = "Stcz00";
	sv_console_write(b, reinterpret_cast<const uint8_t*>(cmd.data()), static_cast<int32_t>(cmd.size()));
	sv_advance_ms(b, ms);
	return tp::read_all(b);
}

} // namespace

TEST_CASE("the watchdog: started at the boot, 32.8 s, fed while the board plays: no reset") {
	Board a;
	CHECK(sv_test(a.b, SV_TEST_WATCHDOG_MS, 0) == 32768);
	sv_advance_ms(a.b, 34000); // (past its first period)
	CHECK(state(a.b).resets == 0);
}

TEST_CASE("the watchdog: a synth that renders nothing resets the board in 32.8 s, once") {
	Board a;
	sv_advance_ms(a.b, 1000);
	REQUIRE(state(a.b).resets == 0);
	CHECK(sv_test(a.b, SV_TEST_CODEC_STALL, 1) == 0);
	const int blocks = state(a.b).blocks;
	sv_advance_ms(a.b, 32700);
	CHECK(state(a.b).blocks == blocks); // (no block since: the main loop runs on, unfed)
	CHECK(state(a.b).resets == 0);
	sv_advance_ms(a.b, 200);
	CHECK(state(a.b).resets == 1);
	// the boot after it: the codec runs again, the board plays on and feeds it: no second reset a
	// period later
	sv_advance_ms(a.b, 34000);
	CHECK(state(a.b).resets == 1);
	CHECK(state(a.b).blocks > 0);
}

TEST_CASE("the watchdog: the main loop held through an erase of ten times the longest: no reset, past its period: the reset") {
	const tp::Store s({"va"});
	const sv_options o = s.options();
	Board a(&o);
	sv_advance_ms(a.b, 1000);
	CHECK(sv_test(a.b, SV_TEST_FLASH_ERASE_MS, 6000) == 0);
	CHECK(erase_slot(a.b, 6100) == "m erased 0\r\n");
	// an erase ten times the H743's longest: the board gives its wait up at 6 s, and its read-back
	// waits for the erase's end (before: the watchdog, at 10 s, reset the board in it)
	CHECK(sv_test(a.b, SV_TEST_FLASH_ERASE_MS, 22000) == 0);
	(void)erase_slot(a.b, 22100);
	sv_advance_ms(a.b, 12000); // (past where the last feed before the erase would have run out)
	CHECK(state(a.b).resets == 0);
	// a controller busy past the period: broken, the reset is its end
	CHECK(sv_test(a.b, SV_TEST_FLASH_ERASE_MS, 34000) == 0);
	(void)erase_slot(a.b, 33500);
	CHECK(state(a.b).resets == 1);
}
