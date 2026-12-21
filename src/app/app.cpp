/*
 * The application (was main.c, by Piers Titus van der Torren): the boot sequence, the threads
 * (app_threads.h: one table of every thread, started from here and read by the build's checks),
 * the blinker and the main thread's loop. main() itself, the .fwinfo record and config.h's
 * definitions are in start.c (C: they are byte for byte what main.c built).
 *
 * This file is part of Striso Control: free software under the GNU General Public License,
 * version 3 or later (see COPYING).
 */
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <type_traits>

#include "ch.h"
#include "hal.h"

extern "C" {
#include "aux_jack.h"
#include "button_read.h"
#include "codec.h"
#include "config.h"
#include "key_scanner.h"
#include "led.h"
#include "messaging.h"
#include "motionsensor.h"
#include "pconnection.h"
#include "presets.h"
#include "synth.h"
}

#include "app.h"
#include "app_threads.h"
#include "bank2_flash.h"

namespace {

// the LED flash thread
THD_WORKING_AREA(waBlinker, 128);
void Blinker(void* arg) {
	(void)arg;
	chRegSetThreadName("blinker");
	while (true) {
		chThdSleepMilliseconds(300);
		palSetLine(LINE_LED1);
		chThdSleepMilliseconds(300);
		palClearLine(LINE_LED1);
	}
}

void blinker_start() { chThdCreateStatic(waBlinker, sizeof(waBlinker), NORMALPRIO, Blinker, nullptr); }

struct ThreadSpec {
	const char* name;
	std::size_t stack;
	tprio_t prio;
	void (*start)(); // nullptr: the kernel's own
	bool kernel;     // (start is nullptr: known at compile time, unlike a function's address)
};

#define STRISO_THREAD_ID(id, ...) id,
enum class Thread : std::size_t { STRISO_THREADS(STRISO_THREAD_ID) };
#undef STRISO_THREAD_ID

#define STRISO_THREAD_SPEC(id, name, stack, prio, start, ...) ThreadSpec{name, stack, prio, start, std::is_same_v<decltype(start), std::nullptr_t>},
constexpr ThreadSpec kThreads[] = {STRISO_THREADS(STRISO_THREAD_SPEC)};
#undef STRISO_THREAD_SPEC

constexpr const ThreadSpec& spec(Thread t) { return kThreads[static_cast<std::size_t>(t)]; }

// every row the boot starts (all but the kernel's own)
constexpr uint32_t startable() {
	uint32_t m = 0;
	for (std::size_t i = 0; i < std::size(kThreads); i++) {
		if (!kThreads[i].kernel) m |= 1u << i;
	}
	return m;
}
static_assert(std::size(kThreads) <= 32);
uint32_t started = 0;

// one thread's start, from its row: each row once (the asserts are on in the board's build). A
// template, so the row's start is a direct call (no call through the table for the stack check)
template <Thread t>
void start() {
	static_assert(!spec(t).kernel, "app: the kernel starts this thread");
	constexpr uint32_t bit = 1u << static_cast<std::size_t>(t);
	chDbgAssert((started & bit) == 0, "app: a thread started twice");
	started |= bit;
	constexpr void (*fn)() = spec(t).start;
	fn();
}

// the working areas app.cpp owns are its rows' sizes
static_assert(sizeof(waBlinker) == THD_WORKING_AREA_SIZE(spec(Thread::blinker).stack));

// The watchdog: the H7's IWDG1, clocked by the LSI (32 kHz; 29.5 to 34 kHz over voltage and
// temperature), resets the board unless the main loop feeds it within 32.8 s (30.8 to 35.5 s). The
// loop feeds it only after the synth thread has rendered a block since its last feed, so it catches
// both: a thread at or above main's priority that never yields (main never runs: an engine or a
// driver spinning, a halt, a fault nothing blames, which ends in an endless loop), and a synth
// thread that never wakes (no block: the sound stops). A module's own hang is caught first, in 2 s
// with the module blamed (module_fault.hpp hang_check); one with the interrupts off only by this.
// Its period is above the longest the loop is held on purpose: a console command's bank-2 erase
// and the program-back of the sector's other slots. The erase's wait is given up at
// bank2::kEraseTimeoutMs, but the controller can't abort an erase, and the read-back after it
// stalls until the erase ends: the loop is held for the whole erase. The period covers an erase of
// ten times the H743's longest (bank2::kEraseMsMax) and 3 s of programming, at the LSI's fastest;
// a controller busier than that is broken, and the reset is its end. Started at the boot's start
// (the boot is well under it, an erase included). Once started, only a reset stops it: the UF2
// bootloader, entered through a reset, runs without it.
constexpr uint32_t kWatchdogPrescaler = 6; // PR: LSI / 256 (125 Hz)
constexpr uint32_t kWatchdogTicks = 4096;  // 32.8 s at 32 kHz (RLR: the ticks less one, at most 4095)
static_assert(uint64_t{kWatchdogTicks} * 256 * 1000 / 34000 > 10 * bank2::kEraseMsMax + 3000,
    "the watchdog: above an erase of ten times the longest, then its programming, at the LSI's fastest");
constexpr WDGConfig kWatchdog = {kWatchdogPrescaler, kWatchdogTicks - 1, 0xfff /* WINR: no window */};

uint32_t watchdog_blocks = 0; // the synth's block count at the last feed

void watchdog_start() {
	watchdog_blocks = synth_blocks();
	wdgStart(&WDGD1, &kWatchdog);
}

// the main loop's: the watchdog fed once the synth has rendered a block since the last feed
void watchdog_feed() {
	const uint32_t b = synth_blocks();
	if (b == watchdog_blocks) return;
	watchdog_blocks = b;
	wdgReset(&WDGD1);
}

} // namespace

