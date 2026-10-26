// A loaded engine for the preset tests (test_presets.cpp): the modal engine as a component under
// its own id, modal2, so it is a loaded engine that no compiled-in one shadows (the board picks
// the compiled-in modal by name). Its factory presets, parameters and sound are modal's.
#include "awva/engines/modal.h"
#include "nsc/shim.h"

namespace {
struct modal2 : awva::traits::modal {
	static constexpr const char* name = "modal2";
	static constexpr const char* title = "Modal (loaded)";
};
using Modal2 = awva::Adapter<modal2>;
} // namespace

// the parameters' declared defaults: modal's (awva_defaults modal, virtual/tests/CMakeLists.txt)
#include "defaults_modal.h"
template <> inline constexpr const float* nsc::defaults_v<Modal2> = nsc::declared_defaults::modal;
template <> inline constexpr int nsc::defaults_count_v<Modal2> = nsc::defaults_count_v<awva::engines::modal>;

NSC_DEFINE_ENTRY(Modal2)
