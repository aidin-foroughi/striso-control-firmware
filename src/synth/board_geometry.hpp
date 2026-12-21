// The board's face, for a picture of it (StcG, synth_control.cpp synth_layout_print): where the keys,
// the control buttons, the led and the plate are. In micrometres, x to the right, y up, the origin
// the centre key D (coord 0 0); a key's place follows from its coordinates (tuning.h): x = column *
// coord1, y = octave * (12 coord0 + 7 coord1) / 12. The keys' grid is DCompose's
// (upstream Striso Control's tools/utils/dcompose.py get_default: 8.5 mm a column, an octave 4.5356 columns high); the rest is
// measured on doc/strisoboard-reference.svg.
#pragma once

namespace striso::geometry {

inline constexpr int kColumn = 8500;    // a column: a fifth across
inline constexpr int kOctave = 38553;   // an octave's height (4.5356 columns)
inline constexpr int kKeyRadius = 7000; // a key's round top

struct Point {
	int x, y;
};

// the plate around everything: its corners and their rounding
struct Plate {
	int x0, y0, x1, y1, radius;
};
inline constexpr Plate kPlate{-104000, -80000, 79000, 80000, 9000};

// the indicator led
inline constexpr Point kLed{-89000, 53000};

// the control buttons, by the id the key stream reports them with (striso.h IDC_PORTAMENTO,
// IDC_OCT_UP, IDC_OCT_DOWN, IDC_ALT): their shape and centre. What each one does is the firmware's
// (synth_layout_print: it follows the config's keyord and altkey, and the flip).
enum class Shape { ring,
	up,
	down,
	square };
struct Control {
	int id;
	Shape shape;
	Point at;
};
inline constexpr Control kControls[] = {
    {0, Shape::ring, {-89000, 31900}},
    {1, Shape::up, {-89000, 1000}},
    {2, Shape::down, {-89000, -14000}},
    {3, Shape::square, {-89000, -46000}},
};

[[nodiscard]] constexpr const char* shape_name(Shape s) {
	switch (s) {
	case Shape::ring: return "ring";
	case Shape::up: return "up";
	case Shape::down: return "down";
	case Shape::square: return "square";
	}
	return "-";
}

} // namespace striso::geometry
