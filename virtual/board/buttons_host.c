/* The virtual board's keys, in place of src/drivers/button_read.c (ADC scanning: hardware only),
 * and its MIDI 2.0 in (sv_ump_write).
 *
 * The "read_buttons" thread sends the injected key and control messages with event_send, where
 * the real scanner does (update_button, the aux buttons), so the firmware's own path runs from
 * there: the message queue (its lane), the control thread (synth_message, the binary stream),
 * synth_control's key handling. A refused message is what the scanner does with it
 * (key_scanner.hpp off_pending): a release (pres 0) is kept, one per key, and retried first at the
 * next ticks; until it is sent the key's other messages are dropped and a later release of it only
 * replaces its velocity. Any other message the lane refuses is dropped. A release is never dropped:
 * with every pending place taken the thread stops taking messages from the inbox until one is free
 * (so sv_inject_key refuses when the inbox is full), while every pending key and the UMP input go
 * on.
 *
 * The calibration is button_read.c's: the boot calibration and StcC's reset are key_calibration.c's
 * (ks_boot_calibration, ks_reset_calibration) into the scanner's ks_cal, the per-key sensitivity
 * (Striso Live's parameter target 3) is key_factor from the config (fCfac<key>), set live with
 * buttonSetKeyFactor. There is no key scanner (key_scanner.cpp): injected messages are what it
 * would send. So StcE prints the board's counters of a scanner that never scanned, StcZ the
 * calibration with every key on at zero pressure, and StcR (raw scan recordings) answers an
 * error.
 *
 * MIDI 2.0 in: sv_ump_write's words (whole Universal MIDI Packets) wait in their own queue for the
 * same thread, which hands them to the firmware's UmpInMsgHandler (synth_control.cpp), as the USB
 * MIDI 2.0 interface will. */
#include "button_read.h"

#include "ccportab.h"

#include "ch.h"
#include "chprintf.h"
#include "config.h"
#include "sv_flash.h"
#include "hal.h"
#include "key_scanner.h"
#include "led.h"
#include "messaging.h"
#include "midi.h"
#include "striso.h"
#include "sv_host.h"
#include "usbcfg.h"

#define N_BUTTONS 68
#define INBOX 1024

typedef struct {
	int size;
	int msg[6];
} inmsg_t;

static inmsg_t inbox[INBOX];
static unsigned in_head, in_tail;
#define UMP_INBOX 1024 /* words */
static uint32_t ump_inbox[UMP_INBOX];
static unsigned ump_head, ump_tail;
static thread_t* tpReadButtons;
/* the releases the lane refused, one per key (src, id), with their velocity: the next ticks retry
 * them (key_scanner.hpp off_pending, off_velo) */
#define PENDING 256
typedef struct {
	int src, id, velo;
} pending_t;
static pending_t pending[PENDING];
static int n_pending;
scan_cal_t ks_cal[SCAN_BUTTONS];
static int32_t c_force_factory[N_BUTTONS];
static int32_t zero_offset[N_BUTTONS];
static float key_factor[61];

static void wake(void) {
	if (tpReadButtons) {
		thread_t* tp = tpReadButtons;
		tpReadButtons = NULL;
		chSchReadyI(tp);
	}
}

static int push(int size, const int* msg) {
	if (in_head - in_tail >= INBOX) return -1;
	inmsg_t* m = &inbox[in_head % INBOX];
	m->size = size;
	for (int i = 0; i < size; i++) m->msg[i] = msg[i];
	in_head++;
	wake();
	return 0;
}

int32_t svh_inject_key(int32_t src, int32_t id, int32_t pres, int32_t velo, int32_t x, int32_t y) {
	const int msg[6] = {src, id, pres, velo, x, y};
	return push(6, msg);
}

int32_t svh_inject_control(int32_t id, int32_t value) {
	const int msg[3] = {ID_CONTROL, id, value};
	return push(3, msg);
}

int32_t svh_ump_write(const uint32_t* words, int32_t n) {
	if ((unsigned)n > UMP_INBOX - (ump_head - ump_tail)) return -1;
	for (int32_t i = 0; i < n; i++) ump_inbox[(ump_head + (unsigned)i) % UMP_INBOX] = words[i];
	ump_head += (unsigned)n;
	wake();
	return n;
}

/* the queued UMP words to the firmware, whole packets (a packet cut off waits for its rest) */
static void ump_drain(void) {
	static uint32_t w[UMP_INBOX];
	const int n = (int)(ump_head - ump_tail);
	for (int i = 0; i < n; i++) w[i] = ump_inbox[(ump_tail + (unsigned)i) % UMP_INBOX];
	ump_tail += (unsigned)UmpInMsgHandler(MIDI_DEVICE_USB_DEVICE, w, n);
}

static int is_release(const inmsg_t* m) { return m->size == 6 && m->msg[2] == 0; }

static int send(const inmsg_t* m) { return event_send(m->msg[0], m->msg[1], m->size - 2, &m->msg[2]); }

/* key (src, id)'s refused release, -1: none (a control message has none) */
static int pending_of(const inmsg_t* m) {
	if (m->size != 6) return -1;
	for (int i = 0; i < n_pending; i++)
		if (pending[i].src == m->msg[0] && pending[i].id == m->msg[1]) return i;
	return -1;
}

/* the refused releases again, first (the scanner's retry_off) */
static void retry_pending(void) {
	int kept = 0;
	for (int i = 0; i < n_pending; i++) {
		const inmsg_t m = {6, {pending[i].src, pending[i].id, 0, pending[i].velo, 0, 0}};
		if (!send(&m)) pending[kept++] = pending[i];
	}
	n_pending = kept;
}

