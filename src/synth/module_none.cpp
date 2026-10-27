// The board's engine modules until its slot store over bank 2 is in (step M4 of
// research/board_engine_modules.md): no slots, nothing loaded (module_loader.hpp).
#include "module_loader.hpp"

namespace modules {

namespace {
const Outcome none{};
} // namespace

int load_all() { return 0; }
int outcome_count() { return 0; }
const Outcome& outcome(int /*i*/) { return none; }
void unload_all() {}
const char* factory_text(int /*slot*/, int /*preset*/) { return nullptr; }

} // namespace modules
