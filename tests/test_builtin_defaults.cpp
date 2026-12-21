// The engine built into the firmware, strisy, as the board builds it (its component through
// nsc/shim.h, synth_strisy.cpp): init() leaves every parameter at its declared default (its
// table's def, which the descriptor states and load_values gives a value not given). The board's
// presets resolve against those defaults (awva/preset.h), so a def that drifts from what init()
// leaves would change a preset's sound with nothing else to catch it.
#include <cstdint>
#include <cstring>

#include "doctest/doctest.h"
#include "nsc/load.h"
#include "nsc/shim.h"
#include "striso_dsp/engines/strisy.h"

TEST_CASE("strisy: init() leaves every parameter at its declared default") {
	const nsc_component* c = ::nsc::Shim<awva::engines::strisy>::get();
	const nsc_desc& d = *c->desc;
	REQUIRE(d.num_params == awva::engines::strisy::info.num_params + 1); // (and the shim's "output")
	nsc_instance in{};
	REQUIRE(nsc_instance_new(c, &in) == 0);
	const nsc_config cfg = {48000, 0, 10};
	REQUIRE(c->init(in.state, in.stream, in.bulk, &cfg) == 0);
	for (int i = 0; i < d.num_params; i++) {
		const float v = c->param(in.state, i);
		CAPTURE(d.params[i].name);
		CHECK(std::memcmp(&v, &d.params[i].def, sizeof v) == 0);
		if (i < awva::engines::strisy::info.num_params) {
			const float def = awva::engines::strisy::param_desc(i)->def;
			CHECK(std::memcmp(&d.params[i].def, &def, sizeof def) == 0);
		}
	}
	nsc_instance_free(&in);
}
