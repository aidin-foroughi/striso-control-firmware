# The preset store: the user's sound presets in flash

> ⚠ **This is the first application code that writes the board's flash.** Until now only the UF2 bootloader wrote flash (the app, the config sector). The code is behind the build option `STRISO_BANK2_WRITES`, which is **off by default**. With it off, the store does not exist on the board: no flash register is touched and bank 2 is not read. The virtual board always has the store, in RAM. Turn it on only for the guarded hardware test at the end of this page, with the user told first.

Code:

- `src/app/preset_store.hpp`: the store, HAL-free.
- `src/app/bank2_flash.h`, `bank2_flash.cpp`: flash bank 2, the board's driver (shared with the engine modules).
- `virtual/board/bank2_flash_host.cpp`: the virtual board's bank 2 (RAM, with the board's rules, power cuts and a count of every erase and write per sector).
- `src/app/presets.cpp`: the console commands, in `doc/presets_console.md`.

## Where: bank 2, sectors 0 and 1

Bank 2 is shared by two users of one driver (`src/app/bank2_flash.h`), behind one build option, `STRISO_BANK2_WRITES`:

- sectors 0-1: this preset store;
- sectors 2-6: engine-module slots (doc/engines.md, Engine modules);
- sector 7: the devspec, never written.

| address | what | written by |
|---|---|---|
| 0x08000000, 128 KB | bootloader | nobody (never touched) |
| 0x08020000, 128 KB | config sector (settings) | the bootloader (CONFIG.UF2) |
| 0x08040000 .. 0x080fffff | fwinfo and the application | the bootloader (app UF2) |
| **0x08100000, 128 KB** | **preset store, sector A** (bank 2, sector 0) | **the application, with `STRISO_BANK2_WRITES`** |
| **0x08120000, 128 KB** | **preset store, sector B** (bank 2, sector 1) | **the application, with `STRISO_BANK2_WRITES`** |
| 0x08140000 .. 0x081dffff | engine-module slots, bank 2 sectors 2-6 (doc/engines.md, Engine modules) | the application, with `STRISO_BANK2_WRITES` (the module installer) |
| 0x081e0000, 128 KB | devspec: serial, factory calibration | the factory / bootloader |

**The application is now linked into bank 1 only.** In `ld/STM32H743xI_uf2.ld`, `flash0` ends at 0x08100000 (764 KB; the image, strisy built in, uses about 270 KB today). Before this change, `flash0` ran on into bank 2 up to the devspec sector.

Keeping the app in bank 1 has two effects:

1. A growing app can never be placed over the store.
2. A bank that is being written can't be read, but the other bank can. The code that runs (the audio thread, interrupts, USB) is all in bank 1, so writing bank 2 never stalls it.

`striso flash` (the board tool, `tools/striso`; then `tools/striso.py`) now refuses any UF2 block outside 0x08040000..0x08100000. It used to allow blocks up to the devspec sector. Its backup also writes `RESTORE_presets.uf2` (0x08100000..0x08140000).

## The format

A flash word is 32 bytes: the H7's programming unit, each with its own ECC. A flash word is written **once** between erases, because writing it a second time breaks its ECC. Everything below is in whole flash words.

```
sector:  [header word][record][record]...[erased words]
header:  magic "APS1", format 1, generation, next_id, reserved, crc32      (32 bytes)
record:  [record header word][text, padded with 0xff to whole words]
         magic "APSR", id (16), kind (1 preset, 2 erased), length, crc32 of the text, crc32 of the header
```

The sector in use is the one with a valid header (magic, format and CRC) and the higher generation. A sector without a valid header is not in use.

### Mount

The board reads the store at boot (`presets_init`), and nothing is written. It scans the active sector's records up to the erased tail.

- a record with a valid header and text CRC enters the index (id → offset, length);
- an "erased" record removes its id from the index;
- a record whose text CRC fails is skipped (a power cut during its text);
- a torn header at the end marks the sector **dirty**. The next write compacts first.
- a damaged header followed by programmed words makes the store **read-only**. The scan checks later words for valid records and deletions. Adding, deleting or compacting from an incomplete index could reuse an ID or discard a later preset, so these operations return a flash error.

The index is 128 entries in RAM (1.5 KB). The texts stay in flash.

### Writes

- **Add** (`StcF`) writes the record header word, then the text words, then reads all of it back and checks it.
- **Delete** (`Stcx`) writes one "erased" record. If there is no room for one, it compacts without that preset instead.
- **Compact** happens when a write doesn't fit, when the store is dirty, and on the very first write:
  1. **Erase the other sector.**
  2. Copy every live preset into it, word by word. A text that no longer reads is dropped.
  3. **Write its header word last**, with generation + 1 and next_id.

  The old sector is left as it is. It has the lower generation, so it is ignored, and it is erased at the following compaction, before it is written. The header-last order is what makes compaction power-safe.
