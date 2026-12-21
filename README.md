# Striso Control Firmware: expressive synth fork

## Thank you, Piers

The [Striso](https://www.striso.com) is one of the most expressive instruments around. Every key senses pressure, strike velocity and tilt in two directions, and the keys sit in an isomorphic layout where every chord and scale has one shape in every key. Pressing a key feels like touching a string, not pushing a button. The Striso is designed and built by **Piers Titus van der Torren**, along with its hardware, firmware, bootloader, configuration editor and documentation, all of it thoughtful, careful work.

Piers released the firmware as **open source** under the GPL. That's the only reason this fork can exist: it builds directly on his firmware, his key sensing, his MIDI/MPE implementation and his bootloader. Thank you for making something this good and for sharing it. If you like what you hear here, the instrument deserves the credit. Go to [striso.com](https://www.striso.com), the [official firmware](https://github.com/striso/striso-control-firmware) and the [Striso forum](https://forum.striso.com).

This is an **unofficial fork**, not supported by Striso.

## About this fork

**It's vibe coded.** Practically all of the code in this fork was written by an AI coding assistant ([Claude Code](https://claude.com/claude-code)), directed by a musician playing the instrument and saying what sounded wrong. It was tested the hard way: on a real Striso board, with recorded real playing replayed through the engines, memory sanitizers and fuzzing on the PC, and a build that refuses to produce firmware if the DSP would fall off the FPU or overflow its stack. **It works really well.** It's still a fork made for fun, so keep a backup of your current firmware (copy `CURRENT.UF2`, see [Updating firmware](#updating-firmware)).

**The Striso is still a standalone instrument.** Plug in headphones or a speaker and play; you just have many more sounds to play with. Everything the official firmware does still works: MPE and normal MIDI, tunings, presets and the UF2 bootloader. [Striso Live](https://github.com/aidin-foroughi/striso-live), the desktop app below, is an **optional companion**: nothing needs it.

## Big features

### Modelled instruments on the board

The internal synth now has eleven voice engines (strisy built in, the ten awva engines installed as modules: see Updating firmware), several of them physical models that react to the Striso's touch the way the real instruments react to a player:

- **Bowed strings:** a digital waveguide string driven by a friction bow with a modelled body. Pressure is the bow, tilt moves the bow from fingerboard to bridge, and a hard strike gives a short bite. Includes pizzicato.
- **Woodwinds:** physically modelled reeds and flute (clarinets, saxophones, oboe, bassoon). Pressure is breath.
- **Clarinet:** a physical clarinet of its own (B-flat and bass clarinet): a single reed on a cylindrical bore with a register hole, fitted to recordings. Pressure is breath, a strike is the tongue.
- **Brass:** a lip-reed model with a physical bore (trumpet, flugelhorn, trombone, horn, euphonium, tuba, with harmon and plunger mutes).
- **Accordion:** modelled free reeds in registers (clarinet, musette, master, bandoneon, harmonium and more), with reed chambers, cassotto and one shared bellows.
- **Electric pianos:** physically inspired tines and reeds (Rhodes, Wurlitzer, Pianet and more): beautiful harmonics, a bit of grit and lots of presets.
- **Tuned percussion:** modal synthesis of real partials (vibraphone, marimba, glockenspiel, bell, kalimba, wine glass); pressure after the strike rubs and sustains.
- **Virtual analog:** saws, sync, a ladder filter and expressive envelopes.
- **strisy:** the original Striso sound, rewritten in C++ (about 5× less CPU).

All of them play with **10-voice polyphony** through **stereo master effects** (chorus, delay, reverb, tremolo).

### USB audio

The Striso is now also a **class-compliant USB sound card**, called **"Striso Synth"** (48 kHz stereo, 24 or 16 bit). It needs no driver on Windows 10/11, macOS or Linux. You can record the internal synth straight into any DAW or hear it through your computer, while the headphone jack keeps playing at the same time. The audio clock was retuned to run at exactly 48 kHz. It is a USB Audio Class 2.0 device, so Windows uses its low-latency driver (`usbaudio2.sys`), and the board adds about 2.5 ms on its side. The design, descriptors, latency budget and diagnostics are in [doc/usb_audio.md](doc/usb_audio.md).

### Striso Live, the optional companion app

[**Striso Live**](https://github.com/aidin-foroughi/striso-live) is a free desktop app for Windows and macOS. Everything in it is optional, but it makes the new sounds easy to explore. With it you can:

- turn every sound and effect parameter live while you play;
- save your own sounds, and A/B them against the preset;
- see scales (66 of them, including bebop and Barry Harris), chord names and roman numerals on the board as you play;
- set touch sensitivity and even out individual keys, then save them to the board;
- hear the Striso through your computer and record it to WAV;
- play full screen in stage mode.

## What this fork adds, in detail

- **Eleven voice engines on the board, with presets** (strisy built in; the rest are modules, installed with the firmware's `striso_modules` zip):

  | Settings key | Voice | Presets |
  |---|---|---|
  | grey | **strisy** | the original sound, rewritten in C++ (about 5× less CPU) |
  | orange | **VA** (virtual analog) | classic, pad, lead, bass, brass, keys, acid, strings |
  | blue | **modal** (bars and bells) | vibraphone, marimba, glockenspiel, bell, kalimba, wine glass |
  | red | **bowed** (strings) | violin, viola, cello, bass, section, ponticello, flautando, sordino, pizzicato |
  | green | **wind** (reeds and flute) | clarinet, bass clarinet, soprano/alto/tenor/baritone sax, oboe, bassoon, flute |
  | purple | **EP** (electric pianos) | stage, suitcase, mk2, dyno, ballad, bark, neosoul, fm80s, lofi, wurli, wurlibark, pianet, felt, celesta |
  | amber | **brass** | trumpet, flugelhorn, trombone, horn, euphonium, tuba, harmon, plunger, section |
  | pink | **accordion** | clarinet, bassoon, piccolo, violin, musette, organ, master, bandoneon, harmonium |
  | teal | **clarinet** | clarinet, bass clarinet |
  | lime | **reed** | one single-reed model, clarinet to saxophone (the timbre morphs the bore) |
  | lavender | **sine** | awva's minimal example engine: a sine per voice |

  Every voice responds to pressure, strike velocity, tilt (x/y) and the pedal.
- **Live control over USB:** every synth and effect parameter can be read and set while you play. So can the global touch sensitivity (pressure, velocity, tilt, bend, threshold) and a per-key sensitivity factor. You can save them to the board.
- **Fixes:**
  - The motion sensor's I²C bus recovers after a reboot.
  - The key stream saturates instead of wrapping on hard presses.
  - The system reset (settings + bottom-right key) waits until the settings button is released, so it no longer drops into the bootloader by accident.
  - An engine module that crashes or hangs restarts the board once, never in a loop: the board then skips it (and starts on strisy, as every boot without a sound preset), and `Stco`/`Stce` list it as faulted, with the fault and its address, until it is installed again ([src/synth/module_fault.hpp](src/synth/module_fault.hpp)). A thread that overflows its stack faults at once (a 32-byte MPU guard below every thread's stack) instead of writing past it.
  - A hardware watchdog restarts the board when its firmware hangs for 10 s ([src/app/app.cpp](src/app/app.cpp)).
  - **Safe boot:** hold the **octave down** button while powering on and the board loads no engine module: strisy plays, and the start-up LED ramp is blue instead of green. Use it when a module keeps the board from starting; install the module again or erase it from there. (Not the settings button: held at power on, that one opens the UF2 bootloader.)

## Choosing voices and presets on the board

1. Hold the **settings** (square) button.
2. Press a key in the row the official settings card marks **"(future use)"**, or one of the free keys of the row above it: one key per voice, and the indicator LED shows the voice's colour. Out of the box the keys hold the installed engines in turn (strisy, then the modules in slot order: the card in `doc/quick_start_guide.pdf`); Striso Live puts any engine or preset on any of them. The board starts on strisy unless the settings preset names a sound.
3. To step through that voice's presets, keep the key pressed and **nudge it up or down**, or **circle** it. The up/down LEDs show the preset number. Each voice remembers its last preset until power off.

## Mono (for the wind and brass voices)

Hold **settings** and press **key 9**, the fifth key of the second row, next to the flip key. The indicator LED turns teal while it is on and dim red when it is off; press again to switch back. In mono the internal synth plays one voice, played by every held key:
- rolling from one key to the next slurs: the note moves over as the pressure does;
- a key pressed hard while another is held re-articulates (a new attack);
- releasing a key returns to the key still held;
- with nothing held, a key starts a new note as usual.

How the note moves depends on the voice: it glides on strings and synths, changes fingering on winds and brass, and strikes anew on struck sounds. Chords become one voice. MIDI out is unchanged. To have a settings preset switch it on, set **`Mono`** to `on` for that preset in Striso Live's settings (`sP<n>mono`); it is off in every preset until you do.

[`doc/quick_start_guide.pdf`](doc/quick_start_guide.pdf) has the full settings card. [Striso Live](https://github.com/aidin-foroughi/striso-live) also shows it as an overlay on the board.

## Installing Striso Live (optional)

[Releases](https://github.com/aidin-foroughi/striso-live/releases/latest) have a Windows installer, a Windows zip and a macOS `.dmg`. Or use one line.

On macOS:

```sh
curl -fsSL https://raw.githubusercontent.com/aidin-foroughi/striso-live/main/install-mac.sh | bash
```

On Windows (PowerShell):

```powershell
irm https://raw.githubusercontent.com/aidin-foroughi/striso-live/main/install-windows.ps1 | iex
```

## Updating firmware

1. Plug in the Striso board with the **settings (square) button** held down. It attaches as a flash drive.
2. Copy a `.uf2` file to that drive. The board reboots by itself.
3. The current version is in `INFO_FW.TXT`. Copy `CURRENT.UF2` first to keep a backup.
4. The engines other than strisy are modules: install the release's `striso_modules_<version>.zip` (unzip it) with the board tool, `striso install-modules <folder>` ([doc/install_modules.md](doc/install_modules.md)), or from Striso Live. The modules stay installed across firmware updates of the same engine ABI.

`striso flash <uf2>` (the board tool, below) does steps 1 to 3 with its checks: the backup, the board, the version after flashing.

A firmware update doesn't touch the bootloader or your saved settings. To go back, copy an [official release](https://github.com/striso/striso-control-firmware/releases/latest) or your backup the same way.

The UF2 bootloader is at https://github.com/striso/uf2-ChibiOS.

## Building

The firmware is a CMake project (CMake 3.25 or newer, presets in `CMakePresets.json`). The easy way builds in Docker, with the toolchain pinned in `tools/build-env/Dockerfile`: the Arm GNU Toolchain 14.2.rel1, CMake 3.31.6, Ninja and QEMU (for the target renders below). The archives are checksum verified.

```sh
git submodule update --init
tools/build.sh                    # strisy built in; awva's engines are modules (striso install-modules)
striso flash build/firmware/striso_control.uf2     # the board tool (tools/striso; see Tools)
```

The firmware lands in `build/firmware/striso_control.uf2`, next to the `.elf`, `.bin`, `.hex` and `.map`. Other options: `PRESET=firmware-debug` (`-Og`, no LTO, the synth DSP still `-O3`), `SYNTH_OPT="..."`, or any `-D<CMake option>`. `clean` removes the preset's build directory first. Each run configures from its arguments, so an option you leave out goes back to its default, as with make.

The build checks the firmware. If a check fails, the build fails and no `.uf2` is written, so it can't be flashed. It checks that:

- no soft-float helper code got in (the DSP must use the FPU);
- the synth thread's stack is large enough (a call-graph check);
- the load address is right.

The version string the board reports is `<commit date>_<git describe>`, e.g. `2026-12-19_v2.2.4-120-gabc1234`. `striso flash` checks it after flashing.

Without Docker you need cmake, ninja, the arm-none-eabi toolchain, python3 and git:

```sh
cmake --preset firmware && cmake --build --preset firmware
make                              # the same, through the thin Makefile wrapper (also test, gdb)
```

CMake options: `STRISO_SYNTH_OPT`/`STRISO_SYNTH_LTO` (flags of the synth DSP file), `STRISO_USB_AUDIO_PRE_VOLUME`, `STRISO_KERNEL_STATS` (ChibiOS lock-section statistics for `StcU`, on by default), `STRISO_LISTING`. Every build exports `compile_commands.json` for clangd and IDEs.

### Tests

```sh
tools/test.sh                     # host tests (ctest --preset host), in Docker
tools/test.sh host-asan           # the same under AddressSanitizer and UndefinedBehaviorSanitizer
```

The host tests render every engine and preset on the PC: the default and stale-input performances and the firmware's scripted key streams (`tools/harness/keys`). They check that the output is finite, the peak is bounded and released voices fall silent. Each render is compared with a golden checksum (`tests/golden/renders.txt`), so any change to a voice's sound shows up. Unit tests (doctest) cover the live-parameter fuzz, the config record format, the tuning math. The board tool (`tools/striso`) has its own tests: fake consoles and the virtual board (`striso_cli`); the measurements (`tools/analysis`) theirs, on golden output (`analysis`). The USB audio core has a simulation test.

`ctest --preset firmware` (after building the firmware and `--target target_renders`) checks the USB descriptors and the UF2. It also runs strisy compiled for the board's CPU, and every awva engine as the board's module (installed into a slot, relocated, opened in place), under QEMU, as a Cortex-M7 with the board's FPU settings, and compares the output with `tests/golden/target_renders.txt`. That shows what a compiler change does to the board's arithmetic. The motion filter runs there too, against the old motion math, bit for bit (`target.motion`). After an intended change to the sound, `tools/update_goldens.sh` rewrites both golden files.

`tools/format.sh` (clang-format) and `tools/tidy.sh` (clang-tidy) cover our C++. CI (`.github/workflows/firmware.yml`) runs all of it on every push, with the virtual board's tests on Windows and macOS, and publishes a release for every `v*` tag (see Releases).

**Before a push, run `ci/local.sh`:** every CI job on the commit, with the same `ci/<job>.sh` scripts as GitHub (Linux in Docker, Windows here, macOS on the Mac named by `git config ci.mac`).
Jobs from every repository's runs take turns through one queue per machine, a lane each (`ci/local_lib.sh`), so runs at once don't slow each other down (run by run, each run's longest job first); to stop a run, stop its `ci/local.sh`, never a job by a pattern. `ci/local.sh --affected [<base>]` runs only the jobs whose inputs changed since `<base>` (default: upstream main), for iterating; the full run is the one before a push.

### Testing without the hardware: the virtual board

`virtual/` builds the firmware's logic as a library for the PC, **striso_virtual** (`.dll`, `.dylib`, `.so`), from the board's own source files: `synth_control.cpp`, `synth_strisy.cpp` as the board has it (strisy built in; every awva engine a module, from its package in a slot: the tests boot on a store of all of them, as the board's install leaves its slots), the USB console and its protocol (`console.cpp`), the message path (`messaging.cpp`, `control_thread.cpp`), `config_store.cpp`, the LEDs (`led.cpp`) and the motion math (`motion_filter.cpp`). They run on a small ChibiOS/HAL stand-in (`virtual/hal`): the firmware's threads run one at a time by priority, in virtual time (the 2 kHz tick, the codec's 32-frame block interrupt, the 1 ms USB frame), so a run is deterministic. What only the hardware has is replaced (`virtual/board`): key and control messages are injected where the key scanner sends them, so the firmware's own `synth_message` path runs; motion where the sensor thread reads it; the USB bulk console is a pair of byte queues with exactly the board's protocol (`Stc` commands, Q writes, the S/s binary stream). StcB opens the bootloader's drive as a directory, and a UF2 written there is flashed into the virtual board's config. No firmware file is changed for it; the board build is the same.

```sh
tools/virtual.sh            # build and test natively (Windows: clang with Visual Studio's libraries; macOS: Xcode's clang)
UNIVERSAL=1 tools/virtual.sh                                       # macOS: arm64 + x86_64 in one library (build/host-virtual-universal)
python3 tools/ctest_arch.py build/host-virtual-universal arch -x86_64   # its x86_64 slice's tests, under Rosetta
cmake --preset host-virtual && cmake --build --preset host-virtual && ctest --preset host-virtual
```

The library is `build/host-virtual/virtual/striso_virtual.*`; its API is `virtual/include/striso_virtual.h` (boards, render and taps, real time, the console and USB MIDI, key/control/motion injection, LEDs and state, the flash). Its tests (`ctest -L virtual`, also part of `tools/test.sh`):

- every golden render of every voice entry, strisy's and every module's presets (default, stale and recorded performances, the effects) through the board's synth thread, bit for bit with `tests/golden/renders.txt` (Windows x64, macOS arm64 and x86_64, Linux);
- the key streams (`tools/harness/keys`) through the firmware's message path, replayed on the straight engine: bit for bit;
- voice switches leave nothing behind (an engine renders its golden after another ran);
- console transcripts (`virtual/tests/transcripts`) and the real board's replies to the read-only commands, field for field (`transcripts/board`, recorded from a Striso);
- the API: sound, LEDs, resets, the bootloader drive and its config, determinism, real time.

Striso Live uses it as its **Virtual** Striso, and to audition a build with a real Striso as the controller (`--virtual-lib=<build>/virtual/striso_virtual.dll`): see its README. It copies no firmware code: the boot and main loop (`app.cpp`) and the motion math (`motion_filter.cpp`) are compiled as they are.

### Releases

A `v*` tag publishes a GitHub release (CI's `release` job, after every test has passed):

| File | What |
|---|---|
| `striso_control_<version>.uf2` | the firmware, strisy built in; `<version>` is what the board reports, e.g. `2026-12-19_v2.3.0-0-gabc1234` |
| `striso_modules_<version>.zip` | the board's engine packages of the same build (every awva engine's `<id>.awvapkg`): unzip, then `striso install-modules <folder>` |
| `striso_virtual-<tag>-windows-x64.zip` | the virtual board for Windows x64 (`striso_virtual.dll`); needs the Microsoft Visual C++ 2015-2022 runtime, 14.28 or later |
| `striso_virtual-<tag>-macos-universal.zip` | the virtual board for macOS 11 and later, Apple silicon and Intel (`libstriso_virtual.dylib`, arm64 + x86_64) |
| `SHA256SUMS` | `sha256sum -c SHA256SUMS` |

Each zip holds the library, `striso_virtual.h`, `COPYING`, the factory store and `manifest.json`. The factory store is the board's install of the engine modules (every awva engine in its slot, as `virtual/tests/stores/factory.store` is built: `factory.store`, on macOS `factory.store.arm64` and `factory.store.x86_64`): a host starts a board on a copy of it (`sv_options.module_store`) to have the engines the board has; without one the board is strisy alone. The manifest names the stores (`factory_store`, by architecture) with their sha256s, and holds the release version, the firmware version and the C API version the library itself reports (`sv_firmware_version`, `sv_api_version`), its sha256, the commit, what it links and the minimum OS. Striso Live loads the virtual board at run time and does not ship it. The macOS library is built with `UNIVERSAL=1 tools/virtual.sh` and its tests run on both slices; `tools/package.sh` loads each slice and refuses a library that links anything outside the system.

`tools/release_dryrun.sh` makes the Windows parts on a PC into `dist/`, with the same scripts and tests (`--no-tests` to skip them): the UF2, the modules zip, the Windows zip and `SHA256SUMS`, then checks them (`tools/package.sh check`: the sums, every UF2 block, every package's header in the modules zip, each virtual zip against its manifest). Nothing is pushed or tagged.

### Layout

| Path | What |
|---|---|
| `src/app` | main, the USB console and protocol (console), the message path (the typed event queue, the control thread, the wire frame), configuration, the board's information page (CONFIG.HTM in update mode) |
| `src/drivers` | codec, key scanning (ADC), motion sensor and its filter, LEDs (the presenter over the PWM), aux jack (the JackDetector), serial MIDI |
| `src/usb` | USB descriptors, bulk console, USB MIDI, USB audio |
| `src/synth` | the synth thread and controls (`synth_strisy.cpp`, `synth_control.cpp`), the tuning math |
| `dsp/include/striso_dsp` | strisy (the engine built in) and its traits (`engines/strisy.h`, awva's contract: `engine.h`), header only, C++20, no HAL; the other engines are awva's, in Rust, board modules ([doc/engines.md](doc/engines.md)) |
| `awva` | the engines repository (a submodule, pinned): the engines in Rust (board modules), the component ABI (`nsc/nsc.h`), the C++ the board builds on (the C++ shim `nsc/shim.h`, `nsc/package.h`, MIDI in `awva/ump.h`, `voice_allocator.h`, `mono.h`, presets `awva/preset.h`, the engine contract `awva/engine.h`), and its programs on the PC (`awva_render`: any engine and preset from a controls file or MIDI to WAV; `awva_controls`; the contract and conformance suites) |
| `board`, `cfg`, `ld` | board definition, ChibiOS configuration, linker script |
| `cmake` | toolchain file, ChibiOS integration (from its own make fragments), version, post-build checks |
| `tests` | host tests and golden checksums |
| `virtual` | the virtual board: the firmware's logic as a PC library (striso_virtual), its HAL stand-in and tests |
| `tools` | PC tools, the Docker build environment, the renderers |
| `third_party` | ChibiOS and uf2 (submodules), doctest |

Blame skips the formatting commit when you run `git config blame.ignoreRevsFile .git-blame-ignore-revs`.

## Tools

`tools/` holds the PC-side tooling.

- `tools/striso/`: **the board tool**, `striso`, in Rust. It talks to the board's USB console through Striso Live's crates (`striso-proto`, `striso-usb` on nusb: no libusb), pinned to one commit of that repository. Build it once with `cargo install --locked --path tools/striso` (the `striso` command on the PATH), or run it in place with `cargo run --release --manifest-path tools/striso/Cargo.toml -- <command>`. `striso help` lists the commands:
  - read the version, threads, CPU load and profile, the module slots (`slots`, a faulted module flagged) and bank 2's flash controller (`bank2`); send any console command (`cmd`);
  - list and set live parameters (`params`, `set`) and select voices (`voice`);
  - save the touch settings (`save-touch`: the board builds the config, the tool checks it, backs up the old one and reads the values back after the reboot);
  - back up the board (`backup`: `CURRENT.UF2`, all 2 MB, and its restorable parts) and flash safely (`flash`): it refuses any block outside the app region (bank 1), backs up first and health-checks the board after the reboot (the console, the version, the load, the synth's stack), with the recovery steps when something is wrong; `check-uf2` runs the file's checks alone;
  - install the engine modules (`install-modules`, guarded, in the build's order: [doc/install_modules.md](doc/install_modules.md));
  - check the board (`smoke`, `check-scan`), record the key stream (`record-keys`), the raw key scans (`record-raw`) and every key's pressure under a load (`calib`), and read the USB descriptors (`descriptors`, checked by `tools/usbaudio/check_descriptors.py --dump`).

  `--virtual <striso_virtual library>` runs any command on the virtual board instead (`--store <file>`: its module slots). Its tests (`cargo test` in `tools/striso`; ctest `striso_cli` with the virtual board's build) cover the guards on fake consoles and run against the virtual board.
- `tools/analysis/`: **the measurements**, `analysis`, in Rust (no dependencies, no board): `compare` (two renders: SNR overall and of the worst 0.5 s, `--perceptual` loudness and band energies, `--wav`; exit 1 when the lengths differ or the test has a non-finite sample) and `usb-tone` (a recording of the board's USB test tone: level, frequency, every glitch). Run it with `cargo run --release --manifest-path tools/Cargo.toml -p analysis -- <command>` (or `cargo install --locked --path tools/analysis`); `analysis help` lists the commands. Its tests hold its reports on synthetic files as goldens (`cargo test -p analysis` in `tools/`; ctest `analysis`).
- `tools/Cargo.toml`: the Rust tools are one workspace (`striso`, `analysis`): one `Cargo.lock`, the toolchain in `tools/rust-toolchain.toml`, the style in `tools/rustfmt.toml`; builds in `tools/target/`. `tools/format.sh` and `tools/tidy.sh` run rustfmt and clippy on all of it.
- `tools/harness/`: the key streams the engines are rendered with (`keys/<name>.csv`, scripted by `make_keys.py`; `key_stream.h` makes a voice's controls of them, `keys_ctl` writes them as awva_render controls files); the scripted performances (`performance.h`, `perf_<name>.h`) are awva's. `build/host/cargo/release/awva_render --engine <name> --preset 2 --nv 10 --ctl build/host/keys/<name>.ctl --wav x.wav` renders one (its log names the engine, preset and input file; strisy is `--engine build/host/components/strisy.so`), `tools/harness/render_strisy.sh <name> "<flags>"` strisy with extra compiler flags. `cmake --build --preset host --target render_wavs` writes a WAV of every engine.
- `tools/target_render/`: the engines compiled for the board's CPU and run under QEMU (see Tests).
- `tools/virtual.sh`: builds and tests the virtual board natively (see Testing without the hardware).
- `tools/package.sh`, `tools/release_dryrun.sh`: the release files and a dry run of a release (see Releases). `tools/ctest_arch.py` runs a build's tests under a launcher (`arch -x86_64`). `tools/ci_ccache.sh`, `tools/ci_docker.sh`: CI's ccache and its runs in the build image.
- `tools/build.sh`, `tools/test.sh`, `tools/update_goldens.sh`, `tools/format.sh`, `tools/tidy.sh`: run in Docker (see Building).
- `tools/usbaudio/`: USB audio descriptor checks (UAC2) and a simulation of the audio buffer and clock-rate matching (servo, latency per ring target); a test-tone recording is checked by `analysis usb-tone`. On the board: `striso cmd U` prints the stream statistics, `cmd u` toggles a test tone, `cmd t096` sets the ring target (see [doc/usb_audio.md](doc/usb_audio.md)).

## Credits and licence

The Striso instrument and its original firmware, hardware and documentation are by **Piers Titus van der Torren** and contributors ([striso.com](https://www.striso.com)): all the credit for the instrument goes to them. This fork's additions are by Aidin Foroughi, vibe coded with Claude Code. The firmware is licensed under the GNU GPL v3 or later, as the original is; see the source file headers.
