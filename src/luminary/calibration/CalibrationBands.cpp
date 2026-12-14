///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "Calibration.hpp"

#include "luminary/model/slicing/Slicing.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <vector>

namespace Luminary
{

int calibration_band_of(const CalibrationResolved &resolved, double slice_z)
{
    // A sweep by copy prints each value on an object of its own, so no height has a band
    if (resolved.sweep == CalibrationSweep::SettingByCopy)
        return -1;
    // The slicer compares a layer's slice height in single precision with a range's bounds as they were written,
    // the lower bound included and the upper excluded
    const double z = double(float(slice_z));
    // When the bands begin on the second layer, a layer below the first layer's top is in no band. A First layer height
    // of 0 prints the first layer at the layer height, as the slicer reads it.
    const double first_layer_top = resolved.first_layer_height > 0. ? resolved.first_layer_height
                                                                    : resolved.layer_height;
    if (resolved.bands_from_second_layer && z < first_layer_top)
        return -1;
    // A layer above the first and below the first band, such as a layer of a base, prints at the first band's value,
    // except under a state, whose base prints with the configuration's own value
    if (resolved.bands_from_second_layer && !resolved.bands.empty() && z < resolved.bands.front().lower_mm)
        return resolved.sweep == CalibrationSweep::State ? -1 : 0;
    for (size_t band = 0; band < resolved.bands.size(); ++band)
        if (z >= resolved.bands[band].lower_mm && z < resolved.bands[band].upper_mm)
            return int(band);
    return -1;
}

std::vector<CalibrationSpan> calibration_stack_spans(const std::vector<CalibrationBand> &bands, double top_mm)
{
    if (bands.empty() || !std::isfinite(top_mm))
        return {};
    if (!std::isfinite(bands.front().lower_mm) || bands.front().lower_mm < 0.)
        return {};
    // Each copy above the first runs up from its own band's lower bound, so the bounds have to rise
    for (size_t band = 1; band < bands.size(); ++band)
        if (!std::isfinite(bands[band].lower_mm) || !(bands[band].lower_mm > bands[band - 1].lower_mm))
            return {};
    if (!(top_mm > bands.back().lower_mm))
        return {};
    std::vector<CalibrationSpan> spans;
    spans.reserve(bands.size());
    for (size_t band = 0; band < bands.size(); ++band)
    {
        // The first copy stands on the body's bottom, so it takes the first layer under its band
        const double lower = band == 0 ? 0. : bands[band].lower_mm;
        const double upper = band + 1 < bands.size() ? bands[band + 1].lower_mm : top_mm;
        spans.push_back({lower, upper});
    }
    return spans;
}

std::vector<double> calibration_band_starts(const CalibrationResolved &resolved,
                                            const std::vector<coordf_t> &object_layers)
{
    std::vector<double> starts(resolved.bands.size(), std::numeric_limits<double>::quiet_NaN());
    for (size_t i = 0; i + 1 < object_layers.size(); i += 2)
    {
        const coordf_t bottom = object_layers[i];
        const int band = calibration_band_of(resolved, 0.5 * (bottom + object_layers[i + 1]));
        if (band >= 0 && std::isnan(starts[size_t(band)]))
            starts[size_t(band)] = bottom;
    }
    return starts;
}

std::vector<double> calibration_layer_tops(double first_layer_height, double layer_height, size_t layers)
{
    std::vector<double> tops;
    if (!(layer_height > 0.))
        return tops;
    // Both heights as SlicingParameters::create_from_config takes them, and each later top as generate_object_layers
    // lays it
    const double step = exact_layer_height(layer_height);
    const double first = exact_layer_height(first_layer_height > 0. ? first_layer_height : layer_height);
    tops.reserve(layers);
    for (size_t i = 0; i < layers; ++i)
        tops.push_back(i == 0 ? first : snap_print_z_whole_mm(tops.back() + step));
    return tops;
}

std::vector<double> calibration_layer_tops(double first_layer_height,
                                           const std::vector<std::pair<double, int>> &heights_and_counts)
{
    std::vector<double> tops;
    const auto laid = [](double height)
    {
        return std::isfinite(height) && height > 0.;
    };
    if (!laid(first_layer_height))
        return tops;
    size_t layers = 1;
    for (const auto &[height, count] : heights_and_counts)
    {
        if (!laid(height) || count < 0 || count > CAL_BAND_LAYERS_MOST)
            return tops;
        layers += size_t(count);
    }
    // Each height as SlicingParameters::create_from_config takes it, and each later top as generate_object_layers lays
    // it, one band's layers after the other's
    tops.reserve(layers);
    tops.push_back(exact_layer_height(first_layer_height));
    for (const auto &[height, count] : heights_and_counts)
    {
        const double step = exact_layer_height(height);
        for (int i = 0; i < count; ++i)
            tops.push_back(snap_print_z_whole_mm(tops.back() + step));
    }
    return tops;
}

namespace
{

// A band is above a speed where it is faster by more than this, in mm/s
constexpr double BAND_ABOVE_SPEED_MM_S = 1e-6;

bool band_above(const CalibrationBand &band, double speed)
{
    return band.speed > speed + BAND_ABOVE_SPEED_MM_S;
}

} // namespace

int calibration_lowest_band_above(const std::vector<CalibrationBand> &bands, double speed)
{
    for (size_t k = 0; k < bands.size(); ++k)
        if (band_above(bands[k], speed))
            return int(k) + 1;
    return 0;
}

int calibration_band_above_reach(const std::vector<CalibrationBand> &bands, double speed, bool &out_of_order)
{
    out_of_order = false;
    const int lowest = calibration_lowest_band_above(bands, speed);
    if (lowest == 0)
        return 0;
    // The bands above at the top of the tower, down to the first that is not
    size_t from = bands.size();
    while (from > 0 && band_above(bands[from - 1], speed))
        --from;
    // Where the top band is not above, the lowest band above is named, and the bands above are never all the bands
    // from it up
    if (from == bands.size())
    {
        out_of_order = true;
        return lowest;
    }
    out_of_order = lowest != int(from) + 1;
    return int(from) + 1;
}

std::optional<int> calibration_band_layers(double band_mm, double layer_height, bool ridges)
{
    const double h = exact_layer_height(layer_height);
    if (!(band_mm > 0.) || !(h > 0.))
        return std::nullopt;
    // The whole number of layers closest to band_mm, a half going up; tested against the most before it is converted
    const double closest = std::floor(band_mm / h + 0.5 + 1e-6);
    if (!(closest <= double(CAL_BAND_LAYERS_MOST)))
        return std::nullopt;
    const int least = CAL_BAND_VALUE_LAYERS_LEAST + (ridges ? CAL_RIDGE.layers : 0);
    return std::max(least, int(closest));
}

int calibration_mark_of(const CalibrationResolved &resolved, double slice_z)
{
    // Compared as calibration_band_of compares a band's bounds
    const double z = double(float(slice_z));
    for (size_t band = 0; band < resolved.marks.size(); ++band)
        if (z >= resolved.marks[band].lower_mm && z < resolved.marks[band].upper_mm)
            return int(band);
    return -1;
}

} // namespace Luminary
