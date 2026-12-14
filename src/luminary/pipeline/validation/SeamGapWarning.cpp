///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "luminary/pipeline/validation/SeamGapWarning.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <optional>
#include <sstream>

#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/format.hpp"
#include "luminary/layer/print/Print.hpp"

namespace Luminary
{

namespace
{

// A gap this close to the nozzle diameter is equal to it: 100% of a nozzle computes a hair above it
constexpr double kEqualToNozzle = 1e-6;

const char *source_word(SeamGapSource source)
{
    switch (source)
    {
    case SeamGapSource::filament:
        return "filament";
    case SeamGapSource::object:
        return "object";
    default:
        return "print";
    }
}

// A number in the token, independent of the locale
std::string token_number(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << value;
    return out.str();
}

std::optional<double> read_number(const std::string &text)
{
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    double value = 0.;
    if (!(in >> value) || !in.eof() || !std::isfinite(value))
        return std::nullopt;
    return value;
}

// A number as the warning shows it: up to three decimals, trailing zeros dropped
std::string shown_number(double value)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(3) << value;
    std::string text = out.str();
    if (text.find('.') != std::string::npos)
    {
        while (text.back() == '0')
            text.pop_back();
        if (text.back() == '.')
            text.pop_back();
    }
    return text == "-0" ? "0" : text;
}

std::vector<std::string> split(const std::string &text, char separator)
{
    std::vector<std::string> parts;
    std::string::size_type start = 0;
    for (;;)
    {
        const std::string::size_type end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos)
            return parts;
        start = end + 1;
    }
}

std::optional<SeamGapWide> read_entry(const std::string &entry)
{
    const std::vector<std::string> fields = split(entry, ',');
    if (fields.size() != 8)
        return std::nullopt;
    SeamGapWide wide;
    if (fields[0] == "external")
        wide.external = true;
    else if (fields[0] != "internal")
        return std::nullopt;
    if (fields[2] == "%")
        wide.percent = true;
    else if (fields[2] != "mm")
        return std::nullopt;
    if (fields[6] == "filament")
        wide.source = SeamGapSource::filament;
    else if (fields[6] == "object")
        wide.source = SeamGapSource::object;
    else if (fields[6] != "print")
        return std::nullopt;
    const std::optional<double> value = read_number(fields[1]);
    const std::optional<double> gap = read_number(fields[3]);
    const std::optional<double> nozzle = read_number(fields[4]);
    const std::optional<double> extruder = read_number(fields[5]);
    const std::optional<double> object = read_number(fields[7]);
    if (!value || !gap || !nozzle || !extruder || !object || *extruder < 0. || *object < -1.)
        return std::nullopt;
    wide.value = *value;
    wide.gap = *gap;
    wide.nozzle = *nozzle;
    wide.extruder = static_cast<unsigned int>(*extruder);
    wide.object = static_cast<int>(*object);
    return wide;
}

} // namespace

std::vector<SeamGapWide> seam_gaps_wider_than_nozzle(const Print &print)
{
    // The external gap's case first, then the internal one's
    std::optional<SeamGapWide> widest[2];
    double widest_ratio[2] = {1., 1.};
    const ModelObjectPtrs &model_objects = print.model().objects;
    for (const PrintObject *object : print.objects())
    {
        const ModelObject *model_object = object->model_object();
        const auto found = std::find(model_objects.begin(), model_objects.end(), model_object);
        const int object_index = found == model_objects.end() ? -1 : int(found - model_objects.begin());
        for (const PrintRegion &region : object->all_regions())
        {
            const int perimeters = region.config().perimeters.value;
            const unsigned int extruder = std::max(1u, region.extruder(frPerimeter)) - 1;
            const double nozzle = print.config().nozzle_diameter.get_at(extruder);
            if (!(nozzle > 0.))
                continue;
            for (const bool external : {true, false})
            {
                // The external gap shortens the external perimeter. The internal gap shortens the inner perimeters and
                // the skirt, brim, support and concentric infill loops, so a region with one perimeter or none is read
                // for it too
                if (external && perimeters < 1)
                    continue;
                const SeamGapSetting setting = seam_gap_setting(print.config(), &model_object->config,
                                                                print.default_object_config(), extruder, external);
                const double gap = setting.value.get_abs_value(nozzle);
                const double ratio = std::abs(gap) / nozzle;
                const int k = external ? 0 : 1;
                if (std::abs(gap) <= nozzle + kEqualToNozzle || ratio <= widest_ratio[k])
                    continue;
                widest_ratio[k] = ratio;
                widest[k] = SeamGapWide{external,
                                        setting.value.value,
                                        setting.value.percent,
                                        gap,
                                        nozzle,
                                        extruder,
                                        setting.source,
                                        setting.source == SeamGapSource::object ? object_index : -1};
            }
        }
    }
    std::vector<SeamGapWide> wide;
    for (const std::optional<SeamGapWide> &found : widest)
        if (found)
            wide.push_back(*found);
    return wide;
}

