///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include "Calibration.hpp"

#include <optional>
#include <string>

namespace Luminary
{

// The engine value a calibration test sets by height, as the G-code generator asks for it layer by layer
class CalibrationBandState
{
public:
    // The state of a test that sweeps one by height; none for any other test. None, with CAL_STATE_GUARD, for a
    // test with a cause, no band or a state the table does not have.
    static std::optional<CalibrationBandState> make(CalibrationPtr calibration);
    // Sets the value in force for a layer, before any text of that layer is written. None on the object's first
    // layer, under the first band and on a ridge's layers; the band's value above them. With no slice_z the value is
    // kept and CAL_STATE_NO_OBJECT_LAYER rises.
    void begin_layer(std::optional<double> slice_z, bool first_layer);
    // The ;CAL set line of a layer on which the value in force changed, else nothing.
    std::string at_layer(double print_z);
    // The ;CAL end line. No value is in force after it.
    std::string end();
    // The value in force for that state; none where none is, and for a state the test does not sweep.
    std::optional<double> value(CalibrationStateId id) const;
    // True while the layer being written is in one of the test's bands, its ridge's layers included; false on the
    // object's first layer, on a layer under the first band, such as a layer of a base, and after the ;CAL end line
    bool in_band() const { return m_band >= 1; }
    // The largest and the smallest value any band of the test has for that state; none where the test does not
    // sweep it.
    std::optional<double> largest(CalibrationStateId id) const;
    std::optional<double> smallest(CalibrationStateId id) const;

private:
    CalibrationPtr m_calibration;
    const CalibrationStateRow *m_row = nullptr;
    // The value in force on the layer being written
    std::optional<double> m_value;
    // The layer being written: its band, counted from 1 (-1 before the first layer is begun), and whether it is a
    // ridge's layer
    int m_band = -1;
    bool m_mark = false;
    // The band of the last ;CAL set line; -1 before the first
    int m_written_band = -1;
    // The value of the last ;CAL set line, and whether that line set the state off
    std::optional<double> m_written;
    bool m_written_off = false;
    bool m_ended = false;
};

} // namespace Luminary
