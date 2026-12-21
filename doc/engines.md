# Sound engines on the board

The engines, the effects, the engine contract and the SDK are awva's: the `awva/` git submodule, pinned by commit (awva/README.md, awva/PROVENANCE.md). Two DSP files stay in this repository: `dsp/include/striso_dsp/strisy.h` (strisy, the port of the upstream `synth.dsp`) and `dsp/include/striso_dsp/ump_out.h` (the board's MIDI 2.0 out).

- **The contract** is awva's, and this file does not restate it:
  - awva's engines implement the Rust `Engine` trait (awva/docs/rust.md);
  - strisy implements its C++ kit, `awva/dsp/include/awva/engine.h` (the `awva::VoiceEngine` concept, `EngineInfo`, the `StreamMemory`/`BulkMemory` regions, `Regions`, `Cost`), on the controls of `awva/dsp/include/awva/controls.h` (`awva::NoteControls` per voice, `awva::InstrumentControls` for the whole instrument);
  - a host sees every engine, built in or loaded, through the engine component ABI, `awva/component/include/nsc/nsc.h` (`nsc_component`, `nsc_desc`, `nsc_voice`).
- **The engines:** strisy is built into the firmware (`dsp/include/striso_dsp/engines/strisy.h`, `awva::engines::strisy`). awva's engines are Rust (`awva/rust/engines/<name>`): on the board each is a module in a slot (below: Engine modules; `striso install-modules` installs them, the board tool in `tools/striso`), on the PC a component. The master effects are awva's, Rust (`awva/rust/awva-fx`), linked into the firmware through their C ABI (`awva_fx.h`; `cmake/AwvaFx.cmake`).
- **The board's host:** `src/synth/synth_strisy.cpp`.
- **The PC's hosts:** awva's programs (`awva/rust/awva-sdk`; below: On the PC).

## What the board gives an engine

### Controls

Every voice gets an `awva::NoteControls` each block (awva's controls.h has the fields and their ranges). From the keys (`synth_control.cpp` `update_synth_voice`): the pitch with the x bend (0.5 x³), the pressure, its rate, and the timbre (y, with the keys' tilt crosstalk removed: `key_timbre`); a new note on a voice adds 1 to its `starts` after its controls are written (`count_start`), so an engine never sees a new count with the old note's controls. From MIDI in: awva's decoder (below: MIDI in and the keys). The instrument's `awva::InstrumentControls` are the pedal and the board's motion sensors.

### Words and heroes

