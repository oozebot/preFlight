///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationDrawn.hpp"

#include "Calibration.hpp"

#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/layer/model/Layer.hpp"
#include "luminary/layer/print/Print.hpp"
#include "luminary/model/scene/Model.hpp"

namespace Luminary
{

std::optional<DrawnPattern> calibration_drawn_pattern(const Print &print, const PrintObject &object)
{
    const CalibrationPtr &calibration = print.model().calibration();
    if (calibration == nullptr || !calibration->resolved().drawn.has_value() || !calibration->causes().empty())
        return std::nullopt;
    const ModelObject *model_object = object.model_object();
    if (model_object == nullptr || !calibration->owns(model_object->id()))
        return std::nullopt;
    // A refused pattern is returned as it is, so that the install's guard can read the refusal. The object's slices are
    // turned with its instance, so the pattern laid on them is turned by the same angle.
    DrawnPattern pattern = drawn_pattern(*calibration->resolved().drawn);
    if (calibration->resolved().rotation != 0.)
        pattern = drawn_turned(pattern, calibration->resolved().rotation);
    return pattern;
}

std::optional<Point> calibration_drawn_centre(const PrintObject &object)
{
    if (object.layer_count() == 0)
        return std::nullopt;
    const ExPolygons &slices = object.get_layer(0)->lslices;
    if (slices.empty())
        return std::nullopt;
    return get_extents(slices).center();
}

} // namespace Luminary
