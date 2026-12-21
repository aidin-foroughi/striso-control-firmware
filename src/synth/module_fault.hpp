// A module that faults never takes the board down twice (doc/install_modules.md "A module that
// faulted"). The same code on the board, on the virtual board and in the QEMU fault test; the
// per-target part is at the end.
//
// While a module's code runs, its slot is known: running_enter() / running_leave() around every
// call into it (the synth thread around its block's calls into the engine, the main thread at boot
// around a slot's nsc_entry and its descriptor's first reads). When the CPU faults (the board's
// HardFault, MemManage, BusFault and UsageFault handlers: module_fault_cm7.cpp) or a module's call
// doesn't return for 2 s (hang_check, from the codec's block interrupt), the slot to blame is the
// one whose image holds the faulting pc, else the one running on the thread that faulted (blame).
// Its record (slot, kind, pc, cfsr) goes where a reset leaves it (backup_write: the board's RTC
// backup registers 24-29; the UF2 bootloader reads and clears BKP0R only), and the board resets.
// A fault nothing blames (the firmware's own, strisy's) is handled as before (the board stops).
//
// The next boot takes the record first thing (take_record: main(); on the board the registers are
// copied in board.c's __early_init, before the clock setup resets the backup domain) and notes it
// in the slot store (module_store.hpp note_fault): this boot the slot is disabled ("faulted
// (<kind>, pc 0x.., cfsr 0x..)"), its module isn't loaded, and the loader marks it in the slot's
// flash (load_all: mark_noted_fault, one flash word of the slot's trailer, programmed once onto
// erased flash: bank 2's rules, only with STRISO_BANK2_WRITES; with the writes off the slot is
// skipped for that boot only). The voice at power on falls back (synth_strisy.cpp): strisy when
// the faulted module was the power-on engine (va), else the next engine that runs. Installing the
// engine again (its slot erased) clears the mark and the note.
#pragma once

#include <stdint.h>

#include "module_store.hpp"

namespace modules {

// the kind a Cortex-M7 fault's CFSR says: MMFSR (bits 0-7) memmanage, BFSR (8-15) busfault, UFSR
// (16-31) usagefault, else (none: a vector table read, a fault escalated with nothing recorded)
// hardfault
FaultKind fault_kind(uint32_t cfsr);

// a call into slot's module starts on this thread, and ends (no calls nest)
void running_enter(int slot);
void running_leave();
// the slot whose module runs now (-1: none)
int running_slot();

// (the fault handler: nothing else runs) the slot to blame for a fault at pc: the one whose image
// holds pc, else, in thread mode, the module running on the faulting thread; -1: none
int blame(uint32_t pc, bool thread_mode, const void* thread);
// slot's fault recorded for the next boot (backup_write)
void record(int slot, FaultKind kind, uint32_t pc, uint32_t cfsr);
// (the codec's block interrupt, every block) true: the module call under way hasn't returned for
// `blocks` blocks (a hang), unless the flash is busy (flash_busy: a bank-2 erase or write stalls
// the code a module runs from its slot)
bool hang_check(uint32_t blocks);

// (at boot, first) the last reset's record taken and cleared; true: it named a slot, now noted
// (module_store.hpp note_fault)
bool take_record();

// --- per target (the board: module_image.cpp; the virtual board: virtual/board/module_image_host.cpp;
// the QEMU test: tools/target_render/module_fault.cpp)
constexpr int kBackupWords = 6;
// the words a reset leaves as they are (the board: RTC->BKP24R..BKP29R; read: as they were when
// this boot started)
void backup_write(const uint32_t (&w)[kBackupWords]);
void backup_read(uint32_t (&w)[kBackupWords]);
// the thread that runs now (the board: ChibiOS' current thread)
const void* current_thread();
// a bank-2 erase or program is under way (the board: FLASH->SR2 BSY, QW or WBNE)
bool flash_busy();
// the reset after a recorded fault
[[noreturn]] void fault_reset();
// (the codec's block interrupt, after hang_check) the running module's hang recorded (kind hang,
// the pc its thread was interrupted at, where known), then the reset
[[noreturn]] void hang();

// The synth thread's stack guard (cfg/chconf.h): kStackGuardBytes no-access for the MPU (region
// kStackGuardRegion, always on) below its working area, kStackFrameRoom bytes apart (the port's
// 32-byte guard, region 7, is the working area's own lowest 32 bytes while the thread runs). A
// frame that jumps the 32 bytes in one step, by up to kStackFrameRoom + kStackGuardBytes, faults in
// it: MemManage, the module running blamed, as any other overflow. The room between is the
// exception frame's (an FP frame: 104 bytes) when a stack that grows a word at a time faults in
// the port's guard: pushed there, nothing else's overwritten and the fault's pc read (the board's
// fault_stack check: CFSR 0x82). base: the guard's start, aligned to its size (an MPU region's).
// The board and the QEMU test: module_fault_cm7.cpp; the virtual board: nothing (no MPU).
constexpr uint32_t kStackGuardBytes = 1024;
constexpr uint32_t kStackFrameRoom = 128;
constexpr uint32_t kStackGuardRegion = 5; // (6: the nocache SRAM3, cfg/mcuconf.h; 7: the port's)
static_assert(kStackGuardBytes >= 32 && (kStackGuardBytes & (kStackGuardBytes - 1)) == 0, "an MPU region: a power of two, 32 bytes or more");
void stack_guard_on(const void* base);

} // namespace modules
