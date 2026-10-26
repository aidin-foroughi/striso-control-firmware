// A loaded engine for the preset tests (test_presets.cpp): the modal engine as a component under
// its own id, modal2, so it is a loaded engine that no compiled-in one shadows (the board picks
// the compiled-in modal by name). Its factory presets, parameters and sound are modal's.
#include "awva/engines/modal.h"
#include "nsc/shim.h"
#include "defaults_modal.h" // (generated: modal's declared defaults)

namespace {
struct modal2 : awva::traits::modal {
	static constexpr const char* name = "modal2";
	static constexpr const char* title = "Modal (loaded)";
};
using Modal2 = awva::Adapter<modal2>;
} // namespace

// its parameters' declared defaults: modal's
namespace nsc {
template <> inline constexpr const float* defaults_v<Modal2> = defaults_v<awva::engines::modal>;
template <> inline constexpr int defaults_count_v<Modal2> = defaults_count_v<awva::engines::modal>;
} // namespace nsc

NSC_DEFINE_ENTRY(Modal2)
