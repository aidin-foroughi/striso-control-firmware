/* A test engine module that faults on purpose, for the tests of a module's fault
 * (src/synth/module_fault.hpp): on QEMU, as a board module, the board's CPU faults in it for real
 * (tools/target_render/module_fault.cpp); on the virtual board, as this PC's library, it calls the
 * virtual board's fault entry instead (nsc_test_fault, set by virtual/board/module_image_host.cpp)
 * with the CFSR the board's fault would have (virtual/tests/test_module_faults.cpp).
 *   FAULT_AT 0  in init(): an undefined instruction (UsageFault UNDEFINSTR; its pc in the slot)
 *            1  in its first block: a load from an address with nothing there (BusFault, precise)
 *            2  in its 100th block: a branch to an address in ARM state, outside every slot
 *               (UsageFault INVSTATE: the pc is that address; the module is blamed as the one
 *               running)
 *            3  in its 100th block: it never returns (the hang check; the board's CPU only)
 *            4  in its 100th block: its stack grows a word at a time until the thread's stack
 *               guard stops it (cfg/chconf.h PORT_ENABLE_GUARD_PAGES: MemManage; the board's CPU
 *               only)
 *            5  in its 100th block: the interrupts off, it never returns (nothing blames it: the
 *               watchdog resets the board, app.cpp; for the board's check only, never on QEMU,
 *               where nothing would end it)
 *            6  in its 100th block: its stack grows 512 bytes at a time, one word written in each
 *               step (a large frame), so a step jumps the port's 32-byte guard: the synth stack's
 *               own guard below it stops it (module_fault.hpp stack_guard_on: MemManage)
 *   FAULT_ID   its engine id (one per FAULT_AT: each installs into a slot of its own)
 * Until then it plays silence. No writable statics (a board module has none): its count of blocks
 * is in its hot region. */
#include <stdint.h>

#include "nsc/nsc.h"

#ifndef FAULT_AT
#error "FAULT_AT: 0 init, 1 first block, 2 the 100th block, 3 a hang, 4 a stack overflow, 5 a hang with the interrupts off, 6 a stack overflow in large steps (each in the 100th block)"
#endif
#ifndef FAULT_ID
#error "FAULT_ID: the engine id"
#endif

#define FAULT_LATER 100

typedef struct {
	uint32_t blocks;
} fault_state;

#if !defined(__arm__)
/* the virtual board's fault entry, set when the library is opened (NULL: not on a virtual board) */
NSC_EXPORT void (*nsc_test_fault)(uint32_t cfsr) = 0;
#endif

static void fault(void) {
#if defined(__arm__)
#if FAULT_AT == 0
	__asm volatile("udf #0");
#elif FAULT_AT == 1
	(void)*(volatile uint32_t*)0xf0000000u;
#elif FAULT_AT == 2
	__asm volatile("ldr pc, =0x00001000"); /* (a branch with bit 0 clear: ARM state, which the M7 hasn't) */
#elif FAULT_AT == 3
	for (;;) __asm volatile("");
#elif FAULT_AT == 4
	for (;;) __asm volatile("push {r0}");
#elif FAULT_AT == 5
	__asm volatile("cpsid i");
	for (;;) __asm volatile("");
#else
	for (;;) __asm volatile("sub sp, sp, #512\n str r0, [sp]");
#endif
#else
	/* the CFSR of the board's fault: UNDEFINSTR, PRECISERR + BFARVALID, INVSTATE */
	static const uint32_t cfsr[3] = {0x00010000u, 0x00008200u, 0x00020000u};
	if (nsc_test_fault && FAULT_AT < 3) nsc_test_fault(cfsr[FAULT_AT]);
#endif
}

