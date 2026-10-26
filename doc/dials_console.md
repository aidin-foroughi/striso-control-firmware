# Settings dials on the console: `StcT`

`StcT` sets one settings dial from the USB console, the way turning that dial on the instrument
(Settings held, tilt or circle the key) does. Striso Live uses it for its MIDI out sliders; any
host can use it. The command table is `src/app/console.hpp`, the code is `synth_dial_set` in
`src/synth/synth_control.cpp`.

```
StcT <dial:1> <value:float32 little endian>
T <name> <value>        the value the dial took
T err <dial>            no such dial, or the value is not a number: nothing changes
```

The value is in the unit `StcY` shows, and `<name>` is the dial's `StcY` field:

| dial | name | what | range and steps (the dial's own) |
|---|---|---|---|
| 0 | `ch` | the MIDI channel; in MPE mode, the first member channel | 1 to 16 |
| 1 | `voices` | the MPE channels (voices) | 1 to 15, and no further than channel 16 |
| 2 | `bend` | the MPE pitch bend range, in semitones | 12, 24, 48 or 96 (the nearest) |
| 3 | `vol` | the volume, sent as CC 7 when it changes | 0 to 127 |
| 4 | `sustain` | the sustain / decay pedal, sent as the damper pedal | 0 to 1, in thousandths |
| 5 | `rate` | the MIDI message interval, in ms | 1 to 15 |
| 6 | `fine` | the fine tuning against the tuning, in cents | -100 to 100, in steps of 1/32 semitone (3.125 cents) |

`StcT` with dial 255 (any value) lists the dials, so a host can show them in the board's own
ranges:

```
T dial <n> <name> <min> <max> <step>     a dial of even steps
T dial <n> <name> values <v> <v> ...     a dial of these values (the bend range)
T end
```

A value outside the range is clamped to its nearer end and rounded to the dial's step. The reply
gives the value set, formatted as `StcY` would (integers; `sustain` with 3 decimals, `fine` with 2).

The change runs where a key press does: the console queues it for the key handling thread
(`IDI_SET_DIAL`, as `StcK` is queued), so it never races a key. It changes the same variables and
sends the same MIDI as the dial on the instrument:
- the channels: the MPE configuration (`midi_config`);
- the bend range: the MPE configuration;
- the volume: CC 7;
- the sustain: the damper pedal.

The leds are then as releasing Settings leaves them. `StcY` shows the new value afterwards, and
`Stcy`, its change counter, goes up.

`StcT` changes the running state only, as the dial does. It writes no flash; loading a settings
preset sets the dials from the preset again.

Tests: `tests/synth_control` (scenario `console_dials`: the variables, the MIDI messages, the
ranges, the refusals), `tests/test_console.cpp` (the grammar takes `T` and its 5 bytes) and
`virtual/tests/transcripts/dials.txt` (every dial in and past its range on the virtual board, with
`StcY` after).
