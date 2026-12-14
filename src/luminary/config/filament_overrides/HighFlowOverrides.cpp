///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "HighFlowOverrides.hpp"

#include <algorithm>
#include <cmath>

#include "luminary/config/catalog/PrintConfig.hpp"

namespace Luminary
{

namespace
{

// A high-flow speed key and the standard key it replaces when it is greater than zero
struct HighFlowKey
{
    const char *high_flow;
    const char *standard;
};

constexpr HighFlowKey kHighFlowKeys[] = {
    {"filament_max_volumetric_flow_high_flow", "filament_max_volumetric_flow"},
    {"filament_max_print_speed_high_flow", "filament_max_print_speed"},
    {"filament_infill_max_speed_high_flow", "filament_infill_max_speed"},
    {"filament_infill_max_crossing_speed_high_flow", "filament_infill_max_crossing_speed"},
};

// The legacy alias of the volumetric flow, kept equal to it
constexpr const char *kVolumetricFlowAlias = "filament_max_volumetric_speed";

// The two pressure advance pairs, the high-flow one taking the regular one's place
constexpr const char *kEnablePressureAdvance = "filament_enable_pressure_advance";
constexpr const char *kPressureAdvance = "filament_pressure_advance";
constexpr const char *kEnablePressureAdvanceHighFlow = "filament_enable_pressure_advance_high_flow";
constexpr const char *kPressureAdvanceHighFlow = "filament_pressure_advance_high_flow";

bool is_set(double value)
{
    return value > 0.;
}

// A float vector of the config, or nullptr when the key is missing, of another type or empty
ConfigOptionVector<double> *float_vector(DynamicPrintConfig &config, const char *key)
{
    ConfigOption *option = config.option(key);
    if (option == nullptr || option->type() != coFloats)
        return nullptr;
    auto *vector = static_cast<ConfigOptionVector<double> *>(option);
    return vector->values.empty() ? nullptr : vector;
}

// A bool vector of the config, or nullptr when the key is missing, of another type or empty
ConfigOptionVector<unsigned char> *bool_vector(DynamicPrintConfig &config, const char *key)
{
    ConfigOption *option = config.option(key);
    if (option == nullptr || option->type() != coBools)
        return nullptr;
    auto *vector = static_cast<ConfigOptionVector<unsigned char> *>(option);
    return vector->values.empty() ? nullptr : vector;
}

// Equal values, NaN included, so a slot that kept its value never counts as changed
bool same_value(double a, double b)
{
    return a == b || (std::isnan(a) && std::isnan(b));
}

bool same_value(unsigned char a, unsigned char b)
{
    return (a != 0) == (b != 0);
}

// The slot extruder i reads, as the engine reads a per-extruder vector: past the end, the first
size_t slot_of(size_t extruder, size_t size)
{
    return extruder < size ? extruder : 0;
}

// Whether every extruder that reads the slot of a vector of `size` values wants the same value
template<class T>
bool readers_agree(size_t slot, size_t size, const std::vector<T> &wanted)
{
    const T *first = nullptr;
    for (size_t i = 0; i < wanted.size(); ++i)
    {
        if (slot_of(i, size) != slot)
            continue;
        if (first == nullptr)
            first = &wanted[i];
        else if (!same_value(*first, wanted[i]))
            return false;
    }
    return true;
}

// Writes the wanted per-extruder values into the vector without resizing it. A slot takes the
// wanted value when every extruder that reads it wants the same one; a slot shared by extruders that
// want different values keeps its value, so a short vector never gives one extruder another
// extruder's resolution. Marks the extruders whose value changed.
template<class T>
void write_wanted(std::vector<T> &values, const std::vector<T> &wanted, std::vector<bool> &changed)
{
    const std::vector<T> before = values;
    for (size_t slot = 0; slot < values.size(); ++slot)
    {
        if (!readers_agree(slot, values.size(), wanted))
            continue;
        for (size_t i = 0; i < wanted.size(); ++i)
            if (slot_of(i, values.size()) == slot)
            {
                values[slot] = wanted[i];
                break;
            }
    }
    for (size_t i = 0; i < wanted.size(); ++i)
        if (!same_value(before[slot_of(i, before.size())], values[slot_of(i, values.size())]))
            changed[i] = true;
}

// Clears `take` for every extruder whose wanted value differs from a slot that extruders wanting
// different values share: that slot keeps its value, so the extruder keeps its regular pair. Every
// extruder not taking wants the slot's own value, so a disputed slot always clears one. Returns
// whether any extruder was cleared.
template<class T>
bool keep_disputed_slots(const std::vector<T> &values, const std::vector<T> &wanted, std::vector<bool> &take)
{
    bool cleared = false;
    for (size_t slot = 0; slot < values.size(); ++slot)
    {
        if (readers_agree(slot, values.size(), wanted))
            continue;
        for (size_t i = 0; i < wanted.size(); ++i)
            if (take[i] && slot_of(i, values.size()) == slot && !same_value(wanted[i], values[slot]))
            {
                take[i] = false;
                cleared = true;
            }
    }
    return cleared;
}

} // namespace

size_t resolve_high_flow_overrides_into(DynamicPrintConfig &config)
{
    const ConfigOptionFloats *diameters = config.option<ConfigOptionFloats>("nozzle_diameter");
    const ConfigOptionBools *high_flows = config.option<ConfigOptionBools>("nozzle_high_flow");
    if (diameters == nullptr || diameters->values.empty() || high_flows == nullptr || high_flows->values.empty())
        return 0;
    for (const HighFlowKey &key : kHighFlowKeys)
        if (float_vector(config, key.high_flow) == nullptr)
            return 0;
    const ConfigOptionVector<unsigned char> *enable_high_flow = bool_vector(config, kEnablePressureAdvanceHighFlow);
    const ConfigOptionVector<double> *pressure_advance_high_flow = float_vector(config, kPressureAdvanceHighFlow);
    if (enable_high_flow == nullptr || pressure_advance_high_flow == nullptr)
        return 0;

    const size_t extruders = diameters->values.size();
    // Read as the engine reads a per-extruder flag: a short vector repeats its first value
    std::vector<bool> high_flow(extruders);
    for (size_t i = 0; i < extruders; ++i)
        high_flow[i] = high_flows->get_at(i);

    std::vector<bool> changed(extruders, false);
    std::vector<double> wanted(extruders);
    for (const HighFlowKey &key : kHighFlowKeys)
    {
        ConfigOptionVector<double> *standard = float_vector(config, key.standard);
        if (standard == nullptr)
            continue;
        const ConfigOptionVector<double> *source = float_vector(config, key.high_flow);
        for (size_t i = 0; i < extruders; ++i)
        {
            const double value = source->get_at(i);
            wanted[i] = high_flow[i] && is_set(value) ? value : standard->get_at(i);
        }
        write_wanted(standard->values, wanted, changed);
    }

    // The alias follows the resolved flow on the extruders whose flow the high-flow value replaces
    const HighFlowKey &flow_key = kHighFlowKeys[0];
    ConfigOptionVector<double> *alias = float_vector(config, kVolumetricFlowAlias);
    const ConfigOptionVector<double> *flow = float_vector(config, flow_key.standard);
    if (alias != nullptr && flow != nullptr)
    {
        const ConfigOptionVector<double> *source = float_vector(config, flow_key.high_flow);
        for (size_t i = 0; i < extruders; ++i)
            wanted[i] = high_flow[i] && is_set(source->get_at(i)) ? flow->get_at(i) : alias->get_at(i);
        write_wanted(alias->values, wanted, changed);
    }

    // The pressure advance pair: a high-flow extruder whose high-flow flag is on takes the flag and the
    // high-flow value (zero included) as its regular pair; otherwise its regular pair stands. Both keys
    // move together: an extruder that would change a slot it shares with an extruder wanting another
    // value keeps both regular keys.
    ConfigOptionVector<unsigned char> *enable = bool_vector(config, kEnablePressureAdvance);
    ConfigOptionVector<double> *pressure_advance = float_vector(config, kPressureAdvance);
    if (enable != nullptr && pressure_advance != nullptr)
    {
        std::vector<bool> take(extruders);
        for (size_t i = 0; i < extruders; ++i)
            take[i] = high_flow[i] && enable_high_flow->get_at(i) != 0;
        std::vector<unsigned char> wanted_enable(extruders);
        std::vector<double> wanted_pressure_advance(extruders);
        // Each round clears at least one extruder or ends, so it ends within one round per extruder
        for (;;)
        {
            for (size_t i = 0; i < extruders; ++i)
            {
                wanted_enable[i] = take[i] ? (unsigned char) 1 : enable->get_at(i);
                wanted_pressure_advance[i] = take[i] ? pressure_advance_high_flow->get_at(i)
                                                     : pressure_advance->get_at(i);
            }
            if (!keep_disputed_slots(enable->values, wanted_enable, take) &&
                !keep_disputed_slots(pressure_advance->values, wanted_pressure_advance, take))
                break;
        }
        write_wanted(enable->values, wanted_enable, changed);
        write_wanted(pressure_advance->values, wanted_pressure_advance, changed);
    }

    return size_t(std::count(changed.begin(), changed.end(), true));
}

std::vector<unsigned int> abrasive_plain_nozzle_extruders(const DynamicPrintConfig &config,
                                                          const std::vector<unsigned int> &used)
{
    std::vector<unsigned int> out;
    const ConfigOptionBools *abrasive = config.option<ConfigOptionBools>("filament_abrasive");
    const ConfigOptionBools *hardened = config.option<ConfigOptionBools>("nozzle_hardened");
    if (abrasive == nullptr || abrasive->values.empty() || hardened == nullptr || hardened->values.empty())
        return out;
    for (const unsigned int extruder : used)
        if (abrasive->get_at(extruder) && !hardened->get_at(extruder) &&
            std::find(out.begin(), out.end(), extruder) == out.end())
            out.push_back(extruder);
    return out;
}

} // namespace Luminary