- **Ids** are 1..32767 and never given twice. `next_id` is kept in the sector header, so it survives compactions.

## What a power cut does (at any write)

| cut during | after the restart |
|---|---|
| a record's header word | That word is half written: it doesn't read (ECC) or doesn't check. The scan stops there, so the store is dirty and that preset is not there. The board never replied `F ok`. The next write compacts into the other sector, which drops the half-written word. |
| a record's text | The header is valid but the text CRC fails, so the record is skipped and that preset is not there. |
| an "erased" record | Either the delete happened, or the record is half written (dirty, as above). The preset is still there, and the delete must be sent again. |
| a compaction's erase of the other sector | That sector is half erased and has no valid header, so it is ignored. The old sector is still in use, with every preset. The next compaction erases it again. |
| the copy | The new sector has no header yet, so it is ignored, and the old one is in use. |
| the new header word | It is half written and doesn't read or check, so it is ignored, and the old one is in use. |
| after the new header word | The new sector is in use, with every preset. |

In every case the store holds what it held before the interrupted operation, or that operation complete. It never holds something in between, it never loses a preset the board had confirmed, and the next write works.

This is proven on the host: `tests/test_preset_store.cpp`'s fuzz runs 300 rounds of 60 operations on a simulated flash with the H7's rules (a word written twice counts as a fault, and must never happen). The power is cut at a random write: words half written, erases half done, words left unreadable. After each cut it checks "before or after, and working". On the virtual board, `virtual/tests/test_presets.cpp` cuts the power at every one of the first 70 writes of an upload (`SV_TEST_FLASH_CUT`), and the board restarts and must come up with the store before or after, and working.

A half-written word that happens to read as erased, with no ECC error, would be written again by the next append. The read-back after every write catches that as `F err flash` and marks the store dirty, so it compacts away. This case can't be produced on purpose. The hardware test below includes real power cuts.

## Wear and time

- An H743 sector is rated 10 000 erase cycles. Each compaction erases one sector, and the two sectors take turns, so it takes 20 000 compactions to wear the store out. One compaction happens per sector-full of writes: about 60 presets of 2 KB, or about 4000 deletes. At 10 saves a day that is far more than a lifetime.
- **Time on the board** (datasheet values, 32-bit parallelism): a flash word write takes about 10 to 100 µs, and a sector erase **1 to 4 s**.
  - An 8 KB preset is 257 words, about 25 ms.
  - A compaction is one erase plus the copies, about **2 to 4 s**. It happens on the first write ever, and then once per sector-full.
  - During an erase, the main thread (USB console, USB MIDI in, `synth_tick`, LEDs) waits, polling every 1 ms. The audio thread, the key scanning and the control thread run on: they are other threads, running from bank 1.
- Memory with the store on: about 15 KB of static RAM (the 8 KB text buffer, a parsed preset 4 KB, the report 1.4 KB, the index 1.5 KB) and about 7 KB of flash for the code. The main thread's deepest stack path is 704 bytes of its 1024 (the build's stack check). The factory preset texts (`Stcj`) are in every build, store or not.

## What a board test of save and delete does to the flash

With `STRISO_BANK2_WRITES=ON`:

1. **Boot.** It reads 0x08100000..0x0813ffff. On a board whose bank 2 was never written, all of it is erased: no store, nothing in the index. It writes nothing.
2. **The first save** (`StcF 2 {"title": "test"}`):
   - **erase bank 2 sector 0** (0x08100000..0x0811ffff, 1 to 4 s);
   - write 1 header word at 0x08100000 (generation 1);
   - write the record: 1 header word plus the text, about 1 KB to 2.5 KB, so about 35 to 80 words, at 0x08100020 onward;
   - read it back.

   That is one erase, about 80 word writes, and nothing outside 0x08100000..0x0811ffff.
3. **Each further save** adds 1 + ⌈length/32⌉ words after the last record. There is no erase.
4. **A delete** adds 1 word, an "erased" record. There is no erase.
5. **When sector 0 is full** (about 60 saves, or many deletes): **erase sector 1** (0x08120000..0x0813ffff), copy the live presets into it, write its header (generation 2). Sector 0 is left as it is. At the next compaction it is erased and becomes the target.

