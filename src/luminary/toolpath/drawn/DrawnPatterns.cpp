///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "DrawnPatterns.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

namespace
{

constexpr double DRAWN_CLEAR_MM = 1.5;           // the gap left between the outlines of two beads that must not touch
constexpr double DRAWN_TICK_MM = 3.;             // the length of a tick
constexpr double DRAWN_GLYPH_WIDTH = 0.6;        // the width of a digit's box, times the digit height
constexpr double DRAWN_GLYPH_GAP = 0.3;          // the gap after a glyph, times the digit height
constexpr double DRAWN_GLYPH_CLEAR_MM = 0.4;     // that gap is at least the digits' bead plus this
constexpr double DRAWN_POINT_HEIGHT = 0.25;      // the stroke of the point, times the digit height
constexpr double DRAWN_LINES_DIGIT_BEAD = 1.125; // Lines: the digits' bead, times the nozzle
constexpr double DRAWN_COUNT_SLACK = 1e-9;       // taken off a quotient before its ceiling

using Points = std::vector<DrawnPoint>;
using Strokes = std::vector<Points>;

// How much closer than their width the centres of two touching beads are, on a layer of height h
double gap(double h)
{
    return h * (1. - std::numbers::pi / 4.);
}

bool outside(double v, double lowest, double highest)
{
    return !(v >= lowest && v <= highest);
}

bool outside(int v, int lowest, int highest)
{
    return !(v >= lowest && v <= highest);
}

// The six points a digit is drawn through: the four corners of its box and the middles of its left and right sides
enum Anchor : uint8_t
{
    TL,
    TR,
    ML,
    MR,
    BL,
    BR
};

using Stroke = std::vector<Anchor>;

// The strokes of a digit, each one path through its anchors in order
const std::vector<Stroke> &digit_strokes(char digit)
{
    static const std::vector<Stroke> table[10] = {
        {Stroke{TL, TR, BR, BL, TL}},
        {Stroke{TR, BR}},
        {Stroke{TL, TR, MR, ML, BL, BR}},
        {Stroke{TL, TR, BR, BL}, Stroke{ML, MR}},
        {Stroke{TL, ML, MR}, Stroke{TR, BR}},
        {Stroke{TR, TL, ML, MR, BR, BL}},
        {Stroke{TR, TL, BL, BR, MR, ML}},
        {Stroke{TL, TR, BR}},
        {Stroke{ML, TL, TR, MR, ML, BL, BR, MR}},
        {Stroke{MR, ML, TL, TR, BR, BL}},
    };
    return table[digit - '0'];
}

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool is_glyph(char c)
{
    return c == '.' || is_digit(c);
}

DrawnPoint anchor_point(Anchor anchor, double pen, double W, double H)
{
    switch (anchor)
    {
    case TL:
        return {pen, H};
    case TR:
        return {pen + W, H};
    case ML:
        return {pen, H / 2.};
    case MR:
        return {pen + W, H / 2.};
    case BL:
        return {pen, 0.};
    case BR:
        return {pen + W, 0.};
    }
    return {pen, 0.};
}

// The number of strokes a valid text is drawn with, counted without drawing it
size_t stroke_count(const std::string &text)
{
    size_t strokes = 0;
    for (char c : text)
        strokes += c == '.' ? 1 : digit_strokes(c).size();
    return strokes;
}

// A valid text in its own frame: the pen runs along x from 0 and the digits stand H high on y = 0
struct Text
{
    Strokes strokes;
    double length = 0.; // the pen's last position minus the gap after the last glyph
};

Text lay_out(const std::string &text, double H, double q)
{
    const double W = DRAWN_GLYPH_WIDTH * H;
    const double g = std::max(DRAWN_GLYPH_GAP * H, q + DRAWN_GLYPH_CLEAR_MM);
    Text out;
    double pen = 0.;
    for (char c : text)
    {
        if (c == '.')
        {
            out.strokes.push_back({{pen, 0.}, {pen, DRAWN_POINT_HEIGHT * H}});
            pen += g;
            continue;
        }
        for (const Stroke &stroke : digit_strokes(c))
        {
            Points points;
            points.reserve(stroke.size());
            for (Anchor anchor : stroke)
                points.push_back(anchor_point(anchor, pen, W, H));
            out.strokes.push_back(std::move(points));
        }
        pen += W + g;
    }
    out.length = pen - g;
    return out;
}

bool any_text(const DrawnInput &in)
{
    return std::any_of(in.numbers.begin(), in.numbers.end(), [](const std::string &t) { return !t.empty(); });
}

DrawnPattern refusal(DrawnRefusal kind)
{
    DrawnPattern pattern;
    pattern.refused = kind;
    return pattern;
}

bool out_of_bounds(const DrawnInput &in)
{
    if (in.kind != DrawnPatternKind::Lines && in.kind != DrawnPatternKind::Corners)
        return true;
    if (outside(in.count, 1, DRAWN_MAX_CELLS))
        return true;
    if (!in.numbers.empty() && in.numbers.size() != size_t(in.count))
        return true;
    // The digit height is read only where numbers are given
    if (!in.numbers.empty() && outside(in.digit_height, 2., 10.))
        return true;
    if (outside(in.nozzle, 0.1, 2.) || outside(in.first_layer_height, 0.01, 2.) || outside(in.layer_height, 0.01, 2.) ||
        outside(in.width, 0.1, 5.) || outside(in.layers, DRAWN_MIN_LAYERS, 20))
        return true;
    if (in.kind == DrawnPatternKind::Lines)
        return outside(in.line_spacing, 1., 20.) || outside(in.slow_length, 5., 100.) ||
               outside(in.fast_length, 5., 200.);
    return outside(in.first_layer_width, 0.1, 5.) || outside(in.walls, 1, 10) || outside(in.side_length, 5., 100.) ||
           outside(in.corner_angle, 30., 150.) || outside(in.group_gap, 0., 20.);
}

bool bad_number(const DrawnInput &in)
{
    for (const std::string &text : in.numbers)
        if (text.size() > DRAWN_MAX_GLYPHS || !std::all_of(text.begin(), text.end(), is_glyph))
            return true;
    return false;
}

bool too_narrow(const DrawnInput &in, bool text)
{
    const double h0_gap = gap(in.first_layer_height);
    // The width prints on the first layer and on the layers above it; the digits only on the first layer
    if (in.width - h0_gap < DRAWN_MIN_SPACING_MM || in.width - gap(in.layer_height) < DRAWN_MIN_SPACING_MM)
        return true;
    if (in.kind == DrawnPatternKind::Lines)
        return text && DRAWN_LINES_DIGIT_BEAD * in.nozzle - h0_gap < DRAWN_MIN_SPACING_MM;
    return in.first_layer_width - h0_gap < DRAWN_MIN_SPACING_MM;
}

bool too_many_paths(const DrawnInput &in)
{
    size_t strokes = 0;
    for (const std::string &text : in.numbers)
        strokes += stroke_count(text);
    // A line's three parts print on every layer
    const size_t cells = size_t(in.count), layers = size_t(in.layers);
    const size_t paths = in.kind == DrawnPatternKind::Lines ? 5 + 3 * cells * layers + strokes
                                                            : 2 + cells * layers + strokes;
    return paths > size_t(DRAWN_MAX_PATHS);
}

struct Box
{
    DrawnPoint lowest{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    DrawnPoint highest{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};

    void add(const DrawnPoint &p, double grow)
    {
        lowest.x = std::min(lowest.x, p.x - grow);
        lowest.y = std::min(lowest.y, p.y - grow);
        highest.x = std::max(highest.x, p.x + grow);
        highest.y = std::max(highest.y, p.y + grow);
    }
};

Box stroke_box(const Strokes &strokes)
{
    Box box;
    for (const Points &stroke : strokes)
        for (const DrawnPoint &p : stroke)
            box.add(p, 0.);
    return box;
}

// Two numbers are too close when the gaps between their stroke boxes along X and along Y are both below the digits'
// bead width q plus DRAWN_MIN_SPACING_MM
bool numbers_meet(const std::vector<Strokes> &numbers, double q)
{
    std::vector<Box> boxes;
    for (const Strokes &strokes : numbers)
        if (!strokes.empty())
            boxes.push_back(stroke_box(strokes));
    const double floor = q + DRAWN_MIN_SPACING_MM;
    for (size_t i = 0; i < boxes.size(); ++i)
        for (size_t j = i + 1; j < boxes.size(); ++j)
        {
            const double gap_x = std::max(boxes[i].lowest.x, boxes[j].lowest.x) -
                                 std::min(boxes[i].highest.x, boxes[j].highest.x);
            const double gap_y = std::max(boxes[i].lowest.y, boxes[j].lowest.y) -
                                 std::min(boxes[i].highest.y, boxes[j].highest.y);
            if (gap_x < floor && gap_y < floor)
                return true;
        }
    return false;
}

void add_path(DrawnPattern &pattern, int layer, int cell, DrawnRole role, double width, bool continues, Points points)
{
    DrawnPath path;
    path.layer = layer;
    path.cell = cell;
    path.role = role;
    path.width = width;
    path.continues = continues;
    path.points = std::move(points);
    pattern.paths.push_back(std::move(path));
}

void add_strokes(DrawnPattern &pattern, int layer, int cell, double width, const Strokes &strokes)
{
    for (const Points &stroke : strokes)
        add_path(pattern, layer, cell, DrawnRole::Perimeter, width, false, stroke);
}

// Moves the pattern so that the centre of the box of its beads is the origin
void centre(DrawnPattern &pattern)
{
    Box box;
    for (const DrawnPath &path : pattern.paths)
        for (const DrawnPoint &p : path.points)
            box.add(p, path.width / 2.);
    const DrawnPoint c{(box.lowest.x + box.highest.x) / 2., (box.lowest.y + box.highest.y) / 2.};
    Box moved;
    for (DrawnPath &path : pattern.paths)
        for (DrawnPoint &p : path.points)
        {
            p.x -= c.x;
            p.y -= c.y;
            moved.add(p, path.width / 2.);
        }
    pattern.lowest = moved.lowest;
    pattern.highest = moved.highest;
}

// Draws a first layer of a prime line with two ticks in front and two behind, then per value its number and its line.
// Every layer above has the lines alone, each slow, fast, slow, in its value's cell.
DrawnPattern draw_lines(const DrawnInput &in, bool text)
{
    const int N = in.count;
    const double w = in.width, s = in.line_spacing, a = in.slow_length, f = in.fast_length;
    const double H = in.digit_height;
    const double q = DRAWN_LINES_DIGIT_BEAD * in.nozzle; // the digits lie on the bare bed

    if (s - w < DRAWN_MIN_SPACING_MM)
        return refusal(DrawnRefusal::Layout);
    if (text && H / 2. - q < DRAWN_MIN_SPACING_MM)
        return refusal(DrawnRefusal::Layout);

    const double L = 2. * a + f;
    const double y_last = (N - 1) * s;
    const double y_p = -(s + DRAWN_TICK_MM + w);
    const double x0 = L + w / 2. + q / 2. + DRAWN_CLEAR_MM;

    std::vector<Strokes> numbers(static_cast<size_t>(N));
    if (text)
        for (int k = 0; k < N; ++k)
        {
            const std::string &t = in.numbers[size_t(k)];
            if (t.empty())
                continue;
            const double y0 = k * s - H / 2.;
            for (Points &stroke : lay_out(t, H, q).strokes)
            {
                for (DrawnPoint &p : stroke)
                    p = {x0 + p.x, y0 + p.y};
                numbers[size_t(k)].push_back(std::move(stroke));
            }
        }
    if (numbers_meet(numbers, q))
        return refusal(DrawnRefusal::Layout);

    DrawnPattern pattern;
    pattern.nozzle = in.nozzle;
    pattern.heights.assign(size_t(in.layers), in.layer_height);
    pattern.heights[0] = in.first_layer_height;
    const DrawnRole slow = DrawnRole::Perimeter, fast = DrawnRole::ExternalPerimeter;
    // The front ticks start where their beads touch the prime line's bead, and the end of each tick nearest the lines
    // is one line spacing from the nearest line
    add_path(pattern, 0, -1, slow, w, false, {{0., y_p}, {L, y_p}});
    add_path(pattern, 0, -1, slow, w, false, {{a + f, y_p + w}, {a + f, -s}});
    add_path(pattern, 0, -1, slow, w, false, {{a + f, y_last + s}, {a + f, y_last + s + DRAWN_TICK_MM}});
    add_path(pattern, 0, -1, slow, w, false, {{a, y_last + s}, {a, y_last + s + DRAWN_TICK_MM}});
    add_path(pattern, 0, -1, slow, w, false, {{a, y_p + w}, {a, -s}});
    // On the first layer every path is slow and outside the cells, and a number prints before its line
    for (int k = 0; k < N; ++k)
    {
        add_strokes(pattern, 0, -1, q, numbers[size_t(k)]);
        const double y = k * s;
        add_path(pattern, 0, -1, slow, w, false, {{0., y}, {a, y}});
        add_path(pattern, 0, -1, slow, w, true, {{a, y}, {a + f, y}});
        add_path(pattern, 0, -1, slow, w, true, {{a + f, y}, {L, y}});
    }
    for (int layer = 1; layer < in.layers; ++layer)
        for (int k = 0; k < N; ++k)
        {
            const double y = k * s;
            add_path(pattern, layer, k, slow, w, false, {{0., y}, {a, y}});
            add_path(pattern, layer, k, fast, w, true, {{a, y}, {a + f, y}});
            add_path(pattern, layer, k, slow, w, true, {{a + f, y}, {L, y}});
        }
    centre(pattern);
    return pattern;
}

// A row of groups of nested corners pointing left, on a base of a rail in front and a strip behind
DrawnPattern draw_corners(const DrawnInput &in, bool text)
{
    const int N = in.count, walls = in.walls, layers = in.layers;
    const double w = in.width, w1 = in.first_layer_width, h0 = in.first_layer_height, h = in.layer_height;
    const double S = in.side_length, G = in.group_gap, H = in.digit_height;
    const double q = w; // the digits lie on the strip in the walls' bead

    if (G < DRAWN_MIN_SPACING_MM)
        return refusal(DrawnRefusal::Layout);
    if (text && H / 2. - q < DRAWN_MIN_SPACING_MM)
        return refusal(DrawnRefusal::Layout);

    const double half = in.corner_angle * std::numbers::pi / 360.;
    const double sn = std::sin(half), cs = std::cos(half);
    const double u = S * cs, v = S * sn;
    const double d = w - gap(h);
    const double p = d / sn;
    const double P = ((walls - 1) * d + w + G) / sn;
    const double y0 = v + w + DRAWN_CLEAR_MM;

    // Each number turned a quarter to the left, behind its own group
    std::vector<Strokes> numbers(static_cast<size_t>(N));
    double longest = 0.;
    if (text)
        for (int i = 0; i < N; ++i)
        {
            const std::string &t = in.numbers[size_t(i)];
            if (t.empty())
                continue;
            const double x0 = i * P + u + (walls - 1) * p / 2. + H / 2.;
            Text laid = lay_out(t, H, q);
            longest = std::max(longest, laid.length);
            for (Points &stroke : laid.strokes)
            {
                for (DrawnPoint &pt : stroke)
                    pt = {x0 - pt.y, y0 + pt.x};
                numbers[size_t(i)].push_back(std::move(stroke));
            }
        }
    if (numbers_meet(numbers, q))
        return refusal(DrawnRefusal::Layout);

    // The base bonds to the ends of every wall and reaches past every wall and every number
    const double bond = (w + w1) / 2. - gap(h0);
    const double s1 = w1 - gap(h0);
    double least = u, greatest = (N - 1) * P + (walls - 1) * p + u;
    for (const Strokes &strokes : numbers)
        for (const Points &stroke : strokes)
            for (const DrawnPoint &pt : stroke)
            {
                least = std::min(least, pt.x);
                greatest = std::max(greatest, pt.x);
            }
    const double X0 = least - (w / 2. + DRAWN_CLEAR_MM);
    const double X1 = greatest + (w / 2. + DRAWN_CLEAR_MM);
    int n = 1;
    if (text)
    {
        const double need = (y0 + longest + w / 2. + DRAWN_CLEAR_MM) - (v + bond + w1 / 2.);
        n = 1 + int(std::max(0., std::ceil(need / s1 - DRAWN_COUNT_SLACK)));
    }
    Points strip;
    strip.reserve(2 * size_t(n));
    for (int k = n - 1; k >= 0; --k)
    {
        const double y = v + bond + k * s1;
        if (k % 2 == 0)
        {
            strip.push_back({X0, y});
            strip.push_back({X1, y});
        }
        else
        {
            strip.push_back({X1, y});
            strip.push_back({X0, y});
        }
    }

    // Wall j runs front, tip, back where walls - 1 - j is even, so the last wall ends at the back
    std::vector<Points> groups(static_cast<size_t>(N));
    for (int i = 0; i < N; ++i)
    {
        Points &group = groups[size_t(i)];
        group.reserve(3 * size_t(walls));
        for (int j = 0; j < walls; ++j)
        {
            const double x = i * P + j * p;
            const DrawnPoint tip{x, 0.}, front{x + u, -v}, back{x + u, v};
            if ((walls - 1 - j) % 2 == 0)
                group.insert(group.end(), {front, tip, back});
            else
                group.insert(group.end(), {back, tip, front});
        }
    }

    DrawnPattern pattern;
    pattern.nozzle = in.nozzle;
    pattern.heights.assign(size_t(layers), h);
    pattern.heights[0] = h0;
    const DrawnRole wall = DrawnRole::ExternalPerimeter;
    add_path(pattern, 0, -1, DrawnRole::Perimeter, w1, false, std::move(strip));
    add_path(pattern, 0, -1, DrawnRole::Perimeter, w1, false, {{X1, -(v + bond)}, {X0, -(v + bond)}});
    // The first layer's groups print outside the cells
    for (int i = 0; i < N; ++i)
        add_path(pattern, 0, -1, wall, w, false, groups[size_t(i)]);
    for (int layer = 1; layer < layers; ++layer)
        for (int i = 0; i < N; ++i)
        {
            // A number prints before its group, so no other command falls between them
            if (layer == 1)
                add_strokes(pattern, 1, i, w, numbers[size_t(i)]);
            add_path(pattern, layer, i, wall, w, false, groups[size_t(i)]);
        }
    centre(pattern);
    return pattern;
}

} // namespace

DrawnPattern drawn_pattern(const DrawnInput &input)
{
    if (out_of_bounds(input))
        return refusal(DrawnRefusal::Bounds);
    if (bad_number(input))
        return refusal(DrawnRefusal::Number);
    const bool text = any_text(input);
    if (too_narrow(input, text))
        return refusal(DrawnRefusal::Spacing);
    if (too_many_paths(input))
        return refusal(DrawnRefusal::Size);
    return input.kind == DrawnPatternKind::Lines ? draw_lines(input, text) : draw_corners(input, text);
}

bool drawn_first_layer_outside_cells(const DrawnPattern &pattern)
{
    // A path of layer 0 has cell -1 and a path above it has a cell from 0 up, so a cell below -1 fails on any layer.
    // A path on a negative layer belongs to a broken pattern and fails as well.
    return std::all_of(pattern.paths.begin(), pattern.paths.end(), [](const DrawnPath &path)
                       { return path.layer >= 0 && (path.layer == 0 ? path.cell == -1 : path.cell >= 0); });
}

DrawnPattern drawn_turned(const DrawnPattern &pattern, double degrees)
{
    // A whole number of quarter turns moves each coordinate by a swap and a change of sign alone, so it is exact; any
    // other angle turns by its cosine and sine
    const double within = std::fmod(degrees, 360.);
    const bool quarter = std::fmod(within, 90.) == 0.;
    const int quarters = quarter ? (int(within / 90.) % 4 + 4) % 4 : -1;
    const double radians = within * std::numbers::pi / 180.;
    const double c = quarter ? 0. : std::cos(radians);
    const double s = quarter ? 0. : std::sin(radians);
    const auto turn = [quarters, c, s](const DrawnPoint &p) -> DrawnPoint
    {
        switch (quarters)
        {
        case 0:
            return p;
        case 1:
            return {-p.y, p.x};
        case 2:
            return {-p.x, -p.y};
        case 3:
            return {p.y, -p.x};
        default:
            return {c * p.x - s * p.y, s * p.x + c * p.y};
        }
    };

    DrawnPattern turned = pattern;
    if (quarters == 0)
        return turned;
    for (DrawnPath &path : turned.paths)
        for (DrawnPoint &point : path.points)
            point = turn(point);
    // The box of the pattern's own box turned: the box of its four corners
    const DrawnPoint corners[] = {turn(pattern.lowest), turn({pattern.highest.x, pattern.lowest.y}),
                                  turn(pattern.highest), turn({pattern.lowest.x, pattern.highest.y})};
    turned.lowest = corners[0];
    turned.highest = corners[0];
    for (const DrawnPoint &corner : corners)
    {
        turned.lowest = {std::min(turned.lowest.x, corner.x), std::min(turned.lowest.y, corner.y)};
        turned.highest = {std::max(turned.highest.x, corner.x), std::max(turned.highest.y, corner.y)};
    }
    return turned;
}

} // namespace Luminary
