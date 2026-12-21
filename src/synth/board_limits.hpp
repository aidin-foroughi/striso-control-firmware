// The board's limits for an engine (module_host.hpp says what each is and checks them): this file,
// with no preprocessor branch, is what awva's packager reads (awva-package module --limits, from
// tools/target_render/modules.cmake: each name's "= A [* B]"), and module_host.hpp takes them from
// here. Virtual's own arenas are module_host.hpp's, never this file's.
#pragma once

#include <cstdint>

namespace modules::board {

constexpr uint32_t kStateArena = 24 * 1024;
constexpr uint32_t kFastArena = 100 * 1024;
constexpr uint32_t kLargeArena = 160 * 1024;
constexpr uint32_t kStackSpare = 3072;
constexpr uint32_t kSlotImage = 43360;

} // namespace modules::board
