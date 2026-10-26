// MIDI 2.0 out: the keys' notes as standard MIDI 2.0 (doc/engines.md "MIDI 2.0"). Given each key's
// controls as the key logic has them (before the sensitivities) and its Note On / Off, it sends
// what changed at flush(), in standard MIDI 2.0 channel voice messages on group 0, channel 1, every
// note on its own note number:
//
//   note on     Note On, velocity 16 (the strike, 0 .. 1), attribute 3: Pitch 7.9
//   pitch       Registered Per-Note Controller 3, Pitch 7.25 (absolute; right after the Note On)
//   pres        Poly Pressure, 32 bit: 1.0 (the Striso's full press) = 0xffffffff
//   y           Registered Per-Note Controller 74 (brightness, MPE's CC74), bipolar
//   x           Assignable Per-Note Controller 3, bipolar
//   vpres       Assignable Per-Note Controller 1, bipolar (the continuous velocity: a sensor's rate,
//               as awva's decoder reads it, docs/midi.md)
//   note off    Note Off, velocity 16 (the release, 0 .. 1)
//
// A value is clamped to the standard range (pres and the velocities 0 .. 1, x, y and vpres -1 .. 1,
// the pitch to Pitch 7.25's 0 .. 128), and only a changed 32-bit value is sent again. A note's
// number is the nearest one to its pitch that no other sounding note has (the Striso's C# and Db
// are two keys of one 12-TET note), kept until its Note Off; its pitch is the per-note pitch, so a
// receiver that follows Pitch 7.25 (or the Note On's Pitch 7.9) plays it in tune, one that doesn't
// plays the nearest note.
// The sink: any type with void ump(uint32_t w0, uint32_t w1).
#ifndef STRISO_DSP_UMP_OUT_H_
#define STRISO_DSP_UMP_OUT_H_

#include <stdint.h>

#include <initializer_list>

#include "awva/ump.h"

namespace striso {

// a key's controls as the key logic has them: its pitch (with the x bend), pressure, velocity, x, y
struct KeyControls {
	float pitch = 0, pres = 0, vpres = 0, x = 0, y = 0;
};

inline constexpr uint8_t ATTR_PITCH_7_9 = 3;
inline constexpr uint8_t APNC_VPRES = awva::ump::apnc_pressure_rate, APNC_X = 3;

template <int Ids> class StandardOut {
	static_assert(Ids <= 128, "a note id is a note number");

public:
	// key id's controls
	void controls(int id, const KeyControls& c) {
		if (id < 0 || id >= Ids) return;
		note_[id].c = c;
		queue(id);
	}
	// its Note On, with its strike (the Note On's velocity), or its Note Off
	void set_on(int id, bool on, float strike) {
		if (id < 0 || id >= Ids) return;
		Note& n = note_[id];
		n.on = on;
		if (on) n.strike = strike;
		queue(id);
	}

	// the changes since the last flush, note by note in the order they changed
	template <class Sink> void flush(Sink& s) {
		for (int k = 0; k < queued_; k++) {
			Note& n = note_[queue_[k]];
			n.queued = false;
			if (n.on && !n.sounding) start(s, n);
			if (n.sounding) controllers(s, n);
			if (!n.on && n.sounding) stop(s, n);
		}
		queued_ = 0;
	}

	// the note number note id sounds on (-1: not sounding)
	[[nodiscard]] int number(int id) const { return note_[id].sounding ? note_[id].number : -1; }

private:
	struct Note {
		KeyControls c;
		float strike = 0;
		bool on = false, sounding = false, queued = false, fresh = false;
		uint8_t number = 0;
		uint32_t sent[5] = {}; // pitch, pres, y, x, vpres as last sent
	};

	void queue(int id) {
		if (!note_[id].queued) {
			note_[id].queued = true;
			queue_[queued_++] = (uint8_t)id;
		}
	}

	static constexpr uint32_t head(awva::ump::Opcode op, uint8_t number, uint8_t index) {
		return awva::ump::message(op, 0, number, index, 0).w0;
	}

	// the nearest free note number to the pitch
	uint8_t free_number(float note) {
		const float c = note < 0.0f ? 0.0f : (note > 127.0f ? 127.0f : note);
		const int want = (int)(c + 0.5f);
		for (int d = 0; d < 128; d++) {
			for (int k : {want - d, want + d}) {
				if (k >= 0 && k < 128 && !(used_[k >> 5] & (1u << (k & 31)))) return (uint8_t)k;
			}
		}
		return (uint8_t)want; // (more than 128 notes: shares one)
	}

	template <class Sink> void start(Sink& s, Note& n) {
		using namespace awva::ump;
		n.number = free_number(n.c.pitch);
		used_[n.number >> 5] |= 1u << (n.number & 31);
		n.sounding = true;
		const uint32_t pitch = to_pitch725(n.c.pitch);
		s.ump(head(op_note_on, n.number, ATTR_PITCH_7_9), (uint32_t)to_velocity16(n.strike) << 16 | pitch >> 16);
		n.sent[0] = pitch;
		s.ump(head(op_registered_pnc, n.number, RPNC_PITCH), pitch);
		n.fresh = true; // (every controller goes out once)
	}

	template <class Sink> void controllers(Sink& s, Note& n) {
		using namespace awva::ump;
		const uint32_t v[5] = {to_pitch725(n.c.pitch), to_unsigned32(n.c.pres), to_bipolar32(n.c.y), to_bipolar32(n.c.x), to_bipolar32(n.c.vpres)};
		const uint32_t h[5] = {head(op_registered_pnc, n.number, RPNC_PITCH), head(op_poly_pressure, n.number, 0),
		    head(op_registered_pnc, n.number, RPNC_BRIGHTNESS), head(op_assignable_pnc, n.number, APNC_X),
		    head(op_assignable_pnc, n.number, APNC_VPRES)};
		for (int i = 0; i < 5; i++) {
			if (v[i] != n.sent[i] || (n.fresh && i > 0)) {
				s.ump(h[i], v[i]);
				n.sent[i] = v[i];
			}
		}
		n.fresh = false;
	}

	template <class Sink> void stop(Sink& s, Note& n) {
		s.ump(head(awva::ump::op_note_off, n.number, 0), (uint32_t)awva::ump::to_velocity16(-n.c.vpres) << 16);
		used_[n.number >> 5] &= ~(1u << (n.number & 31));
		n.sounding = false;
	}

	Note note_[Ids];
	uint8_t queue_[Ids] = {};
	int queued_ = 0;
	uint32_t used_[4] = {}; // the note numbers sounding
};

} // namespace striso

#endif // STRISO_DSP_UMP_OUT_H_
