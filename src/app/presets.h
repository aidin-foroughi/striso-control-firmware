/*
 * The sound presets on the board (presets.cpp, doc/preset_store.md): the factory presets (the
 * voice entries) and the user's, in the preset store (preset_store.hpp; on the board only with the
 * build option STRISO_PRESET_STORE). The console's commands J j F x O (console.hpp; the spec:
 * doc/presets_console.md) and a settings
 * preset's sound. All on the main thread, but presets_request_sound (any thread).
 *
 * Ids: a user preset 1..32767, a factory preset 32768 + 256 x engine + preset (synth_presets.hpp).
 */
#ifndef PRESETS_H
#define PRESETS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* reads the store (main, at start) */
void presets_init(void);

/* StcJ: "J <id> <engine> <version> <title>|<description>" per preset, factory then user, then "J end <n>"
 * ("J store off" before it when the store isn't there) */
void presets_list(void* chp);
/* Stcj: a preset's text (a factory one's as compiled in), "j <id> <bytes>", its lines, "j end"; or "j err <why>" */
void presets_print(void* chp, uint16_t id);
/* StcF: kind 1 a preset's text, kind 2 the current voice saved as a preset (the bytes:
 * {"title": ..., "description": ...}).
 * Returns the bytes the console then takes (all of them, even when refused: they are never read as
 * commands); the reply comes at the end, "F ok <id>" or "F err <why>". */
uint32_t presets_write_begin(void* chp, uint8_t kind, uint32_t len);
void presets_write_byte(uint8_t c);
void presets_write_end(void* chp, int complete);
/* Stcx: "x ok <id>" | "x err <why>" */
void presets_delete(void* chp, uint16_t id);
/* StcO: the preset as the sound: a factory one selects its voice, a user one is loaded onto its
 * engine by name: "O ok <id> voice <n> exact" or "O ok <id> voice <n> clamped <c> skipped <s>
 * missing <m>", then "O clamped <names>" and "O skipped <names>" when there are any; or
 * "O err <why>" */
void presets_open(void* chp, uint16_t id);

/* a settings preset's sound (preset_loader.hpp): loaded on the main thread's next pass */
void presets_request_sound(int id);
void presets_poll(void);

#ifdef __cplusplus
}
#endif

#endif