Nothing else is written: not the bootloader, the config sector, the app, the devspec (calibration) sector or the option bytes. The driver (`bank2_flash.cpp`, shared with the engine modules) uses only bank 2's registers (KEYR2, CR2, SR2, CCR2). Its sectors are a `bank2::Sector`, 0..6, which can't name sector 7. It checks every offset against the sector and uses a sector erase (never a bank or mass erase). The preset store uses only `presets_a` and `presets_b`, sectors 0 and 1.

**To undo it all:** erase the two sectors, or restore the backup's `RESTORE_presets.uf2`, or `CURRENT.UF2`, which holds all 2 MB. Either way the bootloader writes them back.

## The guarded hardware test plan

**Not run yet. It needs the user's go-ahead, and the board.**

### Risks, stated plainly

1. **New flash-writing code on the hardware.** A bug in the address or sector arithmetic could erase the wrong sector.
   - The worst case is bank 2 sector 7, the devspec: the serial number and factory calibration. That is unrecoverable without the backup.
   - Bank 1 (bootloader, config, app) can't be hit through CR2, which programs bank 2 only. The address check also refuses anything outside 0x08100000..0x0813ffff.
   - Mitigation: the static asserts and runtime range checks; the sector number is only ever 0 or 1; the backup is taken first (`CURRENT.UF2` holds the devspec).
2. **A power cut mid-write leaves a flash word with an ECC double error.** Reading it is a bus fault. The store reads with bus faults ignored, as `config_flash.cpp` does for the config sector, so it sees an error instead of hanging. A fault outside those reads would freeze the board (no watchdog). The cure is the bootloader, which this test never touches.
3. **The 1 to 4 s erase stalls the console and USB MIDI in.** A host could time out. Allow 5 s for a reply.
4. **D-cache:** reads after a write could see stale data. The cache is invalidated after every erase and every word write.
5. **The bootloader's own behaviour with bank 2 is unverified.** We assume it erases only the sectors a UF2 writes. Step 6 checks this.

### Before

- Tell the user what is about to happen, and get "ready".
- Take a backup: `striso backup` copies `CURRENT.UF2` (all 2 MB, the devspec included), `RESTORE_app_only.uf2` and `RESTORE_presets.uf2`. Check that it is there and readable.
- Record the console snapshot: `StcV`, `StcI`, `StcJ`, and the `Stcp` of three voices.
- Record the WinMM MIDI port list.

### Steps

Build `tools/build.sh -DSTRISO_BANK2_WRITES=ON` and flash it with `striso flash` (guarded, app region only).

1. **Boot.** `StcV` answers, and `StcJ` lists the factory presets and `J end` with no user presets. Compare the devspec to the backup's (`StcV`'s serial and calibration date).
2. **First save.** `StcF 2 {"title":"hw test 1"}` gives `F ok 1` within 5 s. `StcJ` shows it, and `Stcj 1` gives its text.
3. **Ten more saves**, from different voices. Then `StcO` each one: `exact`, and `Stcp` matches the voice it came from.
4. **Delete** two (`Stcx`): `x ok`. They are gone from `StcJ`.
5. **Reset** (power off and on). `StcJ` has the same list. `StcO` one: `exact`.
6. **The bootloader leaves bank 2 alone:**
   - flash the same firmware again with `striso flash`; `StcJ` still has the list;
   - write a `CONFIG.UF2` (a settings change); `StcJ` still has the list.
7. **Compaction.** Install 2 KB presets (`StcF 1`) until one answers `F ok` after a pause of about 2 to 4 s: that one compacted into sector 1. `StcJ` has every preset (count them). Reset: still all there.
8. **Power cut (the only uncontrolled step).** Start a large install (`StcF 1`, 8 KB) and pull the USB cable within 20 ms. Plug it back in. The board boots, and `StcJ` has the list with or without that preset. Install one more: `F ok` (it may compact first). Repeat 5 times.
9. **Devspec and config intact:** `StcV`'s serial and calibration date are as before, and `StcN` and the settings presets are as before. Compare a readback of 0x081e0000..0x081fffff (`CURRENT.UF2` from the bootloader drive) with the backup, byte for byte.
10. **The usual flash gates:** the console snapshot diff, `StcI`, V while streaming, `striso check-scan 30`, and the WinMM MIDI port list before and after.

### Afterwards

Restore the store-off firmware (the default build) or keep the store, as the user chooses. To clear the store, flash `RESTORE_presets.uf2` from the backup. If anything failed, restore the whole backup with `CURRENT.UF2`. The bootloader is untouched throughout, so a board stuck in a fault comes back by holding the square button while plugging it in, then flashing.