/* m as the scanner sends it; 0: not taken (a release with nowhere to wait: it stays in the inbox) */
static int take(const inmsg_t* m) {
	const int p = pending_of(m);
	if (p >= 0) {
		if (is_release(m)) pending[p].velo = m->msg[3]; /* (anything else of the key: dropped) */
		return 1;
	}
	if (is_release(m) && n_pending == PENDING) return 0;
	if (!send(m) && is_release(m)) pending[n_pending++] = (pending_t){m->msg[0], m->msg[1], m->msg[3]};
	return 1;
}

static THD_WORKING_AREA(waThreadReadButtons, 256);
static void ThreadReadButtons(void* arg) {
	(void)arg;
	chRegSetThreadName("read_buttons");
	while (TRUE) {
		retry_pending();
		while (in_tail != in_head && take(&inbox[in_tail % INBOX])) in_tail++;
		ump_drain();
		if (n_pending) {
			chThdSleep(1); /* (the next tick's retry) */
			continue;
		}
		chSysLock();
		tpReadButtons = chThdGetSelfX();
		chSchGoSleepS(CH_STATE_SUSPENDED);
		chSysUnlock();
	}
}

int buttonKeyCount(void) {
	return 61;
}

float buttonGetKeyFactor(int n) {
	return (n >= 0 && n < 61) ? key_factor[n] : 0.0f;
}

int buttonSetKeyFactor(int n, float f) {
	if (n < 0 || n >= 61 || !(f >= 0.1f && f <= 10.0f)) return 0;
	int but = button_number_map[n];
	key_factor[n] = f;
	ks_cal[but].c_force = (int32_t)(c_force_factory[but] * f + 0.5f);
	return 1;
}

/* console 'C': button_read.c's, the calibration print and reset */
void buttonSetCalibration(BaseSequentialStream* out) {
	uint16_t base_calib_force = devspec_id->base_calib_force;
	if (base_calib_force == 0xffff) base_calib_force = CALIB_FORCE;
	if (base_calib_force == 0x0000) base_calib_force = ((1 << 18) / 64);
	for (int n = 0; n < N_BUTTONS; n++) {
		chprintf(out, "but[%d] c_force: %d zero_offset: %d\r\n", n, ks_cal[n].c_force, zero_offset[n]);
	}
	ks_reset_calibration(ks_cal, base_calib_force);
	chprintf(out, "c_force: %d\r\n", base_calib_force);
}

/* console 'E': button_read.c's lines, for a scanner that never scanned (and its idle recorder) */
void buttonPrintStats(BaseSequentialStream* out) {
	chprintf(out, "scan scans %lu frames %lu seq_gaps %lu overruns %lu lost_wakeups %lu\r\n", 0u, 0u, 0u, 0u, 0u);
	chprintf(out, "scan queue_full %lu off_retries %lu msg_underruns %d\r\n", 0u, 0u, (int)messaging_drops());
	chprintf(out, "scan cycles n %lu min %lu max %lu mean %lu (%lu cycles/us)\r\n", 0u, 0u, 0u, 0u, STM32_SYS_CK / 1000000U);
	chprintf(out, "scan cycles_hist base %d step %d:", SCAN_HIST_BASE, SCAN_HIST_STEP);
	chprintf(out, "\r\nscan callbacks_hist base %d:", SCAN_CB_BASE);
	chprintf(out, "\r\n");
	chprintf(out, "scan capture %s seconds %d frames %lu bytes %lu of %u full %lu\r\n", "idle", 0, 0u, 0u, 0u, 0u);
}

/* console 'Z': button_read.c's lines; every key on (status 2) at pressure 0 */
void buttonPrintKeys(BaseSequentialStream* out) {
	chprintf(out, "keys %d: but key status c_force factory factor_milli zero_offset pres\r\n", N_BUTTONS);
	for (int b = 0; b < N_BUTTONS; b++) {
		char name[4] = "---";
		int factor = 0;
		for (int n = 0; n < 61; n++) {
			if (button_number_map[n] == b) {
				put_button_name(n, name);
				name[3] = 0;
				factor = (int)(key_factor[n] * 1000.0f + 0.5f);
			}
		}
		chprintf(out, "%d %s %d %ld %ld %d %ld %ld\r\n", b, name, 2, ks_cal[b].c_force, c_force_factory[b], factor,
		    zero_offset[b], 0);
	}
}

/* console 'R': no scans to record */
void ks_capture(void* stream, int seconds) {
	(void)seconds;
	chprintf((BaseSequentialStream*)stream, "R err no key scanner (virtual board)\r\n");
}

/* the recordings' dump thread (app_threads.h scan_dump): nothing to dump here */
void ks_capture_start_dump_thread(void) {}

/* ButtonReadStart without the ADC: the boot calibration as button_read.c's (key_calibration.c) */
void ButtonReadStart(void) {
	const uint32_t* UID = (const uint32_t*)UID_BASE;
	const bool calibrated =
	    calib_dis_force->UID[0] == UID[0] && calib_dis_force->UID[1] == UID[1] && calib_dis_force->UID[2] == UID[2];
	for (int n = 0; n < N_BUTTONS; n++) ks_cal[n].c_force = CALIB_FORCE; /* ks_init */
	ks_boot_calibration(calibrated, calib_dis_force->type, calib_dis_force->calib, ks_cal, c_force_factory, key_factor,
	    zero_offset);
	if (!calibrated) {
		led_rgb(0xff0000);
		chThdSleepMilliseconds(200);
	}
	chThdCreateStatic(waThreadReadButtons, sizeof(waThreadReadButtons), NORMALPRIO, ThreadReadButtons, NULL);
}
