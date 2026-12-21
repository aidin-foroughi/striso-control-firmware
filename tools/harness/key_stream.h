// The key scanner's stream as a file, and the per-voice controls a host makes of it: the firmware's
// own key streams (tools/harness/keys/*.csv, scripted: make_keys.py) and any stream
// striso record-keys writes. Header only, HAL free; the host renderers' --rec, the controls file
// for awva_render (keys_ctl.cpp) and the tests read it.
//
// A row: t,src,id,pres,velo,x,y. t in seconds; src 0 is a key (other sources are the board's other
// messages); id the button, 0 .. 67 in the key scanner's order (src/synth/tuning.h); pres, velo
// (the pressure's rate), x and y the raw 14-bit values (+-8191). A header line or any line that
// isn't seven numbers is skipped.
//
// The controls (events): note = 62 + 12 * coord0 + 7 * coord1 + 0.5 * x^3 (the 12-TET layout of
// tuning.h around the centre D, x bending as synth_control's default bend); the voices allocated as
// a host would (the same key keeps its voice, else a free voice, else the one released earliest);
// a velocity clipped at +-8191 rebuilt from the pressure slope (the stream's own unclipped
// velocities fit velo = k * slope); a released key's rate never above 0; a key's press a new note
// on its voice (Event::start).
#ifndef STRISO_HARNESS_KEY_STREAM_H_
#define STRISO_HARNESS_KEY_STREAM_H_

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "../../src/synth/tuning.h" // (the layout: the firmware's own, by path)

namespace striso::keys {

struct Row {
	double t;
	int src, id, pres, velo, x, y;
};

// every row of a stream file, stably sorted by time (empty if it can't be read)
[[nodiscard]] inline std::vector<Row> read_rows(const char* path) {
	std::vector<Row> rows;
	FILE* f = std::fopen(path, "r");
	if (!f) return rows;
	char line[256];
	while (std::fgets(line, sizeof line, f)) {
		Row r{};
		if (std::sscanf(line, "%lf,%d,%d,%d,%d,%d,%d", &r.t, &r.src, &r.id, &r.pres, &r.velo, &r.x, &r.y) == 7) rows.push_back(r);
	}
	std::fclose(f);
	std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.t < b.t; });
	return rows;
}

// a voice's controls from time t (seconds from the first key row) until its next event; start: a
// key pressed takes the voice with it (a new note: the voice's starts, nsc_voice.starts, goes up)
struct Event {
	double t;
	int voice;
	float note, pres, pres_rate, bend, timbre;
	bool start;
};

[[nodiscard]] inline std::vector<Event> events(const std::vector<Row>& all, int nvoices) {
	struct Key {
		double t;
		int id;
		double pres, velo, x, y;
	};
	std::vector<Key> rows;
	for (const Row& r : all)
		if (r.src == 0 && r.id >= 0 && r.id < tuning::BUTTON_COUNT) rows.push_back({r.t, r.id, (double)r.pres, (double)r.velo, (double)r.x, (double)r.y});
	if (rows.empty()) return {};
	// the pressure slope per key; fit velo = k * slope on unclipped rising samples
	std::vector<double> slope(rows.size());
	std::map<int, size_t> last;
	for (size_t j = 0; j < rows.size(); j++) {
		auto it = last.find(rows[j].id);
		const double dp = it == last.end() ? rows[j].pres : rows[j].pres - rows[it->second].pres;
		const double dt = it == last.end() ? 0.002 : std::max(rows[j].t - rows[it->second].t, 0.0);
		slope[j] = dp / std::max(dt, 0.001);
		last[rows[j].id] = j;
	}
	double num = 0, den = 0;
	for (size_t j = 0; j < rows.size(); j++)
		if (std::fabs(rows[j].velo) < 8000 && std::fabs(slope[j]) > 1e4 && rows[j].pres > 0) {
			num += rows[j].velo * slope[j];
			den += slope[j] * slope[j];
		}
	const double k = num / std::max(den, 1e-9);
	std::vector<int> voices(static_cast<size_t>(nvoices), -1);
	std::vector<double> rel_time(static_cast<size_t>(nvoices), -1e9);
	std::map<int, int> held; // key -> voice while held
	std::vector<Event> out;
	const double t0 = rows[0].t;
	for (size_t j = 0; j < rows.size(); j++) {
		const Key& r = rows[j];
		double velo = r.velo;
		if (std::fabs(velo) >= 8191) velo = (velo > 0 ? 1 : -1) * std::max(std::fabs(velo), std::fabs(k * slope[j]));
		// (a released key's rate is never positive: a sensor's leftover strike doesn't reach the engine)
		const double p = r.pres / 8191.0, vp = p > 0 ? velo / 8191.0 : std::min(velo / 8191.0, 0.0), bx = r.x / 8191.0;
		const double by = std::max(-1.0, std::min(1.0, r.y / 8191.0));
		const double note = 62 + 12 * tuning::coord0[r.id] + 7 * tuning::coord1[r.id] + 0.5 * bx * bx * bx;
		const bool start = p > 0 && !held.count(r.id);
		if (start) {
			int v = -1;
			for (int n = 0; n < nvoices && v < 0; n++)
				if (voices[n] == r.id) v = n;
			for (int n = 0; n < nvoices && v < 0; n++)
				if (voices[n] == -1) v = n;
			if (v < 0) {
				double best = 1e300;
				for (int n = 0; n < nvoices; n++)
					if (!held.count(voices[n]) && rel_time[n] < best) {
						best = rel_time[n];
						v = n;
					}
				if (v < 0) v = 0;
				held.erase(voices[v]);
			}
			voices[v] = r.id;
			held[r.id] = v;
		}
		auto it = held.find(r.id);
		if (it != held.end()) {
			const int v = it->second;
			out.push_back({r.t - t0, v, (float)note, (float)p, (float)vp, (float)bx, (float)by, start});
			if (p <= 0) {
				held.erase(it);
				rel_time[v] = r.t;
			}
		}
	}
	return out;
}

[[nodiscard]] inline std::vector<Event> load(const char* path, int nvoices) { return events(read_rows(path), nvoices); }

// the stream files (*.csv) of a directory, sorted
[[nodiscard]] inline std::vector<std::string> stream_files(const std::string& dir) {
	std::vector<std::string> files;
	std::error_code ec;
	for (const auto& f : std::filesystem::directory_iterator(dir, ec))
		if (f.path().extension() == ".csv") files.push_back(f.path().string());
	std::sort(files.begin(), files.end());
	return files;
}

} // namespace striso::keys

#endif
