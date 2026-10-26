/**
 * Copyright (C) 2019 Piers Titus van der Torren
 *
 * This file is part of Striso Control.
 *
 * Striso Control is free software: you can redistribute it and/or modify it under the
 * terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.
 *
 * Striso Control is distributed in the hope that it will be useful, but WITHOUT ANY
 * WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR
 * A PARTICULAR PURPOSE. See the GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * Striso Control. If not, see <http://www.gnu.org/licenses/>.
 */
#ifndef _STRISO_H
#define _STRISO_H

/**
Striso binary protocol

byte[0]:   0b1iiiisss, header
           iiii = 4 bit source ID
           sss = 3 bit message size = number of 14 bit values
byte[1]:   0b0ccccccc, 7 bit control ID
byte[2-3]: 0b0vvvvvvv * 2, signed 14 bit value 1
byte[4-5]: signed 14 bit value 2
etc. up to 7 values

Button message:
6 values: signal[0-2], velocity[0-2]    (up to v2.0.5)
4 values: pres, vpres, x, y             (v2.1.0 and later)
*/

// Striso protocol source ID's [0-15]
#define ID_DIS 0      // buttons on dis side
#define ID_BAS 1      // buttons on bas side
#define ID_CONTROL 2  // other controls
#define ID_ACCEL 3    // motion sensor
#define ID_SYS 4      // system, status, debug
#define ID_MIDI 5     // midi monitor
// Motion data for the USB stream only: the same wire id as ID_ACCEL (the protocol header keeps
// the low 4 bits), but synth_control ignores it, so it causes no MIDI motion messages.
#define ID_ACCEL_STREAM (ID_ACCEL | 0x10)
// Requests to the control code through the message queue, so they run in the thread that handles
// the keys (synth_message); never sent on the wire (control_thread.cpp stops them).
#define ID_INTERNAL 6
#define IDI_SETTINGS_KEY 0    // press a settings key: config_but(id, 0, 0) (console StcK)
#define IDI_MIDI_IN 1         // a MIDI in message: status, data1, data2 (MidiInMsgHandler)
#define IDI_MIDI_IN_TICK 2    // the 2 ms tick of the MIDI in notes (synth_tick)
#define IDI_UMP_OUT_RETRY 4   // MIDI 2.0 out's Note Offs wait for room in the USB queue (synth_tick)
#define IDI_UMP_IN 3          // a MIDI 2.0 channel voice message: its 2 words as 4 halves (UmpInMsgHandler)
#define IDI_SET_DIAL 5        // set a settings dial: dial, its steps (console StcT, synth_dial_set)
#define IDI_MONO_TICK 7       // mono's control step, the 2 ms tick (synth_tick, Instrument::mono_step)
#define IDI_VOICE_KEY 6       // put an engine on a voice key: the key, the voice entry's low and high byte (console StcA)

// control numbers [0-127]
#define IDC_PORTAMENTO 0      // length 1
#define IDC_OCT_UP 1          // length 1
#define IDC_OCT_DOWN 2        // length 1
#define IDC_ALT 3             // length 1
#define IDC_SLD_NPRESS 8      // length 1
#define IDC_SLD_SLIDE 9       // length 1
#define IDC_SLD_SLIDEZOOM 10  // length 2
#define IDC_PEDAL_EXP 11      // length 1
#define IDC_PEDAL_1 12        // length 1
#define IDC_PEDAL_2 13        // length 1
#define IDC_PEDAL_3 14        // length 1

// system numbers [0-127]
#define ID_SYS_MSGQUE_OVERFLOW_BB 1
#define ID_SYS_MSGQUE_OVERFLOW_SYNTH 2
#define ID_SYS_MSG_TOO_SHORT_SYNTH 3
#define ID_SYS_MSG_TOO_LONG_SYNTH 4
#define ID_SYS_BATTERY_VOLTAGE 5
#define ID_SYS_TEMPERATURE 6

#endif
