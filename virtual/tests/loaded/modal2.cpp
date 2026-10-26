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

// the parameters after init(), from an engine of its own (modal has no memory regions)
template <> float nsc::defaults<Modal2>(int i) {
	static Modal2 e;
	static const bool done = [] {
		Modal2::FastMemory fast{};
		Modal2::LargeMemory large{};
		e.init(fast, large, 48000, 1);
		return true;
	}();
	(void)done;
	const float* p = e.param(i);
	return p ? *p : 0.0f;
}

NSC_DEFINE_ENTRY(Modal2)
