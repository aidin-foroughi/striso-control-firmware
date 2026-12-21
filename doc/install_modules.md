# Installing the engine modules (`striso install-modules`)

The board's firmware has one engine built in, strisy. Every awva engine reaches it as a module: an engine package (`.awvapkg`) installed into one of the 15 slots in flash bank 2 (sectors 2-6). The modules run from the next boot, after the built-in strisy in the voice list.

`striso install-modules <dir>` (the board tool, `tools/striso`: see the README's Tools) installs a directory of packages (`<dir>/<engine>.awvapkg`) in one guarded run:

```
striso install-modules <dir> --dry-run   # the packages checked, the order; no board
striso install-modules <dir>             # every check against the board, the slots, what may be lost; writes nothing
striso install-modules <dir> --yes       # the install
# power-cycle the board (unplug and replug USB), then
striso install-modules <dir> --verify    # read only: installed, loaded, in the voice list
```

- **The order** is `--order` (engine ids, comma separated), else the folder's `order.txt` (one id a line). The firmware build writes `order.txt` beside the board's packages (`build/firmware/modules/`) from the one factory list, `STRISO_FACTORY_MODULES` in `cmake/factory.cmake`, which the configure checks against awva's engines (an engine awva renamed or dropped fails the build). With neither, nothing is written. On an empty board the order is the slots' order, and the voice list's: strisy first, then each module's entries.
- **The board picks the slot** (`src/synth/module_store.hpp` pick_slot): the slot that holds the same engine (replaced), else the first empty or unfinished one. The tool lists the slots as they are and reports the slot the board names (`m write <slot>`, before it erases anything); it doesn't predict it. A package with no slot left is refused by the board before anything is written (`m err no free slot`).

## Before it writes anything

- **The packages:** every checksum (the package header, the section table, every section, the module header), an image for the board (`armv7em-fpv5-d16-softfp`), and the engine id the file is named for.
- **The board:**
  - It answers `StcV`, and it lists its slots and their limits (`Stco`).
  - It runs the strisy image: no engine but strisy is in its voice list (`Stcv`) without a slot that gives it (`Stce`).
  - Every package fits its limits: the ABI, the image's size, the hot, stream and bulk regions, the stack, and the voices.
  - There is a slot for every package.
- **What may be lost** is printed first, in the words every program that installs uses (Striso Live too: striso-proto's `INSTALL_RISK`): the erase of a slot's sector puts its two neighbour slots back from RAM, so a power loss or an unplug meanwhile can lose them; they are installed again from their packages. Presets, settings and calibration are never written, so no firmware backup is asked for.
- **`--yes`.**

## While it writes

Each package goes in through `Stci`, one at a time. The board reports a crc32 of what it received every 4 KB, and each is checked against the package's own. The board reads the slot's image back and checks its crc before it writes the header, and its `m ok <slot> <id> <version> <abi>` must name the package. Then the slot is listed again (`Stco` reads it back: its header, its record, its image's crc) and must be `ok` with the package's id, version, ABI and size.

The first failure stops the run, with what to do (striso-proto's `install_recovery`, as Striso Live says it):
- A slot whose install stopped lists as `partial` (or `disabled: ...`) and is never run. The board keeps playing what it had.
- Running the same command again replaces what is there and fills the partial slots first.
- `m err erase failed` on the first package means the firmware doesn't write bank 2 (built without `STRISO_BANK2_WRITES`), or that the flash driver refused or failed the erase. Nothing has changed: `striso bank2` (read only) says which.
- `m err timeout: no byte for <ms> ms at <bytes> of <length>`: the board had no byte for longer than its stale interval (100 ms). The tool stops sending the package then (the board would read the rest as commands). Before the fix of 2026-12-19 every install on the board stopped this way at its slot's erase (1.1 to 2.2 s, counted as the host's silence), with nothing written.
- A write waits up to 20 s for the board to take its bytes: the erase holds the console while its USB queue (512 bytes) is full.
- After any stop the tool prints `Stcb`'s three lines: bank 2's controller (lock, status, bank swap, write protection), then the erases and the flash words written since boot, the last of each, how long it took and how it ended.

The run writes only the module slots, bank 2's sectors 2-6. A slot's sector holds three slots, so its neighbours are staged in RAM and written back. The preset store (sectors 0-1) and `devspec` (sector 7: the serial and calibration) are never touched.

## A module that faulted

When a module faults while it runs, the firmware marks its slot (a word at the slot's end) and never runs it again: `Stco` lists it as `disabled: faulted (pc <hex>, cfsr <hex>)`. `striso slots` (read only) flags it, `--verify` names it, and an install lists it among the slots. Installing the same engine again replaces it in its slot (the slot is erased, the mark with it).

A module that takes the board down where nothing can blame it (a hang with the interrupts off) is ended by the watchdog's reset (10 s), and runs again when it is next chosen. When it keeps the board from starting (the power-on voice), hold **octave down** while powering on: the safe boot loads no module (`Stce` lists each slot as `e err safe slot<k>|safe boot: no module is loaded`, the start-up LED ramp is blue), so the module can be installed again or erased (`striso cmd z<NN>`).

## Reading the board's flash state

`striso bank2` sends `Stcb`, which writes nothing:
```
bank2 writes on|off cr2 <hex> sr2 <hex> optsr <hex> wpsn2 <hex> prar2 <hex> scar2 <hex>
bank2 erase <n> failed <n>[ last sector <k> <why> <ms> ms ended sr2 <hex>]
bank2 program <n> failed <n>[ last sector <k> offset <hex> <why> <ms> ms ended sr2 <hex>]
```
- `writes`: the build writes bank 2 (`STRISO_BANK2_WRITES`); `off` refuses every erase and write.
- `cr2` bit 0 is LOCK (1 between writes); `sr2` bit 0 BSY, bit 2 QW (0: idle), bits 17-26 the errors.
- `optsr` bit 31 is SWAP_BANK: it must be 0 (the driver refuses to write otherwise). `wpsn2` bit n 0: sector n write protected (the driver refuses it). `prar2` / `scar2` with start > end (`000000FF`): no PCROP or secure area.
- `erase` / `program`: how many since boot and how many failed; the last one's sector (and offset), `why` (`ok`, `error`, `busy`, `locked`, `write protected`, `banks swapped`), its time (a sector erase: 1.1 s typically, 2.2 s at most) and SR2 when it ended (bit 16 EOP is the end of an operation, not an error).

## Without the board

`--virtual <striso_virtual library> --store <file>` runs the same install on the virtual board, with its slots in the store file. It reboots the virtual board and verifies at the end. The packages need the PC's image (e.g. `x86_64-windows`); the virtual board refuses the board's. The tool's tests (`tools/striso`, ctest `striso_cli`) check the guards and the stops on a console that answers as the firmware does, and run installs, their verify and a faulted module on the virtual board.
