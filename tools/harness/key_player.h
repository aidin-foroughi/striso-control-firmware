// A key stream (key_stream.h) as an awva SDK Player: every block, the last event of each voice up
// to it (the controls hold between messages), the instrument at rest. As the board's message path
// plays the stream, apart from synth_control's own voice allocation and sensitivities
// (virtual/tests/test_message_path.cpp shows how far apart).
#ifndef STRISO_HARNESS_KEY_PLAYER_H_
#define STRISO_HARNESS_KEY_PLAYER_H_

#include <cstdio>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "awva_sdk/performance.h"
#include "key_stream.h"

namespace striso::keys {

class Player final : public awva::sdk::Player {
public:
	Player(std::string path, std::vector<Event> ev, int sample_rate) :
	    path_(std::move(path)), ev_(std::move(ev)), sr_(sample_rate) {}
	void block(int b, awva::NoteControls* vc, awva::InstrumentControls&) override {
		const double t = static_cast<double>(b) * awva::BLOCK / sr_;
		for (; k_ < ev_.size() && ev_[k_].t <= t; k_++) {
			const Event& x = ev_[k_];
			awva::NoteControls& c = vc[x.voice];
			c.pitch = x.note;
			c.pressure = x.pres;
			c.pressure_rate = x.pres_rate;
			c.timbre = x.timbre;
			c.gate = x.pres > 0.0f;
		}
	}
	[[nodiscard]] double seconds() const override { return ev_.back().t + 2.0; }
	[[nodiscard]] std::string describe() const override {
		char tail[96];
		std::snprintf(tail, sizeof tail, ": %zu key events, %.1f s", ev_.size(), ev_.back().t);
		return "key stream " + awva::sdk::file_identity(path_.c_str()) + tail;
	}

private:
	std::string path_;
	std::vector<Event> ev_;
	int sr_;
	size_t k_ = 0;
};

// nullptr and the reason in *error if the file can't be read or has no key events
[[nodiscard]] inline std::unique_ptr<Player> player(const char* path, int voices, int sample_rate, std::string* error) {
	std::vector<Event> ev = load(path, voices);
	if (ev.empty()) {
		*error = std::string("no key events in ") + path;
		return nullptr;
	}
	return std::make_unique<Player>(path, std::move(ev), sample_rate);
}

} // namespace striso::keys

#endif