static int32_t f_init(void* state, void* stream, void* bulk, const nsc_config* config) {
	(void)stream, (void)bulk, (void)config;
	((fault_state*)state)->blocks = 0;
	if (FAULT_AT == 0) fault();
	return 0;
}
static void f_reset(void* state) { (void)state; }
static int32_t f_mode(void* state, int32_t which, int32_t value) { return (void)state, (void)which, (void)value, 0; }
static void silence(int32_t frames, float* const* out) {
	for (int32_t i = 0; i < frames; i++) out[0][i] = 0.0f;
}
static void f_process(void* state, int32_t frames, const nsc_event* events, int32_t num_events, float* const* out) {
	(void)state, (void)events, (void)num_events;
	silence(frames, out);
}
static void f_process_voices(void* state, const nsc_voice* voices, const nsc_globals* globals, float* const* out) {
	(void)voices, (void)globals;
	fault_state* s = (fault_state*)state;
	s->blocks++;
	if ((FAULT_AT == 1 && s->blocks == 1) || (FAULT_AT >= 2 && s->blocks == FAULT_LATER)) fault();
	silence(NSC_BLOCK, out);
}
static int32_t f_active_voices(const void* state) { return (void)state, 0; }
static int32_t f_ended(void* state, int32_t* ids, int32_t max) { return (void)state, (void)ids, (void)max, 0; }
static int32_t f_voices(const void* state) { return (void)state, 16; }
static int32_t f_preset(const void* state) { return (void)state, -1; }
static void f_set_preset(void* state, int32_t index) { (void)state, (void)index; }
static float f_param(const void* state, int32_t index) { return (void)state, (void)index, 0.0f; }
static int32_t f_set_param(void* state, int32_t index, float value) { return (void)state, (void)index, (void)value, 0; }
static int32_t f_param_index(uint32_t id) { return (void)id, -1; }
static int32_t f_load_preset(void* state, const char* json, uint32_t length, nsc_preset_report* report) {
	(void)state, (void)json, (void)length;
	if (report) {
		report->loaded = report->exact = report->clamped = report->skipped = report->missing = 0;
		report->error = "no parameters";
	}
	return -1;
}
static uint32_t f_save_preset(const void* state, const char* title, char* out, uint32_t capacity) {
	return (void)state, (void)title, (void)out, (void)capacity, 0;
}
static int32_t f_load_values(void* state, const float* values, int32_t count) { return (void)state, (void)values, (void)count, 0; }

static const nsc_desc desc = {
    .magic = NSC_MAGIC,
    .abi = NSC_ABI,
    .id = FAULT_ID,
    .uid = "test.fault." FAULT_ID,
    .name = "Fault test " FAULT_ID,
    .short_name = "fault",
    .summary = "a test module that faults",
    .version = "test",
    .schema_hash = 0x811c9dc5u,
    .inputs = 0,
    .channels = 1,
    .colour = 0x800000,
    .max_voices = 16,
    .cost = 1.0f,
    .tail_seconds = 0.0f,
    .min_rate = 11025, // (nsc.h: within 11025 .. 192000, where the hosts' master effects run)
    .max_rate = 192000,
    .hot_bytes = sizeof(fault_state),
    .stream_bytes = 0,
    .bulk_bytes = 0,
    .num_params = 0,
    .num_presets = 0,
    .params = 0,
    .presets = 0,
    .heroes = {0},
    .max_events = 64,
    .max_note_ids = 16,
    .max_notes = 16,
    .mono = NSC_MONO_FINGER,
};

static const nsc_component component = {
    .desc = &desc,
    .init = f_init,
    .reset = f_reset,
    .mode = f_mode,
    .process = f_process,
    .process_voices = f_process_voices,
    .active_voices = f_active_voices,
    .ended = f_ended,
    .voices = f_voices,
    .preset = f_preset,
    .set_preset = f_set_preset,
    .param = f_param,
    .set_param = f_set_param,
    .param_index = f_param_index,
    .load_preset = f_load_preset,
    .save_preset = f_save_preset,
    .load_values = f_load_values,
};

NSC_EXPORT const nsc_component* nsc_entry(void) { return &component; }
