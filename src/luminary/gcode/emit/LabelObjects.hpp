///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#pragma once

#include <string>
#include <vector>

#include "luminary/layer/print/Print.hpp"

namespace Luminary
{

enum GCodeFlavor : unsigned char;
enum class LabelObjectsStyle;
struct PrintInstance;
class Print;
class GCodeWriter;

namespace GCode
{

// The name an object's label lines carry for this label style and firmware flavour
std::string label_name_for_gcode(std::string name, LabelObjectsStyle style, GCodeFlavor flavor);

// Makes Klipper label names pairwise distinct. In order, a name equal to an earlier one gets "_2",
// "_3", ...: the first number no other name of the list ends in after a name that may differ from
// this one only in letter case. Returns the number of names changed.
size_t make_klipper_labels_unique(std::vector<std::string> &names);

class LabelObjects
{
public:
    void init(const SpanOfConstPtrs<PrintObject> &objects, LabelObjectsStyle label_object_style,
              GCodeFlavor gcode_flavor);
    std::string all_objects_header() const;
    std::string all_objects_header_singleline_json() const;

    bool update(const PrintInstance *instance);

    std::string maybe_start_instance(GCodeWriter &writer);

    std::string maybe_stop_instance();

    std::string maybe_change_instance(GCodeWriter &writer);

    bool has_active_instance();

private:
    struct LabelData
    {
        const PrintInstance *pi;
        std::string name;
        std::string center;
        std::string polygon;
        int unique_id;
    };

    enum class IncludeName
    {
        No,
        Yes
    };

    std::string start_object(const PrintInstance &print_instance, IncludeName include_name) const;
    std::string stop_object(const PrintInstance &print_instance) const;

    const PrintInstance *current_instance{nullptr};
    const PrintInstance *last_operation_instance{nullptr};

    LabelObjectsStyle m_label_objects_style;
    GCodeFlavor m_flavor;
    std::vector<LabelData> m_label_data;
};
} // namespace GCode
} // namespace Luminary