std::string seam_gap_wide_token(const std::vector<SeamGapWide> &wide)
{
    if (wide.empty())
        return {};
    std::string token = kSeamGapWideToken;
    for (size_t i = 0; i < wide.size(); ++i)
    {
        const SeamGapWide &w = wide[i];
        if (i > 0)
            token += ';';
        token += std::string(w.external ? "external" : "internal") + "," + token_number(w.value) + "," +
                 (w.percent ? "%" : "mm") + "," + token_number(w.gap) + "," + token_number(w.nozzle) + "," +
                 std::to_string(w.extruder) + "," + source_word(w.source) + "," + std::to_string(w.object);
    }
    return token;
}

std::vector<SeamGapWide> read_seam_gap_wide(const std::string &token)
{
    std::vector<SeamGapWide> wide;
    if (token.compare(0, kSeamGapWideToken.size(), kSeamGapWideToken) != 0)
        return wide;
    for (const std::string &entry : split(token.substr(kSeamGapWideToken.size()), ';'))
    {
        if (const std::optional<SeamGapWide> read = read_entry(entry))
            wide.push_back(*read);
        else
            DBG_COUNT_LOAD("SEAM_GAP_WIDE_UNREAD");
    }
    return wide;
}

std::string seam_gap_wide_text(const SeamGapWide &wide)
{
    const std::string label = wide.external ? _u8L("External seam gap") : _u8L("Internal seam gap");
    const std::string value = shown_number(wide.value);
    const std::string nozzle = shown_number(wide.nozzle);
    std::string first;
    if (wide.percent)
        // TRN: %1% is the label of a seam gap setting, %2% its value as a percentage of the nozzle diameter and %3%
        // the nozzle diameter in millimeters.
        first = format(_u8L("%1% is set to %2%%% of the %3% mm nozzle."), label, value, nozzle);
    else if (wide.gap >= 0.)
        // TRN: %1% is the label of a seam gap setting, %2% its value in millimeters and %3% the nozzle diameter in
        // millimeters.
        first = format(_u8L("%1% is set to %2% mm, which is wider than the %3% mm nozzle."), label, value, nozzle);
    else
        // TRN: %1% is the label of a seam gap setting and %2% its value in millimeters, a negative number.
        first = format(_u8L("%1% is set to %2% mm."), label, value);

    const std::string size = shown_number(std::abs(wide.gap));
    std::string text;
    if (wide.gap >= 0.)
        text = wide.external
                   // TRN: %1% is the sentence before this one, %2% a length in millimeters.
                   ? format(_u8L("%1% Each external perimeter will stop %2% mm short of its seam and leave a gap in "
                                 "the outside of the print."),
                            first, size)
                   // TRN: %1% is the sentence before this one, %2% a length in millimeters.
                   : format(_u8L("%1% Each inner perimeter and every loop of the skirt, brim, supports and concentric "
                                 "infill will stop %2% mm short of its seam and leave a gap."),
                            first, size);
    else
        text = wide.external
                   // TRN: %1% is the sentence before this one, %2% a length in millimeters.
                   ? format(_u8L("%1% Each external perimeter will print its first %2% mm a second time."), first, size)
                   // TRN: %1% is the sentence before this one, %2% a length in millimeters.
                   : format(_u8L("%1% Each inner perimeter and every loop of the skirt, brim, supports and concentric "
                                 "infill will overlap the first %2% mm."),
                            first, size);

    // A value in mm is offered as a percentage only above the size at which the setting's field asks the same
    // question while it is typed; a smaller one was meant in mm
    const ConfigOptionDef *def = print_config_def.get(wide.external ? "external_seam_gap_distance"
                                                                    : "seam_gap_distance");
    if (!wide.percent && std::abs(wide.value) > (def != nullptr ? def->max_literal : 1.))
        // TRN: %1% is the sentences before this one, %2% the setting's value, offered as a percentage of the nozzle
        // diameter instead of millimeters.
        text = format(_u8L("%1% Did you mean %2%%%?"), text, value);
    return text;
}

} // namespace Luminary
