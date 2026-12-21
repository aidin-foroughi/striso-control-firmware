# Sound presets on the console

This is the protocol a host (Striso Live, the board tool `tools/striso`) uses for the board's sound presets: list, read, install, save the current voice, delete, and open one as the sound. The board's code is in `src/app/presets.cpp`, the grammar in `src/app/console.hpp`, and the store in `doc/preset_store.md`.

Every command is `Stc` and a code byte, then its payload. Multi-byte numbers are little-endian. Replies are lines ending in `\r\n`.

| command | payload | what |
|---|---|---|
| `StcJ` | none | the list |
| `Stcj` | id (2) | one preset's text |
| `StcF` | kind (1), length (4), then `length` bytes | install a file (kind 1), or save the current voice (kind 2) |
| `Stcx` | id (2) | delete a user preset |
| `StcO` | id (2) | open a preset as the sound |

On `mod-limits`, with `StcW` (the two-byte voice select) and `Stce` (the engine report, striso-live `docs/flows.md` §10), these letters are all free.

## Presets and their ids

A preset is an `awva-preset/1` JSON text: the engine's id and parameter-schema hash, a title, a description, the heroes, and every parameter by name. The format is defined in `awva/dsp/include/awva/preset.h`, with the factory files in `awva/presets/`.

Each preset has an id from 1 to 65535:

| ids | what |
|---|---|
| 1 .. 32767 | **user presets**, in the board's store. An id is never given twice, even after a delete. |
| 32768 + 256·(slot + 1) + preset | **factory presets**: the voice entries (`Stcv`). `slot` is the module slot of the entry's engine (`Stco`; the built-in strisy counts as slot -1), and `preset` is its factory preset (0 for an engine without presets). For example va:pad, va in slot 0, is 32768 + 256·1 + 1 = 33025. |

A factory id stays its preset's while the engine's module stays in its slot: presets added to other engines, a module that fails to load, an install into another slot leave it alone. It changes only when the engine moves to another slot.

**The store can be off.** On the board the store exists only in a firmware built with `STRISO_BANK2_WRITES=ON`, which is off by default and needs a guarded hardware test before it is turned on (`doc/preset_store.md`). Without it, factory presets work (list, text, open), and every user-preset command answers `... store off`. The virtual board always has the store.

## `StcJ`: the list

```
J <id> <engine> <version> <title>|<description>
...
J end <n>
```

The factory presets come first, in voice order, with version `-`, the title being the preset's (or engine's) name, and an empty description. The user presets follow, in the order they were stored.

The fields:

- `<engine>` and `<version>` contain no spaces: a space or control character is shown as `_`, and an empty one as `-`.
- `<title>` runs from after the version's space to the first `|`. A `|` inside a title is shown as `/`.
- `<description>` is the rest of the line. It may contain `|`. Control characters (a newline, for example) are shown as spaces.
- A user preset that no longer reads (flash damage) is listed as `J <id> ? - (unreadable)|`.

When the store is off, `J store off` comes just before `J end`. `<n>` counts the preset lines. To show more than this (the heroes, the parameters), read the text with `Stcj`.

## `Stcj <id:2>`: a preset's text

```
j <id> <bytes>
<the text, line by line>
j end
```

This works for the built-in engine's **factory presets** too: their texts are compiled into the firmware. An engine loaded at run time (an engine package's, installed into a slot) keeps its preset files in its package, not in the slot, so its factory presets answer `j err no text <id>` (a host reads them from the package). User presets are exported with LF line endings, including texts uploaded with CRLF.

`\n` is sent as `\r\n`. The byte count excludes carriage returns. A host reconstructs the exported text by joining the lines with `\n`, plus a final `\n` when the text had one (`<bytes>` tells you).

Errors:

- `j err no preset <id>`
- `j err no text <id>`: a factory voice of an engine without presets (strisy).
- `j err store off`
- `j err unreadable`: this comes after a partial text, in place of `j end`.

## `StcF <kind:1> <length:4>`, then `<length>` bytes: install or save

The console takes exactly `<length>` raw bytes after the 5-byte payload. They are never read as commands, even when the upload is refused. The one reply comes after the last byte:

- `F ok <id>`: stored as user preset `<id>`.
- `F err <why>`

| kind | the bytes | limits |
|---|---|---|
| 1 | **install**: a preset file's text | 1 .. 8192 bytes. It must read as `awva-preset/1`, and its engine must be on this board. It is stored as sent, byte for byte: checked, not rewritten. |
| 2 | **save the current voice**: `{"title": "...", "description": "..."}` | at most 1024 bytes. Both keys are optional; other keys are skipped. The title is at most 63 bytes, the description at most 255. |

