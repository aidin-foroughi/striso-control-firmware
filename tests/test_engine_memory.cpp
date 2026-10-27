// The engines' memory regions: an engine started over memory another engine used starts from the
// same state as at power on.
// - init_writes_memory (engine.h): for each engine that declares it, init() over arbitrary data
//   gives the same region bytes and the same output as over zeros (a host may skip zeroing).
// (The board zeroes the regions on a switch, as the component ABI asks, and plays every engine
// through its component: its switches are virtual.switch.*, through the firmware's own code.)
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

#include "doctest/doctest.h"
#include "awva/engines/accordion.h"
#include "awva/engines/bowed.h"
#include "awva/engines/brass.h"
#include "awva/engines/ep.h"
#include "awva/engines/modal.h"
#include "awva/engines/reed.h"
#include "striso_dsp/engines/strisy.h"
#include "awva/engines/trumpet.h"
#include "awva/engines/va.h"
#include "awva/engines/wind.h"

namespace dsp = awva;
namespace E = dsp::engines;

namespace {

constexpr int NV = 10, SR = 48000, BLOCKS = 300;

// a held chord with a strike, every voice, then the same controls every block
struct Performance {
	dsp::NoteControls vc[NV];
	dsp::InstrumentControls g = dsp::instrument_at_rest;
	Performance() {
		for (int v = 0; v < NV; v++) {
			vc[v] = dsp::note_at_rest;
			vc[v].pitch = 45.0f + 2.0f * static_cast<float>(v);
			vc[v].pressure = 0.5f + 0.03f * static_cast<float>(v);
			vc[v].pressure_rate = 0.8f;
		}
	}
	template <class F> std::vector<float> render(F&& process) {
		std::vector<float> out(BLOCKS * dsp::BLOCK);
		for (int b = 0; b < BLOCKS; b++) {
			for (int v = 0; v < NV; v++) vc[v].gate = vc[v].pressure > 0.0f;
			float* const outs[1] = {out.data() + b * dsp::BLOCK};
			process(vc, g, outs);
		}
		return out;
	}
};

bool same_bits(const std::vector<float>& a, const std::vector<float>& b) {
	return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// init over zeros and over each pattern: the regions' bytes after init, and the renders
template <class A> void check_init_writes_memory() {
	using F = typename A::StreamMemory;
	using L = typename A::BulkMemory;
	const auto f0 = std::make_unique<F>(); // value-initialised: zeros
	const auto l0 = std::make_unique<L>();
	const auto e0 = std::make_unique<A>();
	e0->init(*f0, *l0, SR, NV);
	// the regions as init over zeros leaves them (the render below plays e0 on)
	std::vector<unsigned char> fz(sizeof(F)), lz(sizeof(L));
	std::memcpy(fz.data(), f0.get(), sizeof(F));
	std::memcpy(lz.data(), l0.get(), sizeof(L));
	for (const unsigned char pattern : {0xa5u, 0xffu, 0x01u}) { // junk, NaN floats, denormals
		CAPTURE(static_cast<int>(pattern));
		const auto f1 = std::make_unique<F>();
		const auto l1 = std::make_unique<L>();
		std::memset(f1.get(), pattern, sizeof(F));
		std::memset(l1.get(), pattern, sizeof(L));
		const auto e1 = std::make_unique<A>();
		e1->init(*f1, *l1, SR, NV);
		const auto report = [](const char* what, const void* x, const void* y, size_t n) {
			const auto* p = static_cast<const unsigned char*>(x);
			const auto* q = static_cast<const unsigned char*>(y);
			size_t first = n, last = 0, count = 0;
			for (size_t i = 0; i < n; i++)
				if (p[i] != q[i]) {
					first = first < i ? first : i;
					last = i;
					count++;
				}
			if (count) MESSAGE(what << ": " << count << " of " << n << " bytes differ, " << first << ".." << last);
			return count == 0;
		};
		if (!std::is_empty_v<F>) CHECK(report("fast", fz.data(), f1.get(), sizeof(F)));
		if (!std::is_empty_v<L>) CHECK(report("large", lz.data(), l1.get(), sizeof(L)));
		if (pattern == 0xa5u) {
			const auto a = Performance().render([&](auto* vc, auto& g, auto* outs) { e0->process(vc, g, outs); });
			const auto b = Performance().render([&](auto* vc, auto& g, auto* outs) { e1->process(vc, g, outs); });
			CHECK(same_bits(a, b));
		}
	}
}

} // namespace

TEST_CASE("engine memory: the engines with regions say their init writes them all, and it does (init_writes_memory)") {
	SUBCASE("bowed") {
		static_assert(dsp::init_writes_memory<E::bowed>);
		check_init_writes_memory<E::bowed>();
	}
	SUBCASE("brass") {
		static_assert(dsp::init_writes_memory<E::brass>);
		check_init_writes_memory<E::brass>();
	}
	SUBCASE("wind") {
		static_assert(dsp::init_writes_memory<E::wind>);
		check_init_writes_memory<E::wind>();
	}
	SUBCASE("reed") {
		static_assert(dsp::init_writes_memory<E::reed>);
		check_init_writes_memory<E::reed>();
	}
	SUBCASE("trumpet") {
		static_assert(dsp::init_writes_memory<E::trumpet>);
		check_init_writes_memory<E::trumpet>();
	}
}

// an engine without regions doesn't claim it
static_assert(!dsp::init_writes_memory<E::va>);
