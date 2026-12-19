# Installing the engine modules (`striso.py install-modules`)

The board's firmware has one engine built in, strisy. Every awva engine reaches it as a module: an engine package (`.awvapkg`) installed into one of the 15 slots in flash bank 2 (sectors 2-6). The modules run from the next boot, after the built-in strisy in the voice list.

`tools/striso.py install-modules <dir>` installs a directory of packages (`<dir>/<engine>.awvapkg`) in one guarded run:

```
striso.py install-modules <dir> --dry-run                     # the packages checked, the plan; no board
striso.py install-modules <dir>                               # every check against the board, the plan; writes nothing
striso.py install-modules <dir> --yes --backup <CURRENT.UF2>  # the install
# power-cycle the board (unplug and replug USB), then
striso.py install-modules <dir> --verify                      # read only: installed, loaded, in the voice list
```

- **The order** is `--order` (engine ids, comma separated). The default, `va,modal,bowed,wind,ep,brass,accordion,clarinet,reed,sine`, gives an empty board's slots 0-9. The voice list then numbers its entries as the old image with every engine built in did: strisy 0, va 1-8, ..., clarinet 65-66, then reed and sine.
- **The board picks the slot** (`src/synth/module_store.hpp`): the slot that holds the same engine (replaced), else the first empty or unfinished one. The plan predicts it and lists every slot: what it holds now, what it will hold, and what is kept. If the board takes another slot, the run stops.

## Before it writes anything

- **The packages:** every checksum (the package header, the section table, every section, the module header), an image for the board (`armv7em-fpv5-d16-softfp`), and the engine id the file is named for.
- **The board:**
  - It answers `StcV`, and it lists its slots and their limits (`Stco`).
  - It runs the strisy image: no engine but strisy is in its voice list (`Stcv`) without a slot that gives it (`Stce`).
  - Every package fits its limits: the ABI, the image's size, the hot, stream and bulk regions, the stack, and the voices.
  - There is a slot for every package.
- **`--yes`,** and a backup of the board's firmware: `--backup <file>` (`striso.py backup`'s copy of `CURRENT.UF2`, whose version must be the board's) or `--backup-done`.

## While it writes

Each package goes in through `Stci`, one at a time. The board reports a crc32 of what it received every 4 KB, and each is checked against the package's own. The board reads the slot's image back and checks its crc before it writes the header, and its `m ok <slot> <id> <version> <abi>` must name the package. Then the slot is listed again (`Stco` reads it back: its header, its record, its image's crc) and must be `ok` with the package's id, version, ABI and size.

The first failure stops the run, with a line saying what to do:
- A slot whose install stopped lists as `partial` (or `disabled: ...`) and is never run. The board keeps playing what it had.
- Running the same command again replaces what is there and fills the partial slots first.
- `m err erase failed` on the first package means the firmware doesn't write bank 2 (built without `STRISO_BANK2_WRITES`), or that the flash driver refused or failed the erase. Nothing has changed: `striso.py bank2` (read only) says which.
- `m err timeout: no byte for <ms> ms at <bytes> of <length>`: the board had no byte for longer than its stale interval (100 ms). The tool stops sending the package then (the board would read the rest as commands). Before the fix of 2026-12-19 every install on the board stopped this way at its slot's erase (1.1 to 2.2 s, counted as the host's silence), with nothing written.
- After any stop the tool prints `Stcb`'s three lines: bank 2's controller (lock, status, bank swap, write protection), then the erases and the flash words written since boot, the last of each, how long it took and how it ended.

The run writes only the module slots, bank 2's sectors 2-6. A slot's sector holds three slots, so its neighbours are staged in RAM and written back. The preset store (sectors 0-1) and `devspec` (sector 7: the serial and calibration) are never touched.

## Reading the board's flash state

`striso.py bank2` sends `Stcb`, which writes nothing:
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

`--virtual <striso_virtual library> --store <file>` runs the same install on the virtual board, with its slots in the store file. It reboots the virtual board and verifies at the end. The packages need the PC's image (e.g. `x86_64-windows`); the virtual board refuses the board's. `tests/test_striso_py.py` checks the guards and the stops on a console that answers as the firmware does.
