///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "SeamPainting.hpp"

#include "luminary/mesh/core/TriangleMesh.hpp"
#include "luminary/mesh/paint/TriangleSelector.hpp"

namespace Luminary::Seams::ModelInfo
{
Painting::Painting(const Transform3d &obj_transform, const ModelVolumePtrs &volumes)
{
    for (const ModelVolume *mv : volumes)
    {
        if (mv->is_seam_painted())
        {
            auto model_transformation = obj_transform * mv->get_matrix();

            indexed_triangle_set enforcers = mv->seam_facets.get_facets(*mv, TriangleStateType::ENFORCER);
            its_transform(enforcers, model_transformation);
            its_merge(this->enforcers, enforcers);

            indexed_triangle_set freehand = mv->seam_facets.get_facets(*mv, TriangleStateType::SEAM_FREEHAND);
            its_transform(freehand, model_transformation);
            its_merge(this->freehand, freehand);

            indexed_triangle_set blockers = mv->seam_facets.get_facets(*mv, TriangleStateType::BLOCKER);
            its_transform(blockers, model_transformation);
            its_merge(this->blockers, blockers);
        }
    }

    this->enforcers_tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(this->enforcers.vertices,
                                                                                       this->enforcers.indices);
    this->freehand_tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(this->freehand.vertices,
                                                                                      this->freehand.indices);
    this->blockers_tree = AABBTreeIndirect::build_aabb_tree_over_indexed_triangle_set(this->blockers.vertices,
                                                                                      this->blockers.indices);
}

static bool is_near(const indexed_triangle_set &its, const AABBTreeIndirect::Tree<3, float> &tree,
                    const Vec3f &position, const float radius)
{
    if (its.empty())
    {
        return false;
    }
    float radius_sqr = radius * radius;
    return AABBTreeIndirect::is_any_triangle_in_radius(its.vertices, its.indices, tree, position, radius_sqr);
}

bool Painting::is_enforced(const Vec3f &position, float radius) const
{
    return is_near(enforcers, enforcers_tree, position, radius) || is_near(freehand, freehand_tree, position, radius);
}

bool Painting::is_freehand(const Vec3f &position, float radius) const
{
    return is_near(freehand, freehand_tree, position, radius) && !is_near(enforcers, enforcers_tree, position, radius);
}

bool Painting::is_blocked(const Vec3f &position, float radius) const
{
    if (blockers.empty())
    {
        return false;
    }
    float radius_sqr = radius * radius;
    return AABBTreeIndirect::is_any_triangle_in_radius(blockers.vertices, blockers.indices, blockers_tree, position,
                                                       radius_sqr);
}
} // namespace Luminary::Seams::ModelInfo
