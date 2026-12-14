///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationState.hpp"
#include "CalibrationCodes.hpp"

#include "luminary/core/I18N.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/core/diagnostics/DebugOutput.hpp"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Luminary
{

const std::vector<CalibrationStateRow> &calibration_states()
{
    static const std::vector<CalibrationStateRow> rows = {
        {"retraction_length",
         CalibrationStateId::RetractionLength,
         "mm",
         0.,
         15.,
         2,
         {"retract_length", "filament_retract_length"},
         "filament_retract_length",
         CalibrationStateRead::RetractedLength,
         L("This run printed with a retraction length of %1% mm in this band.")},
        {"retraction_speed",
         CalibrationStateId::RetractionSpeed,
         "mm/s",
         1.,
         200.,
         0,
         {"retract_speed", "filament_retract_speed"},
         "filament_retract_speed",
         CalibrationStateRead::RetractionSpeed,
         L("This run printed with a retraction speed of %1% mm/s in this band.")},
    };
    return rows;
}

namespace
{

const CalibrationStateRow *state_row(const std::string &name)
{
    for (const CalibrationStateRow &row : calibration_states())
        if (name == row.name)
            return &row;
    return nullptr;
}

} // namespace

std::optional<CalibrationBandState> CalibrationBandState::make(CalibrationPtr calibration)
{
    if (calibration == nullptr || calibration->resolved().sweep != CalibrationSweep::State)
        return std::nullopt;
    const CalibrationResolved &resolved = calibration->resolved();
    const CalibrationStateRow *row = state_row(resolved.swept);
    const char *why = !calibration->causes().empty() ? "cause"
                      : resolved.bands.empty()       ? "no_band"
                      : row == nullptr               ? "no_row"
                                                     : nullptr;
    if (why != nullptr)
    {
        // The check before slicing refuses such a test, so the generator never follows one
        DBG_COUNT("CAL_STATE_GUARD");
        dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "state=%s why=%s", resolved.swept.c_str(), why);
        return std::nullopt;
    }
    CalibrationBandState state;
    state.m_calibration = std::move(calibration);
    state.m_row = row;
    return state;
}

void CalibrationBandState::begin_layer(std::optional<double> slice_z, bool first_layer)
{
    if (m_ended)
        return;
    if (!slice_z.has_value())
    {
        // A layer of no object leaves the value of the layer before in force
        DBG_COUNT("CAL_STATE_NO_OBJECT_LAYER");
        dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "state=%s why=no_object_layer", m_row->name);
        return;
    }
    const CalibrationResolved &resolved = m_calibration->resolved();
    m_mark = false;
    // The object's first layer prints with the configuration's value
    if (first_layer)
    {
        m_band = -1;
        m_value.reset();
        return;
    }
    // A layer under the first band, such as a layer of a base, is in no band and prints with the configuration's
    // value too
    const int band = calibration_band_of(resolved, *slice_z);
    if (band >= 0)
    {
        // A ridge's layers print with the configuration's value
        m_band = band + 1;
        m_mark = calibration_mark_of(resolved, *slice_z) == band;
        m_value = m_mark ? std::nullopt : std::optional<double>(resolved.bands[size_t(band)].value);
    }
    else
    {
        m_band = -1;
        m_value.reset();
    }
}

std::string CalibrationBandState::at_layer(double print_z)
{
    if (m_ended || m_band < 1)
        return {};
    const bool off = m_mark || !m_value.has_value();
    // A line where another band comes into force, also at an equal value, or where the band's value and its ridge's
    // follow each other
    if (m_band == m_written_band && off == m_written_off && (off || m_value == m_written))
        return {};
    const char *why = off ? "mark" : "band";
    const std::string value = off ? std::string("off") : calibration_number_token(*m_value);
    const std::string z = calibration_number_token(print_z);
    if (off)
        DBG_COUNT("CAL_STATE_MARK");
    else
        DBG_COUNT("CAL_STATE_BAND");
    dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "band=%d state=%s value=%s z=%s why=%s", m_band, m_row->name, value.c_str(),
            z.c_str(), why);
    m_written_band = m_band;
    m_written_off = off;
    m_written = off ? std::nullopt : m_value;
    return ";CAL set band=" + std::to_string(m_band) + " state=" + m_row->name + " value=" + value + " z=" + z +
           " why=" + why + "\n";
}

std::string CalibrationBandState::end()
{
    if (m_ended)
        return {};
    m_ended = true;
    m_value.reset();
    m_band = -1;
    m_mark = false;
    dbg_log(DBG_PERIMETERS, 0., "CALSTATE", "state=%s why=end", m_row->name);
    return std::string(";CAL end state=") + m_row->name + "\n";
}

std::optional<double> CalibrationBandState::value(CalibrationStateId id) const
{
    if (m_row == nullptr || id != m_row->id)
        return std::nullopt;
    return m_value;
}

std::optional<double> CalibrationBandState::largest(CalibrationStateId id) const
{
    if (m_row == nullptr || id != m_row->id)
        return std::nullopt;
    const std::vector<CalibrationBand> &bands = m_calibration->resolved().bands;
    const auto it = std::max_element(bands.begin(), bands.end(), [](const CalibrationBand &a, const CalibrationBand &b)
                                     { return a.value < b.value; });
    return it == bands.end() ? std::nullopt : std::optional<double>(it->value);
}

std::optional<double> CalibrationBandState::smallest(CalibrationStateId id) const
{
    if (m_row == nullptr || id != m_row->id)
        return std::nullopt;
    const std::vector<CalibrationBand> &bands = m_calibration->resolved().bands;
    const auto it = std::min_element(bands.begin(), bands.end(), [](const CalibrationBand &a, const CalibrationBand &b)
                                     { return a.value < b.value; });
    return it == bands.end() ? std::nullopt : std::optional<double>(it->value);
}

} // namespace Luminary
