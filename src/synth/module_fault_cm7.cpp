// The Cortex-M7's fault handlers (module_fault.hpp): HardFault, MemManage, BusFault and UsageFault
// (ChibiOS' vectors.S has them weak), on the board and in the QEMU fault test. Each takes the
// stack its exception frame is on (EXC_RETURN bit 2: the process stack, a thread's, or the main
// stack, an interrupt's) and goes to module_fault_entry: the frame's pc, the fault's status, the
// slot to blame (module_fault.hpp blame). A module's fault is recorded and the board resets; any
// other fault ends where it always did, in an endless loop (the board stops).
#include <stdint.h>

#include "module_fault.hpp"

namespace {

// the System Control Block's fault status (ARMv7-M): CFSR (MMFSR, BFSR, UFSR), HFSR
volatile uint32_t& reg(uint32_t a) { return *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(a)); } // NOLINT(performance-no-int-to-ptr)
constexpr uint32_t kCfsr = 0xE000ED28u;
// a fault while the exception frame was pushed (MSTKERR, MLSPERR, STKERR, LSPERR): no frame to read
constexpr uint32_t kStacking = (1u << 4) | (1u << 5) | (1u << 12) | (1u << 13);

} // namespace

// frame: the exception frame (r0 r1 r2 r3 r12 lr pc xpsr); exc_return: the handler's lr
extern "C" __attribute__((used, noreturn)) void module_fault_entry(const uint32_t* frame, uint32_t exc_return) {
	const uint32_t cfsr = reg(kCfsr);
	const uint32_t pc = (cfsr & kStacking) ? 0u : frame[6];
	const bool thread_mode = (exc_return & 8u) != 0;
	const int slot = modules::blame(pc, thread_mode, modules::current_thread());
	if (slot >= 0) {
		modules::record(slot, modules::fault_kind(cfsr), pc, cfsr);
		modules::fault_reset();
	}
	for (;;) {
	}
}

// MPU_RNR/RBAR/RASR (ARMv7-M), with the interrupts off: a context switch between them (the port
// moves region 7 through MPU_RNR) would set another region
void modules::stack_guard_on(const void* base) {
	constexpr uint32_t kSize = static_cast<uint32_t>(__builtin_ctz(kStackGuardBytes)) - 1u; // RASR SIZE: 2^(SIZE+1) bytes
	const uint32_t at = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(base));
	if (at % kStackGuardBytes != 0) {
		for (;;) { // (the region would sit elsewhere: the board stops at boot rather than run unguarded)
		}
	}
	uint32_t primask = 0;
	__asm volatile("mrs %0, primask\n cpsid i"
	               : "=r"(primask)::"memory");
	reg(0xE000ED98u) = kStackGuardRegion;                           // MPU_RNR
	reg(0xE000ED9Cu) = at;                                          // MPU_RBAR
	reg(0xE000EDA0u) = (1u << 28) | (1u << 19) | (kSize << 1) | 1u; // MPU_RASR: XN, AP no access, TEX 1 (normal, non-cacheable), on
	__asm volatile("dsb\n isb\n msr primask, %0" ::"r"(primask)
	               : "memory");
}

#define STRISO_FAULT_HANDLER(name) \
	extern "C" __attribute__((naked, used)) void name(void) { \
		__asm volatile("tst lr, #4      \n" \
		               "ite eq          \n" \
		               "mrseq r0, msp   \n" \
		               "mrsne r0, psp   \n" \
		               "mov r1, lr      \n" \
		               "b module_fault_entry \n"); \
	}
STRISO_FAULT_HANDLER(HardFault_Handler)
STRISO_FAULT_HANDLER(MemManage_Handler)
STRISO_FAULT_HANDLER(BusFault_Handler)
STRISO_FAULT_HANDLER(UsageFault_Handler)
#undef STRISO_FAULT_HANDLER
