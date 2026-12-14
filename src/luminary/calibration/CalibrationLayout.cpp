///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

namespace Luminary
{

namespace
{

// The distance from one object's centre to the next along one axis: the footprint plus the gap, rounded up to a whole
// millimetre. The tolerance keeps a sum a hair over a whole millimetre on that millimetre.
double grid_pitch(double footprint, double gap_mm)
{
    return std::ceil(footprint + gap_mm - 1e-9);
}

} // namespace

CalibrationGrid calibration_grid(const Vec2d &footprint, size_t count, int columns, double gap_mm)
{
    CalibrationGrid grid;
    if (count == 0)
        return grid;

    // Fewer than one column lays one column, and more columns than objects lay one row
    const size_t across = columns < 1 ? 1 : std::min(size_t(columns), count);
    const Vec2d pitch(grid_pitch(footprint.x(), gap_mm), grid_pitch(footprint.y(), gap_mm));
    grid.places.reserve(count);
    for (size_t k = 0; k < count; ++k)
        grid.places.push_back(Vec2d(double(k % across) * pitch.x(), double(k / across) * pitch.y()));

    const size_t rows = (count + across - 1) / across;
    const double width = double(across - 1) * pitch.x() + footprint.x();
    const double depth = double(rows - 1) * pitch.y() + footprint.y();
    grid.size = Vec2d(width, depth);
    // No object has a neighbour along X in one column, nor along Y in one row
    grid.pitch = Vec2d(across > 1 ? pitch.x() : 0., rows > 1 ? pitch.y() : 0.);

    const size_t in_last_row = count - (rows - 1) * across;
    if (in_last_row == across)
    {
        grid.outline_mm = 2. * (width + depth);
    }
    else
    {
        // The outline runs along the front, up the right side of the full rows, straight across the corner the short
        // last row leaves open, then along the back of the last row and down the left side
        const double last_width = double(in_last_row - 1) * pitch.x() + footprint.x();
        const double full_depth = double(rows - 2) * pitch.y() + footprint.y();
        grid.outline_mm = width + full_depth + std::hypot(width - last_width, depth - full_depth) + last_width + depth;
    }
    return grid;
}

std::vector<Vec2d> calibration_places(const CalibrationResolved &resolved)
{
    std::vector<Vec2d> places;
    if (resolved.bands.empty())
        return places;

    // The layout places the center of each object's footprint, which is footprint_center from the object's origin.
    // Only a sweep by copy prints each value on an object of its own; every other test is one object.
    if (resolved.sweep != CalibrationSweep::SettingByCopy)
    {
        places.push_back(resolved.layout.first - resolved.footprint_center);
        return places;
    }

    const CalibrationGrid grid = calibration_grid(resolved.footprint, resolved.bands.size(), resolved.layout.columns,
                                                  resolved.layout.gap_mm);
    places.reserve(grid.places.size());
    for (const Vec2d &place : grid.places)
        places.push_back(resolved.layout.first + place - resolved.footprint_center);
    return places;
}

} // namespace Luminary