For a save, the board writes the preset's text itself: the voice's engine and schema hash, the version (the firmware's), the title and description, the voice's heroes, and every parameter's current value. The app never writes preset text. After `F ok <id>`, `Stcj <id>` gives the file.

`<why>`:

| `<why>` | meaning |
|---|---|
| `cut off` | the bytes stopped coming for more than 100 ms. The reply comes then, and the next byte is read as a command again. |
| `store off` | the store is not in this firmware |
| `kind` | the kind is not 1 or 2 |
| `empty` | kind 1 with no bytes |
| `too long` | over 8192 bytes (kind 1) or 1024 (kind 2) |
| `not ascii <offset>` | a byte of 0x80 or above at `<offset>` (from 0), kind 1 or 2. On this console such a byte starts a binary stream message, so it can't appear in a `J` or `j` reply. Titles, descriptions and files are ASCII; JSON's `\uXXXX` escapes are the way to write other characters (the reader keeps those below 0x80 and reads the others as `?`). |
| `fields` | kind 2's bytes aren't that JSON object, or the title or description is too long |
| `voice` | kind 2: the current voice isn't running yet (a voice switch under way: send again after a block) |
| `syntax` `too_long` `no_format` `no_engine` `bad_hash` `bad_value` | kind 1's text is not a valid preset (`awva::preset::error_name`; `too_long` here means a field over its capacity) |
| `engine <id>` | the preset's engine is not on this board |
| `full` | no room in the store, even after compaction |
| `too many` | 128 user presets already, or all 32767 ids used |
| `flash` | the flash refused a write or didn't read back. The store compacts at the next write. |

Send the whole upload in one go. The board reads 256 console bytes every 2 ms, so 8 KB takes about 64 ms. Wait for the reply before sending the next command. A write that has to compact first (the store's sector is full, or this is the first write to a board) erases a 128 KB flash sector, which takes **1 to 4 s on the board**. Allow 5 s for the reply.

## `Stcx <id:2>`: delete a user preset

- `x ok <id>`
- `x err no preset <id>`
- `x err factory <id>`
- `x err store off`
- `x err flash <id>`, `x err full <id>`: a delete is itself a write.

## `StcO <id:2>`: open a preset as the sound

A **factory** id selects its voice, as `Stc` 0x80+n does. A **user** id selects its engine's first voice from a clean start, then sets the preset's values by name. A parameter the preset doesn't name keeps that voice's value.

```
O ok <id> voice <n> exact
O ok <id> voice <n> clamped <c> skipped <s> missing <m>
O clamped <name> <name> ...      (when c > 0: up to 16 names)
O skipped <name> ...             (when s > 0: up to 16 names)
```

- `exact`: the same parameter schema (`params_hash`), with every parameter present and in range.
- `clamped`: values outside this engine's range, set to the nearest end (steps rounded).
- `skipped`: names this engine doesn't have.
- `missing`: parameters the preset doesn't name.

This is how a preset from another version of the engine still loads. There is no migration. A host shows the report, and the user re-saves if they like the result.

Errors:

- `O err no preset <id>`
- `O err engine <id>`: the preset's engine is not on this board, so the app can offer the package.
- `O err busy`: the last open hasn't been taken by the synth yet. Retry after a block (1 ms).
- `O err unreadable <id>`
- `O err store off`

**After an `O`, the change counter `Stcy` goes up.** The voice and its parameters are in `StcY`'s signature, and the synth takes the open at its next block, so the next `Stcy` after that shows the change. `Stcv`, `Stcp` and `StcH` show the new voice, whose number is in the reply. A voice opened from a user preset keeps **that preset's heroes**: `StcH` shows them, and a save (`StcF` kind 2) writes them, until the next voice switch. A settings preset's sound (below) bumps the counter the same way.

`StcF` and `Stcx` don't change the sound and don't bump `Stcy`. The app made those changes itself, so it re-reads `StcJ` afterwards.

## Loaded engines

An engine loaded at run time (an engine package's, installed into a slot with `Stci`) gets every command here as a compiled-in one does, with the component doing the engine's part:

- `J` lists its factory presets from its descriptor;
- `j` answers `j err no text <id>` for its factory presets (their files are in its package);
- `O` loads a user preset through the component's `load_preset`, with the same report;
- `StcF` kind 2 saves through its `save_preset`.

The component's own `output` parameter is not part of a preset.

## Settings presets bring a sound

Each of the 8 settings presets has a field `iP<n>sound`, a preset id as `StcJ` lists it. When it is blank, the sound stays. Loading the settings preset (its settings key, or the start preset) opens that sound as `StcO` does, without a reply. The value is a number: the app writes it from `StcJ`. User ids are stable, and factory ids are stable as long as the engine order doesn't change.

## What the app does

- **List**: `StcJ`.
- **Save as**: `StcF 2 {"title": ..., "description": ...}`, then `Stcj <id>` to get the file.
- **Load**: `StcO <id>`, then show the report.
- **Share**: `Stcj <id>` gives the file for any preset, factory or user. A preset file is the unit, and a zip of files is a bank.
- **Install**: `StcF 1 <file>`.
- **Delete**: `Stcx <id>`.

Nothing needs interpreting in Dart beyond JSON for display.

## Limits

| | |
|---|---|
| a preset's text | 8192 bytes (a factory file is 0.4 to 2.4 KB) |
| user presets | 128, in about 128 KB (with 2 KB presets about 62 fit) |
| a title, a description | 63 and 255 bytes |
| a save's bytes | 1024 |
| bytes of an upload | ASCII: 0x00 .. 0x7f |
| parameters per preset | 96 (`awva::preset::MAX_PARAMS`) |
