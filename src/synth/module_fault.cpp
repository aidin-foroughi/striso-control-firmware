// A module that faults never takes the board down twice: see module_fault.hpp.
#include "module_fault.hpp"

#include <atomic>

#include "module_host.hpp"

namespace modules {

namespace {

// the call under way: its slot (-1: none), the thread it runs on, and a count that moves at every
// enter and leave (the hang check's sign of progress)
volatile int run_slot = -1;
const void* volatile run_thread = nullptr;
volatile uint32_t run_seq = 0;

// the hang check's (the codec's interrupt only)
uint32_t hang_seq = 0, hang_blocks = 0;

// the record: "MFLT", the slot and the kind, pc, cfsr, 0, and a check over them
constexpr uint32_t kFaultRecordMagic = 0x544c464du;
constexpr uint32_t rotl(uint32_t v, int n) { return v << n | v >> (32 - n); }
constexpr uint32_t check(const uint32_t (&w)[kBackupWords]) {
	return 0xa5c3e187u ^ w[0] ^ rotl(w[1], 7) ^ rotl(w[2], 13) ^ rotl(w[3], 19) ^ rotl(w[4], 25);
}

} // namespace

FaultKind fault_kind(uint32_t cfsr) {
	if (cfsr & 0x000000ffu) return FaultKind::memmanage;
	if (cfsr & 0x0000ff00u) return FaultKind::busfault;
	if (cfsr & 0xffff0000u) return FaultKind::usagefault;
	return FaultKind::hardfault;
}

void running_enter(int slot) {
	run_thread = current_thread();
	std::atomic_signal_fence(std::memory_order_seq_cst); // (the thread before the slot: blame reads the slot first)
	run_slot = slot;
	run_seq = run_seq + 1;
}

void running_leave() {
	run_slot = -1;
	run_seq = run_seq + 1;
}

int running_slot() { return run_slot; }

int blame(uint32_t pc, bool thread_mode, const void* thread) {
	Storage& s = storage();
	for (int k = kFirstSlot; k < kFirstSlot + kSlots; k++) {
		const uint32_t base = s.base(k);
		if (base != 0 && pc - base < s.slot_bytes()) return k;
	}
	const int k = run_slot;
	return k >= 0 && thread_mode && thread == run_thread ? k : -1;
}

void record(int slot, FaultKind kind, uint32_t pc, uint32_t cfsr) {
	uint32_t w[kBackupWords] = {kFaultRecordMagic, static_cast<uint32_t>(slot) | static_cast<uint32_t>(kind) << 8, pc, cfsr, 0, 0};
	w[5] = check(w);
	backup_write(w);
}

bool hang_check(uint32_t blocks) {
	const uint32_t seq = run_seq;
	if (run_slot < 0 || flash_busy() || seq != hang_seq) {
		hang_seq = seq;
		hang_blocks = 0;
		return false;
	}
	return ++hang_blocks >= blocks;
}

bool take_record() {
	uint32_t w[kBackupWords];
	backup_read(w);
	const uint32_t none[kBackupWords] = {};
	backup_write(none); // (taken once: the next reset is a plain one unless something faults again)
	if (w[0] != kFaultRecordMagic || w[4] != 0 || w[5] != check(w)) return false;
	const int slot = static_cast<int>(w[1] & 0xffu);
	const uint32_t kind = w[1] >> 8;
	if (kind < static_cast<uint32_t>(FaultKind::hardfault) || kind > static_cast<uint32_t>(FaultKind::hang)) return false;
	note_fault(slot, kind, w[2], w[3]);
	return noted_fault().slot == slot;
}

} // namespace modules

// (start.c's main and the virtual board's: before anything else; out of line, its frame isn't on
// every path of main's 1 KB stack)
extern "C" __attribute__((noinline)) void module_fault_boot(void) { (void)modules::take_record(); }