- **Heroes:** up to 8 live parameter names per engine, in display order: the knobs an app shows first, with a list per preset where its character lives elsewhere (awva's `Heroes`, `PresetHeroes`). `StcH` replies `H <voice> <name>... | <fx name>...`: the current voice's list (its preset's, else its engine's), a bar, then the effects'.
- **Words:** every parameter's words for people, from awva's `ParamDesc` (`param_text/<engine>.json` in awva; the icons are awva's `assets/icons`). `Stcw` replies `words 0 <voice> <count>`, then a line per parameter in `Stcp`'s order, `<index> <icon> <label>|<hover>`, then `words end`. The icon is `concept` or `concept+modifier`. A build without the text (`STRISO_PARAM_TEXT=OFF`: awva's `AWVA_PARAM_TEXT 0`) replies `<index> - |` for each: an app then shows the name.

### Memory

awva's three regions (engine.h `Region`) go here on the board:

| region | what | the board |
|---|---|---|
| hot | the engine object: small, touched every sample | DTCM (`.ram5_clear`) |
| stream | `StreamMemory`: large, touched every sample | AHB SRAM1/2 (`.ram1_clear`) |
| bulk | `BulkMemory`: large, touched per block or rarely | AXI SRAM (`.bss`) |

Only one engine runs at a time, so every engine, built in or loaded, runs in the same three arenas (`src/synth/module_host.hpp`, the board's limits): hot 24 KB (the largest is strisy's component state, 19.4 KB), stream 100 KB (bowed's strings) and bulk 160 KB (reed's). A switch zeroes the new engine's share of each (the component ABI's zero-filled regions) and runs its `init()`, so an engine always starts from the state it has at power on; nothing of an engine is kept while another one runs. The console reports the limits (Stco's first line, `slot limits ...`); an engine over them is refused (a built-in one at compile time, a module at its build by `awva-package module --limits` and again at its install). An engine whose `init()` writes every byte of its regions itself may say so (engine.h `init_writes_memory`; strisy's `engines/strisy.h`), and awva's contract suite proves it (`awva_contract`, `memory.init_writes_memory`).

## Writing an engine

An engine of awva's is a Rust crate, `awva/rust/engines/<name>`: awva/docs/rust.md says how to write one (its descriptor, controls, presets and memory regions, the contract above), and awva's CI builds it as a PC component and, for the board, as a module (`tools/target_render/modules.cmake` here builds the firmware's set). The firmware builds in only strisy (`dsp/include/striso_dsp/engines/strisy.h`, C++); no other engine is compiled into it. For the board an engine is a module (below): built and packaged, then installed into a slot (`striso install-modules`, or Striso Live). Its voice entries follow the built-in engine's in the voice list (`v`); the app puts it on a voice key (StcA).

Then measure:
- `ctest -L contract -R <name>` prints the measured tail and the host CPU.
- `tools/target_render/profile.sh --modules <name>` gives its instructions per block as the board runs it, for the budget.

## Hosts

### On the board

`synth_strisy.cpp` is the board's host:
- **One path.** Every engine is an engine component (`nsc/nsc.h`): the built-in strisy through awva's C++ shim (`nsc/shim.h`), the slots' modules as loaded (`src/synth/module_loader.hpp`). The host plays each through its `const nsc_component*` (`process_voices` with the board's controls, `set_preset`, `set_param`, `load_values`), in the board's floating-point mode (`NSC_MODE_KEEP_DENORMALS`), and knows nothing of which engine is which.
- **Placement.** The hot arena sits in DTCM, the stream one in `.ram1_clear` and the bulk one in `.bss`; the master effects are placed the same way.
- **Controls.** The keys' signals go to the engines' controls in one place: synth_interface points into `controls_vc` and `controls_g`, and every block the gates follow from them (a key is held while it has pressure).
- **The stack.** The build's stack check is told what the host's indirect calls reach (`cmake/firmware_checks.cmake`: the built-in components' functions); the synth thread's 4 KB holds the host's frame and an engine's deepest call, and a module's measured stack (0.1-0.7 KB) must be at most `kStackSpare` (3 KB). The board reads preset files itself: it resolves one against each parameter's default (`awva/preset.h`) and the engine takes the values at once (`load_values`, bit for bit its `load_preset`).
- **Presets.** Every preset of every engine is one entry of the voice list.

### Engine modules

Every awva engine reaches the board as a **module**: its Rust crate built for the board (`cargo rustc --features module --crate-type staticlib --target thumbv7em-none-eabi`, with the toolchain awva pins) and linked at 0 by `tools/module/module.ld` with the board's GNU ld (`tools/target_render/modules.cmake` builds the firmware's set). A module is code executed in place from its slot: no writable static data, no constructors; the linker script refuses `.data`, `.bss`, `.init_array` and a GOT, so a module that needs one fails to link. awva's packager `awva-package module` (`rust/awva-package`) then turns the ELF into the board's image payload (`<id>.nscm`):
- the module header (256 bytes);
- the relocations: the places that hold an address, each a word holding one (`R_ARM_ABS32`) or a Thumb-2 MOVW/MOVT pair loading half of one (LLVM's, in Rust code; `nsc/package.h` `RELOC_MOVW`, `RELOC_MOVT`); the loader adds the slot's address to each as it programs the image;
- the image.

It also writes the **engine package** (`<id>-<slug>.awvapkg`, awva's docs/packages.md), the one format every host loads: a manifest (`awva-package/2`: the engine, a label, the awva commit, its targets), an image per target (the board's Cortex-M7 module, the PCs' libraries; each host takes its own and skips the rest) and the preset files. A package without images is presets-only, for a built-in engine. The format, its checks and the relocator are awva's `nsc/package.h` (the board's loader) and its crate `awva-package` (the packager, and `striso install-modules`' reader), held together by golden vectors (its docs/packages.md). The test modules that fault (`tests/fault_module/fault_module.c`) are C, built with `-mword-relocations` to the same rules.

**The checks** a slot passes before its module runs (`module_store.cpp` `inspect`, the same at install and at every boot): the module header's own crc and integrity; the ABI (the firmware's `NSC_ABI`), the architecture, FPU and float ABI; the limits (the regions, the image's size against the slot, the stack, the voices); the image's crc as it is stored; and no fault mark. A slot that fails one lists with its reason and is never run.

- **The gate** (`ctest -L target_module`, preset firmware, `--target target_renders`): `tools/target_render/render_module.cpp` loads each engine's package on QEMU, checks it as the board would, relocates it into a slot at a non-zero address 32 bytes at a time, and renders through `process_voices()`. Every render equals the compiled-in engine's `tests/golden/target_renders.txt` hash. It also times each preset's **voice switch** (the one block in which the synth thread switches to the engine: its regions zeroed, `init()`, the preset and the first block; QEMU with `-icount shift=0`, instructions) and fails when it would take more than 70 % of the board's 266,666-cycle block: 95,726 instructions at the 1.95 board cycles an instruction measured on the switches (`run.cmake`). QEMU's instructions understate memory-bound work (bowed's switch took about 2.9 board cycles an instruction, not 1.95), so this gate catches a gross overrun; the board's `striso smoke --switch-all` stays the real check. An engine stays under it by clearing its delay lines a voice at a time, not all of them in `init()` (awva's wind, reed and bowed).
- **The slots** (`src/synth/module_store.{hpp,cpp}`, the same code on the board and on Virtual) are 15 slots of 43,680 bytes, three in each of bank 2's sectors 2..6: a whole number of 32-byte flash words, three to a 128 KB sector less 32 bytes (`src/synth/module_host.hpp`). Every engine on the board is an embedded component (no MIDI side, no preset files: 4-31 KB), so each fits one; a slot's last 320 bytes are its trailer (the fault mark, the record, the module header: `module_store.hpp`). A sector is the unit of erasing: erasing a slot (an install over it, `Stcz`) holds the synth silent for the moment, copies the sector's other two slots into the idle bulk arena, erases the sector and programs them back; the erased slot's engine, if it was loaded, is listed as `erased` and stays silent until the next start. Virtual keeps them in a file (`sv_options.module_store`) and takes the package's library for its own PC. A module that passes every check is listed after the compiled-in engines at the next boot. This is the only way a loaded engine reaches Virtual: there is no engine folder.
- **The console:**
  - `Stci` + dest `s` + length (u32 LE), then the package's raw bytes. The replies are `m begin ok <tag> <free>`, then `m <bytes> <crc>` every 4 KB, then `m write <slot>` (the slot is being erased and written) and `m ok <slot> <id> <version> <abi>`, or `m err <reason>` at the first problem. The bytes are the console's one upload stream (`kStreams`, as `F`): an upload that stops arriving gives `m err timeout: no byte for <ms> ms at <bytes> of <length>`, and a refused one's bytes are taken and dropped, never read as commands. The slot's erase (1.1 to 2.2 s on the board) holds the console while the host's next bytes wait in the USB queue: the stale interval counts from when the board has handled a byte, not from its arrival (`console.hpp` `ready()`), or every install would stop there, as the first one on the board did.
  - `Stco` lists the slots: `slot <k> empty|partial`, or `slot <k> <id> <version> <abi> <bytes> ok|disabled: <reason>`, then `slot end`.
  - `Stcz<kk>` erases one (two digits, `Stcz07`): `m erased <k>`.
  - `Stcb` (read only) reports bank 2's flash controller: `bank2 writes on|off cr2 <hex> sr2 <hex> optsr <hex> wpsn2 <hex> prar2 <hex> scar2 <hex>`, then the erases and the flash words written since boot with the last of each and how it ended: `bank2 erase <n> failed <n>[ last sector <k> <why> <ms> ms ended sr2 <hex>]`, `bank2 program <n> failed <n>[ last sector <k> offset <hex> <why> <ms> ms ended sr2 <hex>]` (`src/app/bank2_flash.h` `Diag`; `striso bank2`).

### MIDI in and the keys

What plays the internal synth reaches the engines as their controls (`awva::NoteControls`) two ways:
- **the keys:** `synth_control.cpp`'s `update_synth_voice` writes each key's controls to its voice, in the same key message, block and order as always: its pitch with the x bend, `pres × pres_sensitivity`, `vpres × velo_sensitivity`, `clamp(y × y_sensitivity, −1, 1)`. The board's engine controls from its keys are bit for bit what they were before MIDI went through a decoder at all (`target.key_path` measures the cost: no packets, no decoder).
- **MIDI in:** awva's decoder (`awva/ump.h`, `ump::Decoder<16>`, `Instrument::midi_in`) reads MIDI 1.0 and MPE (MIDI 1.0 in UMP, from `MidiInMsgHandler`) and standard MIDI 2.0 (`UmpInMsgHandler`: the virtual board's `sv_ump_write`, USB MIDI 2.0), each at its own resolution. Its 16 note slots are the Buttons 68..83; its host is `MidiInHost` (the notes' calls, and the bend range, the MCM, the instrument's bend and CC64 as the board takes them). The decoder's table of messages is awva's `docs/midi.md`.

The board's remote-control CCs and its echo filter take a MIDI 2.0 value's top 7 bits. MIDI 2.0's motion controllers (Assignable Controllers 0x10, 0x14..0x16) do nothing on the board: its motion is its own sensors'.

`virtual.ump in: ...` sends one performance three ways: as MPE bytes, as standard MIDI 2.0, and as MIDI 1.0 in UMP. Where MPE can say a value, the engine controls are the same, bit for bit: pressures, CC1, CC74, bends, the bend range, the pedal, velocity 127, the releases. Where MPE can't, they follow the finer value: 16-bit velocities, 32-bit pressures, a bend finer than 14 bits, a note's own pitch.

Two things MIDI 1.0 says differently from its closest MIDI 2.0 value:
- **Velocities.** v/127 has no exact 16-bit word, so it is up to 7.6·10^−6 away.
- **Eight 7-bit values** (9, 13, 18, 26, 36, 52, 72, 104). Here MIDI 1.0's float `v × (1/127)` is one float step off v/127. The 32-bit value gives the correctly rounded v/127, and the MIDI 1.0 path keeps its own product.

**The strike.** A MIDI note's velocity is its rate at the Note On, faded ×0.6 every 2 ms (`tick()`, from `synth_tick`) while above 0.01, then 0.

**MIDI 2.0 out.** The MIDI mode setting (`Mmode`) has four values: `mpe`, `normal`, `mono` and `midi2`.
- **mpe, normal, mono.** These are the same bytes as before on DIN and on USB (every MIDI-out test and control_replay golden is unchanged).
- **midi2.** It is MPE on MIDI 1.0, plus the keys as standard MIDI 2.0 (`striso_dsp/ump_out.h`, `StandardOut`) on USB MIDI 2.0.
- **The MIDI 1.0 out has its own logic:** channels per voice, `message_interval`, change detection on 7/14-bit values, the configurable CCs, continuous velocity.

The MIDI 2.0 messages of a key (group 1, channel 1):
- Note On: velocity 16, with attribute 3 (Pitch 7.9).
- Registered Per-Note Controller 3 (Pitch 7.25), right after the Note On.
- Poly Pressure (1.0 = 0xffffffff).
- Registered Per-Note Controller 74 (brightness: MPE's CC74, from y with the keys' tilt crosstalk removed, as on MIDI 1.0 out and for the internal synth).
- Assignable Per-Note Controllers 3 (x) and 1 (vpres: a sensor's rate, as awva's decoder reads it).
- Note Off with the release velocity.

How the output edge converts:
- Values are clamped to the standard ranges: pres and the velocities 0..1, the bipolar ones −1..1, the pitch to 0..128.
- Only a changed 32-bit value is sent again.
- A note's number is the nearest free one to its pitch. The Striso's C♯ and D♭ are two keys of one 12-TET note; the real pitch is the per-note pitch.

**USB.** Interface 1 has two alternate settings:
- **alt 0:** USB MIDI 1.0, as before.
- **alt 1:** USB MIDI 2.0. It uses the same endpoints and one Group Terminal Block: bidirectional, group 1, MIDI 2.0 protocol.

A host with a MIDI 2.0 driver selects alt 1: macOS 14+, Windows MIDI Services, Linux 6.5+. Any other host keeps alt 0.

The rule when the setting and the alt setting disagree: **the setting picks what is said, the alt setting only how it travels.**

| | USB alt 0 (MIDI 1.0) | USB alt 1 (MIDI 2.0) | DIN |
|---|---|---|---|
| `mpe`, `normal`, `mono` | the MIDI 1.0 stream | the same bytes as MIDI 1.0 in UMP (types 1, 2) | the MIDI 1.0 stream |
| `midi2` | MPE | the keys in MIDI 2.0. The rest of MPE's stream (motion CCs, program changes, the MCM) is MIDI 1.0 in UMP; its note data is not. | MPE |

In every case the board says something useful, and nothing is said twice. MIDI in on alt 1 takes UMP (`UmpInMsgHandler`, as `sv_ump_write`).

A MIDI 2.0 host's discovery (UMP Stream messages, type 0xF) gets its answers (`src/app/ump_stream.hpp`):
- Endpoint Info: UMP 1.1, one static function block, MIDI 2.0 and MIDI 1.0 protocol capable, no JR timestamps.
- Device Identity: manufacturer 7D 00 00 (non-commercial), family, model and revision 0.
- Endpoint Name "Striso".
- Product Instance Id: the board's serial, as StcV gives it.
- Function Block 0 (Info and Name): the Group Terminal Block's group 1, bidirectional.
- Stream Configuration: the mode's protocol. It is MIDI 2.0 in `midi2` and MIDI 1.0 otherwise, since alt 1 then carries MIDI 1.0 in UMP. A request doesn't change it, and a mode change sends the notification unasked.

A SET_INTERFACE that changes the alt setting drops the IN data of the old format not yet sent.

**Dropped messages.** A full USB queue drops a MIDI 2.0 message, never part of one. Note Offs are never dropped:
- A Note Off that doesn't fit waits, and goes ahead of everything else.
- While a Note Off waits, the rest is held back, so a later Note On can't overtake it.
- `synth_tick` retries every 2 ms.
- `Stcq`'s last line counts them: `q ump_out drops <n> held_back <n> note_offs_waited <n> note_offs_waiting <n>`.

`virtual.usb midi2: ...` covers the rule, the descriptors, discovery, the input, and ten keys at once overfilling the queue. `target.key_path` measures the key path and the MIDI 2.0 out for 10 moving keys: 443 and 1500 instructions per block.

### On the PC (awva's programs)

Every engine on the PC is a component (`nsc/nsc.h`): awva's Rust engines linked into awva's programs by name, strisy as its component library (`awva_add_component`: the board's profile, `process_voices`). awva's programs (`rust/awva-sdk` in the submodule, built by the host presets: `awva_programs()`) play them through awva-host, as the plugins and the app do:

| | |
|---|---|
| `awva_render` | The renderer (below). |
| `awva_controls` | The controls a MIDI input gives an engine: awva's MIDI side alone (the decoder, the voices, mono, in Rust), as a controls file. |
| `awva_contract`, `awva_conformance` | The engine contract and the component ABI's conformance, on every engine (strisy as its library). |

#### awva_render

```
awva_render --engine va --preset pad --ctl build/host/performances/default.ctl --wav va_pad.wav
awva_render --engine ep --preset 3 --nv 10 --ctl build/host/keys/legato.ctl --fx --wav ep.wav
awva_render --engine build/host/components/strisy.so --ctl build/host/keys/legato.ctl --wav strisy.wav
awva_render --engine bowed --midi tune.mid --wav bowed.wav
awva_render --list
```

(`build/host/cargo/release/awva_render`.) Its input is one controls file (`--ctl`: per block, 10 voices' pitch, pressure, pressure rate, timbre and notes started (`nsc_voice.starts`: a new value is a new note, +1 at each key press), and the instrument's sustain, acceleration and spin), or MIDI (`--ump`, `--midi`) through the component's own MIDI side. The scripted performances (awva's `tools/harness/performance.h` is "default", `perf_<x>.h` is "<x>") are controls files the build writes, `build/host/performances/<name>.ctl`; so are the firmware's key streams (`tools/harness/keys/<name>.csv`, scripted by `make_keys.py`, in the format `striso record-keys` records): `build/host/keys/<name>.ctl` (`tools/harness/keys_ctl.cpp`, `key_stream.h`: the keys' voices, pitch and controls as a host makes them). `keys_ctl <stream.csv> <out.ctl>` does the same for any stream; `tools/harness/controls_file.h` reads them for the tests.

The log on stderr says exactly what played:
- the engine and where it is (its crate, or the library's path);
- the preset, by number and name, and whether it is the engine's default;
- the voices and the rate;
- the input: kind, absolute path, size, FNV checksum and length.

The WAV's INFO chunk says the same. An unknown engine, preset or library, a file that can't be read, no input or two, or too many voices all stop it with exit code 2. It never falls back to something else. stdout gives `hash <FNV-1a 64 of the float bits>`. `--check`, `--expect` and `--golden-name` make it the golden render test (`tests/CMakeLists.txt`).

strisy with extra compiler flags: `tools/harness/render_strisy.sh` (its library built with them, `strisy_custom`, and awva_render).

#### MIDI in and the voices

Two pure units (no HAL, no heap) are how MIDI in plays the internal synth: the board's `synth_control.cpp` runs them. awva's PC components run their Rust port (awva's MIDI side, `rust/awva-component/src/midi`), and the test below holds the two to the same controls.

**`awva/ump.h`, `ump::Decoder`: the notes and the instrument's messages.**
- The MPE lower zone: per member channel, its bend times the bend range, pressure and CC74.
- The other channels' notes, with poly and channel pressure, CC1 and CC74.
- Velocity becomes a strike that fades ×0.6 every 2 ms; note-off velocity becomes the release.
- With 16 notes held, a new one takes the oldest.
- The RPN select, the notes' bend range (RPN 0: at least 1, not the zone master channel's), the MCM (RPN 6 on channel 1: the zone's members, at most 15), the instrument's bend (pitch bend outside the zone, ±2 semitones), the pedal (CC64).
- Its host gets `note_started`, `note_changed`, `note_silenced`, `note_dropped`, and the instrument's messages. The host also says which channels its own MIDI out used lately (`echoed`) and gives the bend range.

The rules are the unit's. What follows from them is the host's: the board reconfigures its MIDI out on an MCM, moves its keys' `note_offset` with the bend, and knows which channels carry its own bends (echoes). The board's remote-control CCs (volume, modes, intervals) stay in `synth_control.cpp`.

**`awva/voice_allocator.h`, `VoiceAllocator`: which note plays which voice.**
- **The rule, in order:**
  1. a repeated note keeps its voice;
  2. else a voice no note has had;
  3. else the quietest released voice;
  4. else the quietest held voice, if it is quieter than the new note;
  5. else none.
- **The level estimate:** set at the note-on (pressure + strike), raised to its floor, and decaying ×0.998 − 0.0005 per 2 ms tick.
- **What a note is:** a number. It knows no MIDI channels: on the board it is a key or a MIDI in note's slot (its Button).
- **The host's part:** it says which notes are held and gives their level floor. Voices below `first` are the host's (the board's Mono mode).

MIDI is taken in 2 ms steps, as on the board: the voices' level decay and the strike fade first, then the step's messages.

`virtual.midi in: ...` feeds MIDI performances (`virtual/tests/midi/*.ump`) through the board and through awva's MIDI side (`awva_controls`), and requires bit-identical engine controls:
- an expressive one: MPE and master-channel notes, bends, pressures, the pedal;
- a crowded one: 16 notes over 10 voices, so released and held voices are taken.

## Tests

| | |
|---|---|
| `contract.<engine>.*`, `contract16.<engine>.*` | awva's engine contract (`awva_contract`) on every engine, strisy as its embedded library: the declaration, init, release, reset, determinism, independence, fuzz, the parameters and their text, presets, voice stealing, inputs, the FTZ guard and subnormals, memory, rates, re-press, slur, tuning. |
| `conformance.<engine>.*` | The component ABI's checks (`awva_conformance`) on every engine's library. |
| `sdk.*` | The board's MIDI 2.0 out (`ump_out.h`); awva's C++ host kit (the decoder, the voice allocator, mono, the helpers) and the C++ shim. |
| `awva_render.*` | The log names engine, preset and input; bad arguments are refused. |
| `render.*`, `target.*`, `virtual.render.*` | The golden checksums: host, QEMU (the board's arithmetic) and through the virtual board's firmware. All three go through the contract. |