// main's stack (1 KB) is the deepest of its paths plus a margin (cmake/firmware_checks.cmake), and
// tools/stackcheck.py counts a function's frame whole. main (start.c) inlines app_run, so what
// app_run inlines is in a frame on every one of those paths: the boot and each step of the loop
// are out of line, each in its own frame.
namespace {

// The boot, in the order the board has always started (the codec before the synth, the LED ramp
// before the jack, the synth control's settings before the keys): up to the synth control's
// settings, which app_run calls in a frame of their own (the start preset's MIDI is the boot's
// deepest path), then boot_end.
__attribute__((noinline)) void boot() {
	watchdog_start();

	// Enable the headphone amp to stop noise at boot with some amps
	palSetLine(LINE_HP_EN);

	led_init();
	led_rgb(0x000800);

	InitPConnection();

	start<Thread::control>(); // the keys to the synth and the binary stream (control_thread.cpp)
	start<Thread::blinker>();

	codec_init(SAMPLERATE);
	// The safe boot (module_loader.hpp: no engine module is loaded): the octave-down button (the one
	// the key stream calls IDC_OCT_DOWN, whatever the layout's flip makes it do) held at power on.
	// Not the settings button: held at power on, that one starts the UF2 bootloader.
	const bool safe = !palReadLine(LINE_BUTTON_DOWN); // (pulled up: held reads low)
	synth_set_safe_boot(safe);
	start<Thread::synth>();

	// the start's ramp: green, blue for the safe boot
	for (int i = 8; i < 168; i++) {
		led_rgb3(0, safe ? 0 : i, safe ? i : 0);
		chThdSleepMilliseconds(1);
	}

	start<Thread::auxjack>();
	presets_init(); // (before the settings: the start preset may bring a sound)
}

// the boot's rest, after the synth control's settings
__attribute__((noinline)) void boot_end() {
	// Send initial configuration MIDI
	midi_config();

	start<Thread::scan_dump>(); // the raw recordings' dump (StcR), before the scanner as always
	start<Thread::read_buttons>();
	start<Thread::motion>();
	chDbgAssert(started == startable(), "app: a thread of app_threads.h was not started");
}

// a step, out of line (LTO would inline them all into main)
template <void (*step)()>
__attribute__((noinline)) void out_of_line() {
	step();
}

} // namespace

// the boot, then the main loop
void app_run(void) {
	boot();
	out_of_line<synth_control_init>();
	boot_end();
	while (true) {
		chThdSleepMilliseconds(2);
		out_of_line<synth_tick>();
		out_of_line<led_tick>();
		PExReceive(); // (its parts are out of line: console.cpp)
		out_of_line<presets_poll>();
		out_of_line<watchdog_feed>();
	}
}
