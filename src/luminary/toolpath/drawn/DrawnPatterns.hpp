///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace Luminary
{

// The wall role a drawn path prints as: its speed, its acceleration and its name in the preview are
// that role's.
enum class DrawnRole : uint8_t
{
    Perimeter,
    ExternalPerimeter
};

enum class DrawnPatternKind : uint8_t
{
    Lines,  // one line per value, each slow, fast, slow above the first layer
    Corners // one group of nested corners per value
};

struct DrawnPoint
{
    double x = 0., y = 0.; // mm
    bool operator==(const DrawnPoint &) const = default;
};

// One open polyline of one bead. Every path of the first layer is outside the cells, and every path above it has a
// cell, so the first layer prints as an ordinary first layer.
struct DrawnPath
{
    int layer = 0; // counted from 0
    int cell = -1; // the value it prints with, counted from 0, or -1 when it is outside the cells
    DrawnRole role = DrawnRole::Perimeter;
    double width = 0.;      // mm
    bool continues = false; // starts where the path before it ends, carries its cell and prints with it as one line
    std::vector<DrawnPoint> points; // two or more
    bool operator==(const DrawnPath &) const = default;
};

// Every number a pattern is made from. A field that the pattern's kind does not use is not checked.
struct DrawnInput
{
    DrawnPatternKind kind = DrawnPatternKind::Lines;
    int count = 0;                    // cells
    std::vector<std::string> numbers; // empty: no numbers are drawn; otherwise one text per cell, and an empty text
                                      // draws no number
    double digit_height = 0.;         // mm
    double nozzle = 0.;               // mm
    double first_layer_height = 0.;   // mm
    double layer_height = 0.;         // mm, of every layer above the first
    double width = 0.;                // mm. Lines: every bead but the digits. Corners: the walls and the digits
    double first_layer_width = 0.;    // mm. Corners: the rail and the strip
    double line_spacing = 0.;         // mm. Lines
    double slow_length = 0.;          // mm. Lines
    double fast_length = 0.;          // mm. Lines
    int layers = 0;                   // the first layer included, DRAWN_MIN_LAYERS or more
    int walls = 0;                    // Corners
    double side_length = 0.;          // mm. Corners
    double corner_angle = 0.;         // degrees. Corners
    double group_gap = 0.;            // mm. Corners
    bool operator==(const DrawnInput &) const = default;
};

enum class DrawnRefusal : uint8_t
{
    None,
    Bounds,  // a number outside the bounds of the input
    Spacing, // a bead too narrow for its layer: two beads would lie closer than DRAWN_MIN_SPACING_MM
    Number,  // a text longer than DRAWN_MAX_GLYPHS, or with a character that is neither a digit nor a point
    Size,    // more than DRAWN_MAX_PATHS paths
    Layout   // every number is within its bounds, but a bead would lie on nothing or on top of another bead
};

struct DrawnPattern
{
    std::vector<DrawnPath> paths;              // in print order, layer by layer
    std::vector<double> heights;               // per layer, mm: the first layer's height, then the layer height
    double nozzle = 0.;                        // mm
    DrawnPoint lowest, highest;                // the box of every bead's outline; its centre is the origin
    DrawnRefusal refused = DrawnRefusal::None; // when set, there are no paths and no heights
};

// A drawn test has at least three layers: a first layer that is not part of the test, the layer after it, where the
// temperature and the fan change, and at least one layer to read.
inline constexpr int DRAWN_MIN_LAYERS = 3;
inline constexpr int DRAWN_MAX_CELLS = 60;
inline constexpr int DRAWN_MAX_PATHS = 20000;
inline constexpr size_t DRAWN_MAX_GLYPHS = 6;
inline constexpr double DRAWN_MIN_SPACING_MM = 0.05;

// Draws the pattern of an input, with the centre of its box at the origin. It always returns: an input it cannot draw
// gets a refusal and no paths, and nothing loops forever. It checks in this order: Bounds, Number, Spacing, Size,
// Layout.
DrawnPattern drawn_pattern(const DrawnInput &input);

// Returns true when every path of layer 0 is outside the cells and no path above layer 0 is. A pattern with no path
// returns true. Only -1 is outside the cells, so any other negative cell makes it false. A path on a negative layer
// makes it false too.
bool drawn_first_layer_outside_cells(const DrawnPattern &pattern);

// A pattern turned by degrees about its origin, counterclockwise seen from above: every point of every path, and
// lowest and highest as the box of the pattern's own box turned. A multiple of 90 degrees is turned exactly.
DrawnPattern drawn_turned(const DrawnPattern &pattern, double degrees);

} // namespace Luminary
