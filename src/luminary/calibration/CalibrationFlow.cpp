///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationFlow.hpp"

#include "Calibration.hpp"

#include <algorithm>
#include <cmath>

namespace Luminary
{

namespace
{

// A height is rounded to a hundredth with this tolerance on its count of hundredths, so that 0.75 * 0.4 is 0.30
constexpr double GRID_TOLERANCE = 1e-9;

// Hundredths in a millimeter: a height is its count of hundredths divided by this, the double nearest that hundredth
double grid_per_mm()
{
    return std::round(1. / CAL_FLOW_HEIGHT_GRID_MM);
}

double grid_down(double height)
{
    return std::floor(height / CAL_FLOW_HEIGHT_GRID_MM + GRID_TOLERANCE) / grid_per_mm();
}

double grid_up(double height)
{
    return std::ceil(height / CAL_FLOW_HEIGHT_GRID_MM - GRID_TOLERANCE) / grid_per_mm();
}

double grid_nearest(double height)
{
    return std::floor(height / CAL_FLOW_HEIGHT_GRID_MM + 0.5 + GRID_TOLERANCE) / grid_per_mm();
}

// A nozzle a bead can be worked out for, with a Min layer height that is a number
bool nozzle_usable(double nozzle, double min_layer_height)
{
    return std::isfinite(nozzle) && nozzle > 0. && std::isfinite(min_layer_height);
}

} // namespace

double calibration_flow_area(double width, double height)
{
    return height * (width - (1. - 0.25 * PI) * height);
}

bool calibration_flow_min_height_above_nozzle(double nozzle, double min_layer_height)
{
    // Both sides compared as hundredths, so that every height the test prints stays a hundredth
    return nozzle_usable(nozzle, min_layer_height) &&
           grid_up(min_layer_height) > grid_down(CAL_FLOW_TALLEST_NOZZLES * nozzle);
}

std::optional<CalibrationFlowBounds> calibration_flow_bounds(double nozzle, double min_layer_height,
                                                             double max_layer_height)
{
    if (!nozzle_usable(nozzle, min_layer_height) || !std::isfinite(max_layer_height) ||
        calibration_flow_min_height_above_nozzle(nozzle, min_layer_height))
        return std::nullopt;
    const double top = grid_down(CAL_FLOW_TALLEST_NOZZLES * nozzle);
    const double low = grid_up(min_layer_height);
    // A Max layer height of 0 or less is no limit, and one above the nozzle's own bound is not followed
    CalibrationFlowBounds bounds;
    bounds.smallest_width = CAL_FLOW_BASE_WIDTH_NOZZLES * nozzle;
    bounds.largest_width = CAL_FLOW_WIDEST_NOZZLES * nozzle;
    bounds.largest_height = std::max(grid_down(max_layer_height > 0. ? std::min(top, max_layer_height) : top), low);
    bounds.smallest_height = std::min(grid_up(std::max(CAL_FLOW_BASE_HEIGHT_NOZZLES * nozzle, low)),
                                      bounds.largest_height);
    // A smallest bead with no cross-section has no speed: a nozzle too small for the height grid
    const double smallest_area = calibration_flow_area(bounds.smallest_width, bounds.smallest_height);
    if (!(smallest_area > 0.))
        return std::nullopt;
    bounds.base_speed = std::min(CAL_FLOW_BASE_SPEED_MOST, CAL_FLOW_BASE_FLOW / smallest_area);
    return bounds;
}

std::optional<CalibrationFlowBead> calibration_flow_bead(double flow, double nozzle, double min_layer_height,
                                                         double max_layer_height)
{
    const std::optional<CalibrationFlowBounds> found = calibration_flow_bounds(nozzle, min_layer_height,
                                                                               max_layer_height);
    if (!found || !std::isfinite(flow))
        return std::nullopt;
    const CalibrationFlowBounds &bounds = *found;
    const double w0 = bounds.smallest_width;
    const double h0 = bounds.smallest_height;
    const double w1 = bounds.largest_width;
    const double h1 = bounds.largest_height;
    const double v0 = bounds.base_speed;

    CalibrationFlowBead bead;
    if (flow <= v0 * calibration_flow_area(w0, h0))
    {
        bead.width = w0;
        bead.height = h0;
        bead.part = CalibrationFlowPart::Base;
    }
    else if (flow >= v0 * calibration_flow_area(w1, h1))
    {
        bead.width = w1;
        bead.height = h1;
        bead.part = CalibrationFlowPart::Fast;
    }
    else
    {
        // Width and height go the same share t of the way from the smallest bead to the largest; the area rises with
        // t, so the bracket is halved until it no longer narrows and its lower end is taken
        const double wanted = flow / v0;
        double lower = 0.;
        double upper = 1.;
        for (;;)
        {
            const double middle = 0.5 * (lower + upper);
            if (middle <= lower || middle >= upper)
                break;
            if (calibration_flow_area(w0 + middle * (w1 - w0), h0 + middle * (h1 - h0)) < wanted)
                lower = middle;
            else
                upper = middle;
        }
        bead.width = w0 + lower * (w1 - w0);
        bead.height = std::min(h1, std::max(h0, grid_nearest(h0 + lower * (h1 - h0))));
        bead.part = CalibrationFlowPart::Grow;
    }
    // Worked out last, from the width and the height as they print, so that the band's flow is exact
    bead.speed = flow / calibration_flow_area(bead.width, bead.height);
    return bead;
}

} // namespace Luminary
