///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

#include "SeamPerimeters.hpp"
#include "SeamChoice.hpp"
#include "luminary/geometry/primitives/Point.hpp"
#include "SeamShells.hpp"

namespace Luminary::ModelInfo
{
struct Visibility;
}

namespace Luminary::Seams::Aligned
{

using SeamChoiceVisibility = std::function<double(const SeamChoice &, const Perimeters::Perimeter &)>;

namespace Impl
{
struct SeamOptions
{
    std::size_t closest;
    std::size_t adjacent;
    bool adjacent_forward;
    std::optional<std::size_t> snapped;
    Vec2d on_edge;
};

SeamChoice pick_seam_option(const Perimeters::Perimeter &perimeter, const SeamOptions &options);

std::optional<std::size_t> snap_to_angle(const Vec2d &point, const std::size_t search_start,
                                         const Perimeters::Perimeter &perimeter, const double max_detour);

SeamOptions get_seam_options(const Perimeters::Perimeter &perimeter, const Vec2d &prefered_position,
                             const Perimeters::Perimeter::PointTree &points_tree, const double max_detour);

struct Nearest
{
    Vec2d prefered_position;
    double max_detour;

    std::optional<SeamChoice> operator()(const Perimeters::Perimeter &perimeter, const Perimeters::PointType point_type,
                                         const Perimeters::PointClassification point_classification) const;
};

struct LeastVisible
{
    std::optional<SeamChoice> operator()(const Perimeters::Perimeter &perimeter, const Perimeters::PointType point_type,
                                         const Perimeters::PointClassification point_classification) const;

    const std::vector<double> &precalculated_visibility;
};

// Paint is a target, not a fence: a perimeter that carries paint seams at the painted run's
// arc-length midpoint, the run nearest the reference when there are several. Empty when the
// perimeter carries no paint.
std::optional<SeamChoice> choose_painted_seam(const Perimeters::Perimeter &perimeter, const Vec2d &reference_position,
                                              const double max_detour);

// A vertex of a painted run that turns more than 55 degrees, and its turn (radians, either way).
struct RunCorner
{
    Vec2d position;
    double turn;
};

// A corner takes a painted seam only when it lies within this distance (mm) of where the paint puts the seam.
constexpr double corner_reach = 0.25;

// Of the corners within corner_reach of place, the sharpest, the nearer when two are as sharp. Empty when none is.
std::optional<Vec2d> corner_within_reach(const std::vector<RunCorner> &corners, const Vec2d &place);

// The seam target of a painted perimeter: the corner within reach of its chosen painted run's arc-length midpoint,
// else that midpoint; whether that run is freehand paint; whether the target is a corner; the run's midpoint,
// which a straightened stroke is fitted to and strokes are grouped by; and every corner the run covers, which a
// straightened stroke tests against its line instead.
struct PaintedTarget
{
    Vec2d position;
    bool freehand{false};
    bool corner{false};
    Vec2d midpoint{Vec2d::Zero()};
    std::vector<RunCorner> corners{};
};

// The paint centerline of a shell, one entry per slice (empty outside every stroke; a
// paint-free slice inside a stroke has the point at its height between its painted
// neighbours), and its strokes: the painted slices split where the paint stops for more than one
// slice and 0.8 mm of height, jumps more than 3 mm sideways, or changes between straightened and
// freehand, each stroke its painted slice indices in order. A straightened stroke is one straight
// line fitted through its run midpoints by height, joined with the stroke it continues in another
// shell; a freehand stroke keeps each slice's own target.
struct PaintedLine
{
    std::vector<std::optional<Vec2d>> positions;
    std::vector<std::vector<std::size_t>> strokes;
    // Per stroke, true for freehand paint.
    std::vector<bool> stroke_freehand;
};
PaintedLine get_painted_line(const Shells::Shell<> &shell);
} // namespace Impl

struct VisibilityCalculator
{
    const Luminary::ModelInfo::Visibility &points_visibility;
    double convex_visibility_modifier;
    double concave_visibility_modifier;

    double operator()(const SeamChoice &choice, const Perimeters::Perimeter &perimeter) const;

private:
    static double get_angle_visibility_modifier(const double angle, const double convex_visibility_modifier,
                                                const double concave_visibility_modifier);
};

struct Params
{
    double max_detour{};
    double jump_visibility_threshold{};
    double continuity_modifier{};
};

std::vector<std::vector<SeamPerimeterChoice>> get_object_seams(Shells::Shells<> &&shells,
                                                               const SeamChoiceVisibility &visibility_calculator,
                                                               const Params &params);

// The painted column of each shell, one entry per slice: on its stroke's straight line when the
// paint is straightened (a stroke that goes on in another shell, where a layer's outline splits
// around a hole or joins above it, is one line), the slice's own target when it is freehand; a
// paint-free slice inside a stroke between its painted neighbours; nothing outside the strokes,
// between two of them included. Every seam
// mode places its painted perimeters on it, so a painted line reads the same whichever mode the
// rest of the object uses.
using PaintedColumn = std::vector<std::optional<Vec2d>>;
std::vector<PaintedColumn> get_painted_columns(const Shells::Shells<> &shells);

// The seam of a perimeter on its painted column: the column position itself, on the perimeter.
SeamChoice choose_column_seam(const Perimeters::Perimeter &perimeter, const Vec2d &column, const double max_detour);

} // namespace Luminary::Seams::Aligned
