///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "SupportYield.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <limits>
#include <utility>
#include <vector>

#include "luminary/geometry/clipper/ClipperUtils.hpp"
#include "luminary/geometry/primitives/BoundingBox.hpp"
#include "luminary/geometry/primitives/Line.hpp"

namespace Luminary::FFFSupport
{

namespace
{
// The bounding boxes of a-b and c-d come within `margin` of each other. With no margin: they
// overlap or touch.
bool boxes_meet(const Point &a, const Point &b, const Point &c, const Point &d, coord_t margin = 0)
{
    return std::min(a.x(), b.x()) - margin <= std::max(c.x(), d.x()) &&
           std::max(a.x(), b.x()) + margin >= std::min(c.x(), d.x()) &&
           std::min(a.y(), b.y()) - margin <= std::max(c.y(), d.y()) &&
           std::max(a.y(), b.y()) + margin >= std::min(c.y(), d.y());
}

// Where the segment a-b meets the segment c-d, as the range [lo, hi] of the parameter along a-b:
// one value where they cross or touch, a range where they are collinear and overlap. False when
// they do not meet. Whether they meet is decided on the integer points by exact orientation
// tests, so a contact at an end of either segment is never missed; only the parameter is a
// double. a and b must differ.
bool segments_meet(const Point &a, const Point &b, const Point &c, const Point &d, double &lo, double &hi)
{
    if (!boxes_meet(a, b, c, d))
        return false;
    const int side_c = int128::orient(a, b, c);
    const int side_d = int128::orient(a, b, d);
    if (side_c == 0 && side_d == 0)
    {
        // Collinear, and the boxes meet, so the two overlap: from the projection of c on a-b to
        // the projection of d.
        const Vec2d v = (b - a).cast<double>();
        const double l2 = v.squaredNorm();
        const double tc = (c - a).cast<double>().dot(v) / l2;
        const double td = (d - a).cast<double>().dot(v) / l2;
        lo = std::clamp(std::min(tc, td), 0., 1.);
        hi = std::clamp(std::max(tc, td), 0., 1.);
        return true;
    }
    if (side_c * side_d > 0)
        return false;
    const int side_a = int128::orient(c, d, a);
    const int side_b = int128::orient(c, d, b);
    if (side_a * side_b > 0)
        return false;
    if (side_a == 0)
        lo = 0.;
    else if (side_b == 0)
        lo = 1.;
    else
    {
        // a and b lie on opposite sides of c-d: the meeting point divides a-b by their distances
        // to it.
        const Vec2d w = (d - c).cast<double>();
        const Vec2d ca = (a - c).cast<double>();
        const Vec2d cb = (b - c).cast<double>();
        const double da = std::abs(cross2(w, ca));
        const double db = std::abs(cross2(w, cb));
        lo = da + db > 0. ? da / (da + db) : 0.5;
    }
    hi = lo;
    return true;
}

// How a stretch a-b of the path lies to a line segment c-d of the earlier pass, as ranges of the
// parameter along a-b.
struct Contact
{
    // Where a-b is beside c-d: no further from it than `touch`.
    double lo = 0.;
    double hi = 0.;
    // Whether a-b meets c-d, and where. That range lies in [lo, hi].
    bool meets = false;
    double meet_lo = 0.;
    double meet_hi = 0.;
};

// Cuts the range [from, to] down to where slope * u + start lies between low and high. False when
// nothing of it is left.
bool clip_range(double slope, double start, double low, double high, double &from, double &to)
{
    if (slope == 0.)
        return start >= low && start <= high;
    double first = (low - start) / slope;
    double last = (high - start) / slope;
    if (first > last)
        std::swap(first, last);
    from = std::max(from, first);
    to = std::min(to, last);
    return from <= to;
}

// Widens the range [lo, hi] by the part of the segment from the origin to v that lies within r of
// the point q, as the parameter along that segment.
void add_disc_range(const Vec2d &v, const Vec2d &q, double r, double &lo, double &hi)
{
    // The line along v passes q at the distance |across| / |v|.
    const double v2 = v.squaredNorm();
    const double across = cross2(v, q);
    const double root = v2 * r * r - across * across;
    if (root < 0.)
        return;
    const double along = v.dot(q);
    const double half = std::sqrt(root);
    const double from = (along - half) / v2;
    const double to = (along + half) / v2;
    if (to < 0. || from > 1.)
        return;
    lo = std::min(lo, std::max(from, 0.));
    hi = std::max(hi, std::min(to, 1.));
}

// Finds where the segment a-b is beside the segment c-d, within `touch` of it, and where it meets
// it. False when a-b is nowhere beside c-d. The points within `touch` of c-d are a strip along it
// and a disc around either of its ends. Together they are convex, so a-b is in them over one range
// of its parameter: from the first point it is in any of the three to the last, found in closed
// form. A point where the two meet is beside c-d whatever `touch` is, so the meeting range always
// lies in the range returned. a and b must differ.
bool segment_contact(const Point &a, const Point &b, const Point &c, const Point &d, double touch, Contact &contact)
{
    if (!boxes_meet(a, b, c, d, coord_t(std::ceil(touch))))
        return false;
    // Empty while lo > hi.
    double lo = 2.;
    double hi = -1.;
    contact.meets = segments_meet(a, b, c, d, contact.meet_lo, contact.meet_hi);
    if (contact.meets)
    {
        lo = contact.meet_lo;
        hi = contact.meet_hi;
    }
    if (touch > 0.)
    {
        const Vec2d v = (b - a).cast<double>();
        const Vec2d w = (d - c).cast<double>();
        const Vec2d to_c = (c - a).cast<double>();
        const Vec2d to_d = (d - a).cast<double>();
        add_disc_range(v, to_c, touch, lo, hi);
        add_disc_range(v, to_d, touch, lo, hi);
        const double w2 = w.squaredNorm();
        if (w2 > 0.)
        {
            // The point of a-b at u, seen from c, is u v - to_c. It is in the strip when it lies
            // between the ends of c-d along it and within touch of it across.
            const double across = touch * std::sqrt(w2);
            double from = 0.;
            double to = 1.;
            if (clip_range(v.dot(w), -to_c.dot(w), 0., w2, from, to) &&
                clip_range(cross2(w, v), -cross2(w, to_c), -across, across, from, to))
            {
                lo = std::min(lo, from);
                hi = std::max(hi, to);
            }
        }
    }
    if (lo > hi)
        return false;
    contact.lo = lo;
    contact.hi = hi;
    return true;
}

// The point of a-b at the parameter t, rounded to the grid once. The ends are returned as they are.
Point point_at(const Point &a, const Point &b, double t)
{
    if (t <= 0.)
        return a;
    if (t >= 1.)
        return b;
    return Point(double(a.x()) + t * double(b.x() - a.x()), double(a.y()) + t * double(b.y() - a.y()));
}

// Where the point p / 2 lies in a closed ring of points: 1 inside, 0 on it, -1 outside. p holds
// doubled coordinates, so the middle of two grid points is tested as an integer point and every
// orientation test is exact.
int locate_doubled(const Points &ring, const Point &p)
{
    bool inside = false;
    for (size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
    {
        const Point u(2 * ring[j].x(), 2 * ring[j].y());
        const Point v(2 * ring[i].x(), 2 * ring[i].y());
        if (p == v)
            return 0;
        if (u.y() == p.y() && v.y() == p.y())
        {
            if (std::min(u.x(), v.x()) <= p.x() && p.x() <= std::max(u.x(), v.x()))
                return 0;
        }
        else if ((u.y() > p.y()) != (v.y() > p.y()))
        {
            // The edge crosses the level of p. It is counted when it passes on the +x side of p:
            // p is then on its left where it rises and on its right where it falls.
            const int side = int128::orient(u, v, p);
            if (side == 0)
                return 0;
            if ((side > 0) == (v.y() > u.y()))
                inside = !inside;
        }
    }
    return inside ? 1 : -1;
}

// Whether the middle of a-b, or the point itself when a and b are one point, lies in the region:
// in a contour and in none of its holes. A point on the outline of a contour or of a hole counts
// as inside, so a stretch that runs along the outline is inside. Only the islands listed are
// looked at.
bool middle_inside(const ExPolygons &region, const std::vector<size_t> &islands, const Point &a, const Point &b)
{
    const Point middle(a.x() + b.x(), a.y() + b.y());
    for (const size_t i : islands)
    {
        const ExPolygon &island = region[i];
        const int in_contour = locate_doubled(island.contour.points, middle);
        if (in_contour == 0)
            return true;
        if (in_contour < 0)
            continue;
        bool in_hole = false;
        for (const Polygon &hole : island.holes)
        {
            const int in_this = locate_doubled(hole.points, middle);
            if (in_this == 0)
                return true;
            if (in_this > 0)
            {
                in_hole = true;
                break;
            }
        }
        if (!in_hole)
            return true;
    }
    return false;
}

// Appends the edges of a contour or hole that reach the bounding box of the path.
void append_edges(const Polygon &ring, const BoundingBox &path_box, Lines &edges)
{
    const Points &pts = ring.points;
    for (size_t i = 0, j = pts.size() - 1; i < pts.size(); j = i++)
        if (boxes_meet(pts[j], pts[i], path_box.min, path_box.max))
            edges.emplace_back(pts[j], pts[i]);
}

// The points of the path in order, with a cut point added wherever the path meets the region's
// outline. Node k to node k + 1 is stretch k; no stretch has zero length.
struct Nodes
{
    Points pts;
    // Whether the node lies on the outline: a cut point, or a point of the path a cut point fell on.
    std::vector<char> cut;
};

// Appends the segment a-b, a being the last node already: its meeting points with the edges in
// order along it, then b. A meeting point is computed and rounded once, and is the one node the
// stretch before it and the stretch after it share.
void add_segment(Nodes &nodes, const Point &a, const Point &b, const Lines &edges, std::vector<double> &params)
{
    params.clear();
    for (const Line &edge : edges)
    {
        double lo = 0.;
        double hi = 0.;
        if (!segments_meet(a, b, edge.a, edge.b, lo, hi))
            continue;
        params.push_back(lo);
        if (hi > lo)
            params.push_back(hi);
    }
    std::sort(params.begin(), params.end());
    for (const double t : params)
    {
        const Point p = point_at(a, b, t);
        if (p == nodes.pts.back())
            nodes.cut.back() = 1;
        else
        {
            nodes.pts.push_back(p);
            nodes.cut.push_back(1);
        }
    }
    if (b != nodes.pts.back())
    {
        nodes.pts.push_back(b);
        nodes.cut.push_back(0);
    }
}

// Decides for the stretches not decided yet whether they are inside the region. A stretch has no
// contact with the outline between its nodes, so it lies on one side of it. Where one of its nodes
// is a point of the path off the outline, that point decides, by an exact test, and the stretch
// that starts at it lies on the same side. Between two nodes on the outline the middle of the
// stretch decides; those nodes may be rounded cut points, which nothing else is decided from.
void classify(const Nodes &nodes, const ExPolygons &region, const std::vector<size_t> &islands,
              std::vector<char> &inside)
{
    for (size_t k = inside.size(); k + 1 < nodes.pts.size(); ++k)
    {
        const Point &a = nodes.pts[k];
        const Point &b = nodes.pts[k + 1];
        if (!nodes.cut[k] && k > 0)
        {
            const char before = inside[k - 1];
            inside.push_back(before);
        }
        else if (!nodes.cut[k])
            inside.push_back(char(middle_inside(region, islands, a, a)));
        else if (!nodes.cut[k + 1])
            inside.push_back(char(middle_inside(region, islands, b, b)));
        else
            inside.push_back(char(middle_inside(region, islands, a, b)));
    }
}

// Where the kept part of a walk along a run of stretches ends: on a line, or where the walk comes
// beside one.
struct Hit
{
    bool found = false;
    // The stretch, counted from the start of the run.
    size_t at = 0;
    // The parameter along that stretch, in path direction.
    double u = 0.;
};

// Walks a run of stretches inside the region from one of its ends, forward from its start or
// backward from its end, over at most `reach`, and returns where the kept part of the walk ends.
// That is the first point of the walk beside a line, within `touch` of it. When the walk meets a
// line no more than min_length further on, it is that meeting point instead: the walk crosses the
// line it came beside, or one next to it, and ends on it. A walk that goes on beside a line
// without crossing one ends where it came beside it, so nothing is kept along the line. Not found
// when no point of the walk is beside a line.
// The run is the `count` stretches from stretch `first` on; the indices wrap at `total`, which a
// run of a closed path may pass. Both directions take the parameter of a point along the path
// from the same ranges per stretch and line, forward from their starts and backward from their
// ends.
Hit walk_to_line(const Points &pts, size_t total, size_t first, size_t count, bool forward, double reach, double touch,
                 double min_length, const Lines &lines)
{
    Hit beside;
    // The distance walked to the point `beside`, and to the stretch the walk is on.
    double beside_at = 0.;
    double walked = 0.;
    double left = reach;
    for (size_t n = 0; n < count; ++n)
    {
        const size_t j = forward ? n : count - 1 - n;
        const size_t k = (first + j) % total;
        const Point &a = pts[k];
        const Point &b = pts[k + 1];
        const double len = (b - a).cast<double>().norm();
        // The share of this stretch within reach, and the parameter along it where the walk ends.
        const double share = left >= len ? 1. : left / len;
        const double limit = forward ? share : 1. - share;
        // The first point of the walk on this stretch that is beside a line, and the first where
        // it meets one.
        bool beside_here = false;
        bool meets_here = false;
        double enter = 0.;
        double meet = 0.;
        for (const Line &line : lines)
        {
            Contact contact;
            if (!segment_contact(a, b, line.a, line.b, touch, contact))
                continue;
            if (forward ? contact.lo <= limit : contact.hi >= limit)
            {
                const double u = forward ? contact.lo : contact.hi;
                if (!beside_here || (forward ? u < enter : u > enter))
                    enter = u;
                beside_here = true;
            }
            if (contact.meets && (forward ? contact.meet_lo <= limit : contact.meet_hi >= limit))
            {
                const double u = forward ? contact.meet_lo : contact.meet_hi;
                if (!meets_here || (forward ? u < meet : u > meet))
                    meet = u;
                meets_here = true;
            }
        }
        if (!beside.found && beside_here)
        {
            beside.found = true;
            beside.at = j;
            beside.u = enter;
            beside_at = walked + (forward ? enter : 1. - enter) * len;
        }
        if (beside.found)
        {
            if (meets_here)
            {
                // The first line met from where the walk came beside one. A meeting point is
                // itself beside a line, so none lies before that point.
                Hit on_line;
                on_line.found = true;
                on_line.at = j;
                on_line.u = meet;
                const double meet_at = walked + (forward ? meet : 1. - meet) * len;
                return meet_at - beside_at <= min_length ? on_line : beside;
            }
            if (walked + share * len - beside_at >= min_length)
                return beside;
        }
        if (share < 1.)
            break;
        walked += len;
        left -= len;
    }
    return beside;
}

// A part of the path between two nodes or walk ends, kept or left out.
struct Piece
{
    Point a;
    Point b;
    bool kept;
};

// Ends a row of kept pieces: it becomes a kept polyline, or a sliver when it is shorter than
// min_length.
void end_row(Polyline &row, coord_t min_length, BlockWeld &weld)
{
    if (row.points.empty())
        return;
    if (row.length() < double(min_length))
        ++weld.slivers;
    else
        weld.kept.push_back(row);
    row.points.clear();
}
} // namespace

Polygons support_exclusion(const ExPolygons &islands, const ExPolygons &sparse_base, coord_t fuse)
{
    if (sparse_base.empty())
        return to_polygons(islands);
    return diff(islands, offset(sparse_base, float(fuse)));
}

ExPolygons sparse_base_claim(const ExPolygons &islands, const ExPolygons &sparse_base, const Polygons &later,
                             coord_t fuse)
{
    if (sparse_base.empty() || later.empty())
        return {};
    return diff_ex(later, support_exclusion(islands, sparse_base, fuse));
}

BlockWeld weld_path_to_block(const Polyline &path, const ExPolygons &region, const Polylines &lines, coord_t reach,
                             coord_t min_length)
{
    BlockWeld weld;
    const Points &src = path.points;
    if (src.size() < 2)
    {
        weld.kept.push_back(path);
        return weld;
    }

    // The islands whose bounding box the path reaches, and their edges that reach the path's.
    // Nothing else of the region can meet the path or hold a point of it.
    BoundingBox path_box;
    for (const Point &p : src)
        path_box.merge(p);
    std::vector<size_t> islands;
    Lines edges;
    for (size_t i = 0; i < region.size(); ++i)
    {
        const ExPolygon &island = region[i];
        BoundingBox island_box;
        for (const Point &p : island.contour.points)
            island_box.merge(p);
        if (!island_box.defined || !island_box.overlap(path_box))
            continue;
        islands.push_back(i);
        append_edges(island.contour, path_box, edges);
        for (const Polygon &hole : island.holes)
            append_edges(hole, path_box, edges);
    }
    if (islands.empty())
    {
        weld.kept.push_back(path);
        return weld;
    }

    // The path's own stretches. With none inside the path is not changed, with none outside it is
    // dropped.
    Nodes nodes;
    nodes.pts.push_back(src.front());
    nodes.cut.push_back(0);
    std::vector<double> params;
    for (size_t i = 1; i < src.size(); ++i)
        if (src[i] != src[i - 1])
            add_segment(nodes, src[i - 1], src[i], edges, params);
    std::vector<char> inside;
    classify(nodes, region, islands, inside);
    const size_t own_inside = size_t(std::count(inside.begin(), inside.end(), char(1)));
    if (own_inside == 0)
    {
        weld.kept.push_back(path);
        return weld;
    }
    if (own_inside == inside.size())
    {
        weld.dropped = true;
        return weld;
    }

    // A loop opened by a seam gap is followed across the gap: the gap is one more segment, from
    // the last point back to the first, cut and walked like the others. A path under twice
    // min_length long is not a loop, its ends are near each other only because it is short.
    const double gap = (src.front() - src.back()).cast<double>().norm();
    const bool closed = gap < double(min_length) && path.length() >= 2. * double(min_length);
    if (closed && src.back() != src.front())
    {
        add_segment(nodes, src.back(), src.front(), edges, params);
        classify(nodes, region, islands, inside);
    }
    const Points &pts = nodes.pts;
    const size_t total = inside.size();

    // What is kept of stretch k, as parameters along it: from its start to head[k] and from
    // tail[k] to its end. A stretch outside is kept whole, a stretch inside not at all until a
    // walk reaches it.
    std::vector<double> head(total, 0.);
    std::vector<double> tail(total, 1.);
    BoundingBox inside_box;
    for (size_t k = 0; k < total; ++k)
    {
        if (inside[k])
        {
            inside_box.merge(pts[k]);
            inside_box.merge(pts[k + 1]);
        }
        else
            head[k] = 1.;
    }

    // A point of the path is beside a line of the earlier pass when it is no further from it than
    // half the path's width: the two extrusions then touch.
    const double width = double(min_length);
    const double touch = 0.5 * width;

    // The segments of the lines that come within that distance of the bounding box of the
    // stretches inside.
    const coord_t margin = coord_t(std::ceil(touch));
    Lines line_segments;
    for (const Polyline &line : lines)
        for (size_t i = 1; i < line.points.size(); ++i)
            if (boxes_meet(line.points[i - 1], line.points[i], inside_box.min, inside_box.max, margin))
                line_segments.emplace_back(line.points[i - 1], line.points[i]);

    // The runs of stretches inside, in path order. With a closed path the scan starts where a run
    // starts, so the run that ends the path and the run that starts it are one run.
    size_t start = 0;
    if (closed)
    {
        start = 1;
        while (inside[start] == inside[start - 1])
            ++start;
    }
    for (size_t n = 0; n < total;)
    {
        const size_t first = (start + n) % total;
        size_t count = 1;
        while (n + count < total && inside[(start + n + count) % total] == inside[first])
            ++count;
        if (inside[first])
        {
            // The run has a cut end where it meets a run outside. At an end of an open path it has
            // none.
            const bool head_cut = closed || n > 0;
            const bool tail_cut = closed || n + count < total;
            weld.cut_ends += size_t(head_cut) + size_t(tail_cut);
            double run_length = 0.;
            for (size_t j = 0; j < count; ++j)
            {
                const size_t k = (first + j) % total;
                run_length += (pts[k + 1] - pts[k]).cast<double>().norm();
            }
            // A run no longer than the reach is walked whole from either end, so the two walks see
            // the same lines.
            const bool within_reach = run_length <= double(reach);
            const double walk_reach = within_reach ? std::numeric_limits<double>::infinity() : double(reach);
            Hit from_head;
            if (head_cut)
                from_head = walk_to_line(pts, total, first, count, true, walk_reach, touch, width, line_segments);
            if (head_cut && tail_cut && within_reach && !from_head.found)
            {
                // No point of a run cut at both ends is beside a line: kept whole.
                ++weld.through;
                for (size_t j = 0; j < count; ++j)
                    head[(first + j) % total] = 1.;
            }
            else
            {
                if (head_cut && from_head.found)
                {
                    // Kept from the run's start to where the walk ended.
                    ++weld.joined;
                    for (size_t j = 0; j < from_head.at; ++j)
                        head[(first + j) % total] = 1.;
                    head[(first + from_head.at) % total] = from_head.u;
                }
                else if (head_cut)
                    ++weld.no_line;
                Hit from_tail;
                if (tail_cut)
                    from_tail = walk_to_line(pts, total, first, count, false, walk_reach, touch, width, line_segments);
                if (tail_cut && from_tail.found)
                {
                    // Kept from where the walk ended to the run's end.
                    ++weld.joined;
                    for (size_t j = from_tail.at + 1; j < count; ++j)
                        tail[(first + j) % total] = 0.;
                    tail[(first + from_tail.at) % total] = from_tail.u;
                }
                else if (tail_cut)
                    ++weld.no_line;
            }
        }
        n += count;
    }

    // The path as pieces in order. On a stretch inside, the part kept from the start of its run
    // comes first and the part kept from the end of its run comes last. The two do not overlap.
    // The walk from the start ends on the first point of the run beside a line, or on the first
    // line met after it; the walk from the end on the last point beside a line, or on the last
    // line met before it. A meeting point is beside a line, so each of the first two lies at or
    // before each of the last two, however far either walk reaches. Where the two parts meet,
    // or would reach past each other, the stretch is kept whole, once.
    std::vector<Piece> pieces;
    pieces.reserve(total + 2 * weld.joined);
    bool whole = true;
    for (size_t k = 0; k < total; ++k)
    {
        const Point &a = pts[k];
        const Point &b = pts[k + 1];
        if (head[k] >= tail[k])
        {
            pieces.push_back({a, b, true});
            continue;
        }
        const Point h = point_at(a, b, head[k]);
        const Point t = point_at(a, b, tail[k]);
        if (h != a)
            pieces.push_back({a, h, true});
        if (t != h)
        {
            pieces.push_back({h, t, false});
            whole = false;
        }
        if (b != t)
            pieces.push_back({t, b, true});
    }
    if (whole)
    {
        // Nothing is left out: the path as it is, without the cut points and with its seam gap.
        weld.kept.push_back(path);
        return weld;
    }

    // Each unbroken row of kept pieces is one polyline. A closed path is read from the first row
    // that starts after a piece left out, so a row that passes the seam is not split there and
    // the rows come out in path order.
    size_t first_piece = 0;
    if (closed)
        while (!pieces[first_piece].kept || pieces[(first_piece + pieces.size() - 1) % pieces.size()].kept)
            ++first_piece;
    Polyline row;
    for (size_t n = 0; n < pieces.size(); ++n)
    {
        const Piece &piece = pieces[(first_piece + n) % pieces.size()];
        if (piece.kept)
        {
            if (row.points.empty())
                row.points.push_back(piece.a);
            row.points.push_back(piece.b);
        }
        else
            end_row(row, min_length, weld);
    }
    end_row(row, min_length, weld);
    return weld;
}

size_t anchored_loop_start(const Polyline &path, coord_t min_length, coord_t max_anchor)
{
    const Points &pts = path.points;
    if (pts.size() < 2 || (pts.front() - pts.back()).cast<double>().norm() < double(min_length))
        return 0;
    // The first vertex within a quarter of min_length of the last point decides, whatever follows
    // it: the hook before it and the loop from it on must both be of the right length.
    const double near_last = 0.25 * double(min_length);
    double hook = 0.;
    for (size_t i = 1; i < pts.size(); ++i)
    {
        hook += (pts[i] - pts[i - 1]).cast<double>().norm();
        if ((pts[i] - pts.back()).cast<double>().norm() > near_last)
            continue;
        if (hook > double(max_anchor))
            return 0;
        double loop = 0.;
        for (size_t j = i + 1; j < pts.size(); ++j)
            loop += (pts[j] - pts[j - 1]).cast<double>().norm();
        return loop >= 2. * double(min_length) ? i : 0;
    }
    return 0;
}

namespace
{
// Appends the point unless it repeats the last one.
void push_distinct(Points &pts, const Point &p)
{
    if (pts.empty() || pts.back() != p)
        pts.push_back(p);
}

// Whether the polyline has two distinct points.
bool has_length(const Polyline &polyline)
{
    for (const Point &p : polyline.points)
        if (p != polyline.points.front())
            return true;
    return false;
}

double parts_length(const std::vector<SplicePart> &parts)
{
    double sum = 0.;
    for (const SplicePart &part : parts)
        sum += part.polyline.length();
    return sum;
}

// A stroke while pieces are spliced into the block: its parts, end to end.
struct Stroke
{
    std::vector<SplicePart> parts;
    // The block stroke it replaces in place.
    size_t block = 0;
    double length = 0.;
    BoundingBox box;
};

Stroke make_stroke(std::vector<SplicePart> &&parts, size_t block)
{
    Stroke stroke;
    stroke.parts = std::move(parts);
    stroke.block = block;
    stroke.length = parts_length(stroke.parts);
    for (const SplicePart &part : stroke.parts)
        for (const Point &p : part.polyline.points)
            stroke.box.merge(p);
    return stroke;
}

// Puts the strokes `made` in the place of stroke i, in their order.
void replace_stroke(std::vector<Stroke> &strokes, size_t i, std::vector<Stroke> &&made)
{
    strokes.erase(strokes.begin() + std::ptrdiff_t(i));
    strokes.insert(strokes.begin() + std::ptrdiff_t(i), std::make_move_iterator(made.begin()),
                   std::make_move_iterator(made.end()));
}

// A point of a stroke.
struct StrokePoint
{
    // The part it lies in, and the segment of that part, from its point `seg` to the next.
    size_t part = 0;
    size_t seg = 0;
    // The point, rounded to the grid once.
    Point pt;
    // Its distance from the stroke's start, along the stroke.
    double at = 0.;
};

// The point of the stroke nearest to q, the first such point along the stroke, and its squared
// distance to q. False when the stroke has no segment.
bool nearest_on_stroke(const Stroke &stroke, const Point &q, StrokePoint &nearest, double &dist2)
{
    bool found = false;
    double walked = 0.;
    for (size_t p = 0; p < stroke.parts.size(); ++p)
    {
        const Points &pts = stroke.parts[p].polyline.points;
        for (size_t g = 0; g + 1 < pts.size(); ++g)
        {
            const Vec2d v = (pts[g + 1] - pts[g]).cast<double>();
            const Vec2d w = (q - pts[g]).cast<double>();
            const double v2 = v.squaredNorm();
            const double len = std::sqrt(v2);
            const double t = v2 > 0. ? std::clamp(w.dot(v) / v2, 0., 1.) : 0.;
            const Vec2d off = w - t * v;
            if (!found || off.squaredNorm() < dist2)
            {
                found = true;
                dist2 = off.squaredNorm();
                nearest.part = p;
                nearest.seg = g;
                nearest.pt = point_at(pts[g], pts[g + 1], t);
                nearest.at = walked + t * len;
            }
            walked += len;
        }
    }
    return found;
}

// An end of a piece on the strokes.
struct Joint
{
    // Whether a stroke lies within `join` of the end.
    bool found = false;
    // The nearest stroke, the lower index of two as near, and its point nearest to the end.
    size_t stroke = 0;
    StrokePoint at;
    // That point lies within `join` of the stroke's start or of its end, along the stroke. The
    // joint is then the start or the end itself, the nearer of the two.
    bool at_start = false;
    bool at_end = false;
};

Joint find_joint(const std::vector<Stroke> &strokes, const Point &q, coord_t join)
{
    Joint joint;
    double nearest2 = 0.;
    for (size_t i = 0; i < strokes.size(); ++i)
    {
        // A stroke of no length holds no joint, and neither does one whose box is out of reach.
        const Stroke &stroke = strokes[i];
        if (stroke.length <= 0. || q.x() < stroke.box.min.x() - join || q.x() > stroke.box.max.x() + join ||
            q.y() < stroke.box.min.y() - join || q.y() > stroke.box.max.y() + join)
            continue;
        StrokePoint at;
        double dist2 = 0.;
        if (nearest_on_stroke(stroke, q, at, dist2) && (!joint.found || dist2 < nearest2))
        {
            joint.found = true;
            joint.stroke = i;
            joint.at = at;
            nearest2 = dist2;
        }
    }
    joint.found = joint.found && nearest2 <= double(join) * double(join);
    if (joint.found)
    {
        const double to_start = joint.at.at;
        const double to_end = strokes[joint.stroke].length - joint.at.at;
        if (std::min(to_start, to_end) <= double(join))
        {
            joint.at_start = to_start <= to_end;
            joint.at_end = !joint.at_start;
        }
    }
    return joint;
}

// The parts of a stroke from one of its points to another, in order. A null point stands for the
// stroke's start or its end. A cut part keeps the origin of the part it was cut from and starts or
// ends with the point it was cut at. A part with fewer than two distinct points is left out.
std::vector<SplicePart> stroke_run(const Stroke &stroke, const StrokePoint *from, const StrokePoint *to)
{
    std::vector<SplicePart> run;
    for (size_t p = from != nullptr ? from->part : 0; p < stroke.parts.size() && (to == nullptr || p <= to->part); ++p)
    {
        const SplicePart &source = stroke.parts[p];
        const Points &pts = source.polyline.points;
        SplicePart part;
        part.from_block = source.from_block;
        part.index = source.index;
        part.sub = source.sub;
        Points &out = part.polyline.points;
        size_t begin = 0;
        size_t end = pts.size();
        if (from != nullptr && p == from->part)
        {
            out.push_back(from->pt);
            begin = from->seg + 1;
        }
        if (to != nullptr && p == to->part)
            end = std::min(end, to->seg + 1);
        for (size_t v = begin; v < end; ++v)
            push_distinct(out, pts[v]);
        if (to != nullptr && p == to->part)
            push_distinct(out, to->pt);
        if (out.size() >= 2)
            run.push_back(std::move(part));
    }
    return run;
}

// The same parts printed the other way round.
std::vector<SplicePart> reversed_parts(std::vector<SplicePart> parts)
{
    std::reverse(parts.begin(), parts.end());
    for (SplicePart &part : parts)
        part.polyline.reverse();
    return parts;
}

// A piece as a part of a stroke, in the direction it is printed: backwards, or as it was given.
// It starts on `first` and ends on `last` where those are given: a joint that is not the piece's
// own end point is added to it, so that the part meets its neighbours point for point.
SplicePart piece_part(size_t index, const Polyline &piece, bool backwards, const Point *first, const Point *last)
{
    SplicePart part;
    part.from_block = false;
    part.index = index;
    Points &pts = part.polyline.points;
    if (first != nullptr)
        pts.push_back(*first);
    const size_t count = piece.points.size();
    for (size_t i = 0; i < count; ++i)
        push_distinct(pts, piece.points[backwards ? count - 1 - i : i]);
    if (last != nullptr)
        push_distinct(pts, *last);
    return part;
}

// The stroke with a piece added at its end, or before its start, and no split. `backwards` gives
// the piece the direction that runs on from the stroke's end, or towards the stroke's start.
void add_at_end(std::vector<Stroke> &strokes, size_t i, bool at_start, size_t index, const Polyline &piece,
                bool backwards)
{
    std::vector<SplicePart> parts = stroke_run(strokes[i], nullptr, nullptr);
    if (at_start)
    {
        const Point start = parts.front().polyline.points.front();
        parts.insert(parts.begin(), piece_part(index, piece, backwards, nullptr, &start));
    }
    else
    {
        const Point end = parts.back().polyline.points.back();
        parts.push_back(piece_part(index, piece, backwards, &end, nullptr));
    }
    std::vector<Stroke> made;
    made.push_back(make_stroke(std::move(parts), strokes[i].block));
    replace_stroke(strokes, i, std::move(made));
}

// A piece on one stroke between the joints a and b, a before b and neither at an end of the
// stroke: the stroke runs to a, round the piece and on from b. The run between the joints is
// dropped when it is edge link only, else it becomes a stroke of its own right after.
void splice_between(std::vector<Stroke> &strokes, size_t i, const StrokePoint &a, const StrokePoint &b, size_t index,
                    const Polyline &piece, bool backwards, coord_t join, coord_t min_stroke, BlockSplice &splice)
{
    const size_t block = strokes[i].block;
    std::vector<SplicePart> parts = stroke_run(strokes[i], nullptr, &a);
    parts.push_back(piece_part(index, piece, backwards, &a.pt, &b.pt));
    append(parts, stroke_run(strokes[i], &b, nullptr));
    std::vector<SplicePart> replaced = stroke_run(strokes[i], &a, &b);
    std::vector<Stroke> made;
    made.push_back(make_stroke(std::move(parts), block));
    if (!replaced.empty())
    {
        // Edge link only: in one part, which is the block's, no longer than the piece, close to
        // the straight line between the joints, and at most min_stroke long. A straight run
        // longer than that is a line of the block and stays an extrusion.
        const double replaced_length = parts_length(replaced);
        const double straight = (b.pt - a.pt).cast<double>().norm();
        if (replaced.size() == 1 && replaced.front().from_block && replaced_length <= piece.length() &&
            replaced_length <= 1.6 * straight + double(join) && replaced_length <= double(min_stroke))
            splice.edge_dropped += coord_t(std::round(replaced_length));
        else
        {
            made.push_back(make_stroke(std::move(replaced), block));
            ++splice.kept_apart;
        }
    }
    ++splice.spliced;
    replace_stroke(strokes, i, std::move(made));
}

// A piece nested in the piece that is being placed.
struct Nested
{
    size_t piece = 0;
    // It is printed from b2 to a2: whether that is against the direction it was given in.
    bool backwards = false;
    StrokePoint a2;
    StrokePoint b2;
};

// Whether p and q are no further apart than `reach`.
bool close_to(const Point &p, const Point &q, double reach)
{
    return (p - q).cast<double>().squaredNorm() <= reach * reach;
}

// Looks for a piece nested in the one being placed on stroke i between a and b: the first piece
// not placed yet, in the order pieces are taken, with both ends on that stroke at joints a2 before
// b2, a2 no more than `join` before a and `nest` after it, b2 no more than `nest` before b and
// `join` after it. The joints come back moved into [a, b]. The stroke from a to a2 is left
// unprinted beside a nested piece, so a piece is not nested where that run holds a part of a
// piece.
bool find_nested(const std::vector<Stroke> &strokes, const Polylines &pieces, const std::vector<size_t> &order,
                 size_t taken, const std::vector<char> &placed, size_t i, const StrokePoint &a, const StrokePoint &b,
                 coord_t join, coord_t nest, Nested &nested)
{
    // An end of a nested piece lies within `join` of its joint, and that joint lies no more than
    // `nest` or `join` from a or from b along the stroke, so no more than that in a straight line.
    // One end therefore lies within nest + 2 * join of a and the other of b; one unit more covers
    // the rounding of a and b to the grid. A piece with an end further away cannot be nested, and
    // its joints are not looked up.
    const double reach = double(nest) + 2. * double(join) + 1.;
    for (size_t n = taken + 1; n < order.size(); ++n)
    {
        const size_t m = order[n];
        if (placed[m] || !has_length(pieces[m]))
            continue;
        const Point &front = pieces[m].points.front();
        const Point &back = pieces[m].points.back();
        if (!(close_to(front, a.pt, reach) && close_to(back, b.pt, reach)) &&
            !(close_to(front, b.pt, reach) && close_to(back, a.pt, reach)))
            continue;
        const Joint first = find_joint(strokes, front, join);
        const Joint last = find_joint(strokes, back, join);
        if (!first.found || !last.found || first.stroke != i || last.stroke != i)
            continue;
        const bool forward = first.at.at <= last.at.at;
        StrokePoint a2 = forward ? first.at : last.at;
        StrokePoint b2 = forward ? last.at : first.at;
        if (a2.at < a.at - double(join) || a2.at > a.at + double(nest) || b2.at < b.at - double(nest) ||
            b2.at > b.at + double(join))
            continue;
        if (a2.at < a.at)
            a2 = a;
        else if (a2.at > b.at)
            a2 = b;
        if (b2.at > b.at)
            b2 = b;
        else if (b2.at < a.at)
            b2 = a;
        bool block_only = true;
        for (const SplicePart &part : stroke_run(strokes[i], &a, &a2))
            block_only = block_only && part.from_block;
        if (!block_only)
            continue;
        nested.piece = m;
        nested.backwards = forward;
        nested.a2 = a2;
        nested.b2 = b2;
        return true;
    }
    return false;
}

// An outer piece from a to b on one stroke with an inner piece nested in it between a2 and b2:
// the stroke runs to a, round the outer piece to b, back along itself to b2, round the inner piece
// to a2 and on along itself to b2, where it ends. What follows b is a second stroke. The stroke
// from a to a2 is not printed.
void splice_nested(std::vector<Stroke> &strokes, size_t i, const StrokePoint &a, const StrokePoint &b,
                   const StrokePoint &a2, const StrokePoint &b2, SplicePart &&outer, SplicePart &&inner,
                   BlockSplice &splice)
{
    const size_t block = strokes[i].block;
    std::vector<SplicePart> parts = stroke_run(strokes[i], nullptr, &a);
    parts.push_back(std::move(outer));
    append(parts, reversed_parts(stroke_run(strokes[i], &b2, &b)));
    parts.push_back(std::move(inner));
    append(parts, stroke_run(strokes[i], &a2, &b2));
    std::vector<Stroke> made;
    made.push_back(make_stroke(std::move(parts), block));
    std::vector<SplicePart> rest = stroke_run(strokes[i], &b, nullptr);
    if (!rest.empty())
        made.push_back(make_stroke(std::move(rest), block));
    splice.edge_dropped += coord_t(std::round(parts_length(stroke_run(strokes[i], &a, &a2))));
    splice.spliced += 2;
    ++splice.nested;
    replace_stroke(strokes, i, std::move(made));
}

// How one way of adding a piece at a cut is rated.
struct Rating
{
    // The stroke that holds the piece holds a part of the block too. A way that does not is not
    // used.
    bool holds = false;
    // How many of the extrusions the way leaves are shorter than min_stroke.
    int shorts = 0;
    // The length of the stroke that holds the piece.
    double stroke = 0.;
};

// Whether a remainder, what a cut leaves of a stroke beside the stroke that holds the piece, is
// printed as a stroke of its own. One that holds a part of a piece always is: that part prints
// nowhere else. One of block parts only is not when it is shorter than half of `nest`.
bool remainder_printed(const std::vector<SplicePart> &remainder, double length, coord_t nest)
{
    if (length >= 0.5 * double(nest))
        return true;
    for (const SplicePart &part : remainder)
        if (!part.from_block)
            return true;
    return false;
}

// Counts an extrusion of this length when it is shorter than min_stroke. A length of 0 is no
// extrusion, and neither is a remainder that is not printed. `remainder` holds the parts of an
// extrusion that is a remainder and is null for any other.
void rate_extrusion(Rating &rating, double length, const std::vector<SplicePart> *remainder, coord_t nest,
                    coord_t min_stroke)
{
    if (length > 0. && length < double(min_stroke) &&
        (remainder == nullptr || remainder_printed(*remainder, length, nest)))
        ++rating.shorts;
}

// Whether the first of two ways is the one to use: the way that holds, then the way that leaves
// fewer extrusions shorter than min_stroke, then the way with the longer stroke, then the first.
bool first_way(const Rating &first, const Rating &second)
{
    if (first.holds != second.holds)
        return first.holds;
    if (first.shorts != second.shorts)
        return first.shorts < second.shorts;
    return first.stroke >= second.stroke;
}

// Puts a remainder behind the strokes `made` as a stroke of its own when it is printed. One that
// is not printed is counted in edge_dropped.
void add_remainder(std::vector<Stroke> &made, std::vector<SplicePart> &&remainder, size_t block, coord_t nest,
                   BlockSplice &splice)
{
    if (remainder.empty())
        return;
    const double length = parts_length(remainder);
    if (remainder_printed(remainder, length, nest))
        made.push_back(make_stroke(std::move(remainder), block));
    else
        splice.edge_dropped += coord_t(std::round(length));
}

// A piece joined at one end, which is its last point when `joined_last`. A joint at an end of the
// stroke adds the piece there. Any other joint splits the stroke, and the piece is added one of
// two ways: behind what lies before the joint, running on from it, or before what lies after the
// joint, running towards it. The second is what lies after the joint, reversed, and then the
// piece, stored the other way round: a stroke is printed in either direction, so these two are
// all the ways there are. first_way() chooses, and the other half is the remainder. False when
// the piece is left: the stroke has no part on either side of the joint.
bool add_tail(std::vector<Stroke> &strokes, const Joint &joint, size_t index, const Polyline &piece, bool joined_last,
              coord_t nest, coord_t min_stroke, BlockSplice &splice)
{
    const size_t i = joint.stroke;
    if (joint.at_start || joint.at_end)
    {
        add_at_end(strokes, i, joint.at_start, index, piece, joint.at_start ? !joined_last : joined_last);
        ++splice.tailed;
        return true;
    }
    std::vector<SplicePart> head = stroke_run(strokes[i], nullptr, &joint.at);
    std::vector<SplicePart> tail = stroke_run(strokes[i], &joint.at, nullptr);
    if (head.empty() && tail.empty())
        return false;
    SplicePart away = piece_part(index, piece, joined_last, &joint.at.pt, nullptr);
    SplicePart towards = piece_part(index, piece, !joined_last, nullptr, &joint.at.pt);
    const double head_length = parts_length(head);
    const double tail_length = parts_length(tail);
    Rating after_head;
    after_head.holds = !head.empty();
    after_head.stroke = head_length + away.polyline.length();
    rate_extrusion(after_head, after_head.stroke, nullptr, nest, min_stroke);
    rate_extrusion(after_head, tail_length, &tail, nest, min_stroke);
    Rating before_tail;
    before_tail.holds = !tail.empty();
    before_tail.stroke = towards.polyline.length() + tail_length;
    rate_extrusion(before_tail, before_tail.stroke, nullptr, nest, min_stroke);
    rate_extrusion(before_tail, head_length, &head, nest, min_stroke);
    const size_t block = strokes[i].block;
    std::vector<Stroke> made;
    if (first_way(after_head, before_tail))
    {
        head.push_back(std::move(away));
        made.push_back(make_stroke(std::move(head), block));
        add_remainder(made, std::move(tail), block, nest, splice);
    }
    else
    {
        tail.insert(tail.begin(), std::move(towards));
        made.push_back(make_stroke(std::move(tail), block));
        add_remainder(made, std::move(head), block, nest, splice);
    }
    ++splice.tailed;
    replace_stroke(strokes, i, std::move(made));
    return true;
}

// A stroke cut at a joint: what lies before the joint and what lies after it, and the point the
// two meet on. A joint at an end of the stroke is not `mid`: it leaves one side empty and the
// whole stroke on the other.
struct CutStroke
{
    std::vector<SplicePart> head;
    std::vector<SplicePart> tail;
    Point at;
    bool mid = false;
    // An end of a piece not placed yet is joined to what lies before the joint, or after it.
    bool head_awaited = false;
    bool tail_awaited = false;
};

CutStroke cut_stroke(const Stroke &stroke, const Joint &joint)
{
    CutStroke cut;
    cut.mid = !joint.at_start && !joint.at_end;
    if (!joint.at_start)
        cut.head = stroke_run(stroke, nullptr, joint.at_end ? nullptr : &joint.at);
    if (!joint.at_end)
        cut.tail = stroke_run(stroke, joint.at_start ? nullptr : &joint.at, nullptr);
    if (!cut.head.empty())
        cut.at = cut.head.back().polyline.points.back();
    else if (!cut.tail.empty())
        cut.at = cut.tail.front().polyline.points.front();
    return cut;
}

// The bounding box of the points of these parts. Not defined when there are none.
BoundingBox parts_box(const std::vector<SplicePart> &parts)
{
    BoundingBox box;
    for (const SplicePart &part : parts)
        for (const Point &p : part.polyline.points)
            box.merge(p);
    return box;
}

// Whether q lies within `reach` of the bounding box. Nothing lies near a box that is not defined.
bool near_box(const BoundingBox &box, const Point &q, coord_t reach)
{
    return box.defined && q.x() >= box.min.x() - reach && q.x() <= box.max.x() + reach &&
           q.y() >= box.min.y() - reach && q.y() <= box.max.y() + reach;
}

// Notes that an end of a piece not placed yet has its joint `end` on a stroke cut at `cut`: before
// the cut or after it. A joint on the cut itself is on neither side.
void note_awaited(CutStroke &stroke, const Joint &cut, const Joint &end)
{
    if (cut.at_end || (!cut.at_start && end.at.at < cut.at.at))
        stroke.head_awaited = true;
    else if (cut.at_start || end.at.at > cut.at.at)
        stroke.tail_awaited = true;
}

// Marks the sides of P and Q, cut at `first` and `last`, that an end of a piece not placed yet is
// joined to. That piece is added to the side it ends on.
void mark_awaited(const std::vector<Stroke> &strokes, const Polylines &pieces, const std::vector<size_t> &order,
                  size_t taken, const std::vector<char> &placed, coord_t join, const Joint &first, CutStroke &p,
                  const Joint &last, CutStroke &q)
{
    // The boxes of the four sides, each of its own points. An end joined to a side lies within
    // `join` of a point of that side. Next to the cut that point may lie up to half a unit outside
    // the side's box, which holds the cut point rounded to the grid; coordinates are whole
    // numbers, so the end lies within `join` of the box all the same. An end near none of the
    // four boxes is joined to no side, and its joint is not looked up.
    const BoundingBox sides[] = {parts_box(p.head), parts_box(p.tail), parts_box(q.head), parts_box(q.tail)};
    for (size_t n = taken + 1; n < order.size(); ++n)
    {
        const size_t m = order[n];
        if (placed[m] || !has_length(pieces[m]))
            continue;
        for (const Point *end : {&pieces[m].points.front(), &pieces[m].points.back()})
        {
            bool near_side = false;
            for (const BoundingBox &side : sides)
                near_side = near_side || near_box(side, *end, join);
            if (!near_side)
                continue;
            const Joint joint = find_joint(strokes, *end, join);
            if (joint.found && joint.stroke == first.stroke)
                note_awaited(p, first, joint);
            else if (joint.found && joint.stroke == last.stroke)
                note_awaited(q, last, joint);
        }
    }
}

// One way of adding a piece between two cut strokes: one side of the leading stroke running
// towards its joint, the piece, and one side of the other stroke running away from its joint. A
// stroke is printed in either direction, so a side may be taken reversed: the same parts in
// reverse order, each reversed.
struct BridgeWay
{
    // The leading stroke is the one the piece ends on, and the piece is printed backwards.
    bool backwards = false;
    // The leading stroke gives what lies after its joint, reversed, not what lies before it.
    bool lead_reversed = false;
    // The other stroke gives what lies before its joint, reversed, not what lies after it.
    bool follow_reversed = false;
};

// The ways of adding a piece between P, the stroke it starts on, and Q, the stroke it ends on, in
// the order that decides between ways rated alike:
//  1. P up to its joint, the piece, Q from its joint on;
//  2. Q up to its joint, the piece backwards, P from its joint on;
//  3. P up to its joint, the piece, what Q has before its joint reversed;
//  4. what P has after its joint reversed, the piece, Q from its joint on.
// A way and its mirror image, the whole stroke reversed, are one way, so these are all. Only a
// stroke cut in its middle gives a side reversed. Where the stroke that 3 or 4 reverses has its
// joint at an end, the way is its mirror image, which reverses the side of the other stroke: Q
// up to its joint, the piece backwards, what P has before its joint reversed; or what Q has after
// its joint reversed, the piece backwards, P from its joint on. 3 and 4 need both their sides
// and one stroke cut in its middle.
std::vector<BridgeWay> bridge_ways(const CutStroke &p, const CutStroke &q)
{
    std::vector<BridgeWay> ways{{false, false, false}, {true, false, false}};
    if (!p.head.empty() && !q.head.empty() && (p.mid || q.mid))
        ways.push_back({!q.mid, false, true});
    if (!p.tail.empty() && !q.tail.empty() && (p.mid || q.mid))
        ways.push_back({!p.mid, true, false});
    return ways;
}

// Rates a way of adding a piece between the cut strokes P, which leads, and Q. The side of P the
// way leaves is a remainder where the stroke holds the other side of P; where it holds nothing of
// P, that is P left as it is, an extrusion of this way all the same. Likewise for Q. A side that
// is left and awaited is not rated: the piece that ends on it is added to it.
Rating rate_bridge(const CutStroke &p, const CutStroke &q, const Polyline &piece, const BridgeWay &way, coord_t nest,
                   coord_t min_stroke)
{
    const std::vector<SplicePart> &lead = way.lead_reversed ? p.tail : p.head;
    const std::vector<SplicePart> &follow = way.follow_reversed ? q.head : q.tail;
    const std::vector<SplicePart> &p_rest = way.lead_reversed ? p.head : p.tail;
    const std::vector<SplicePart> &q_rest = way.follow_reversed ? q.tail : q.head;
    const bool from_p = !lead.empty();
    const bool into_q = !follow.empty();
    const SplicePart part = piece_part(0, piece, way.backwards, from_p ? &p.at : nullptr, into_q ? &q.at : nullptr);
    Rating rating;
    rating.holds = from_p || into_q;
    rating.stroke = parts_length(lead) + part.polyline.length() + parts_length(follow);
    rate_extrusion(rating, rating.stroke, nullptr, nest, min_stroke);
    if (!(way.lead_reversed ? p.head_awaited : p.tail_awaited))
        rate_extrusion(rating, parts_length(p_rest), from_p ? &p_rest : nullptr, nest, min_stroke);
    if (!(way.follow_reversed ? q.tail_awaited : q.head_awaited))
        rate_extrusion(rating, parts_length(q_rest), into_q ? &q_rest : nullptr, nest, min_stroke);
    return rating;
}

// Adds a piece between the cut strokes P, which leads, and Q: one stroke of the side of P the way
// takes, the piece, and the side of Q it takes. It takes the place of P, with the remainder of P,
// its other side, right behind it; the remainder of Q, its other side, takes the place of Q. A
// remainder is stored as it was, and one that is not printed leaves no stroke. When the joint on
// P is the start of P, nothing of P is in the stroke: P stays as it is and the stroke takes the
// place of Q. A stroke whose joint is its end, on the side the piece leaves it unused, stays as
// it is too.
void bridge(std::vector<Stroke> &strokes, size_t ip, CutStroke &&p, size_t iq, CutStroke &&q, size_t index,
            const Polyline &piece, const BridgeWay &way, coord_t nest, BlockSplice &splice)
{
    std::vector<SplicePart> parts = std::move(way.lead_reversed ? p.tail : p.head);
    std::vector<SplicePart> follow = std::move(way.follow_reversed ? q.head : q.tail);
    std::vector<SplicePart> &p_rest = way.lead_reversed ? p.head : p.tail;
    std::vector<SplicePart> &q_rest = way.follow_reversed ? q.tail : q.head;
    if (way.lead_reversed)
        parts = reversed_parts(std::move(parts));
    if (way.follow_reversed)
        follow = reversed_parts(std::move(follow));
    const bool from_p = !parts.empty();
    const bool into_q = !follow.empty();
    const size_t block_p = strokes[ip].block;
    const size_t block_q = strokes[iq].block;
    parts.push_back(piece_part(index, piece, way.backwards, from_p ? &p.at : nullptr, into_q ? &q.at : nullptr));
    append(parts, std::move(follow));
    std::vector<Stroke> at_p;
    std::vector<Stroke> at_q;
    if (from_p)
    {
        at_p.push_back(make_stroke(std::move(parts), block_p));
        if (p.mid)
            add_remainder(at_p, std::move(p_rest), block_p, nest, splice);
    }
    else
        at_q.push_back(make_stroke(std::move(parts), block_q));
    // Q is replaced only where the stroke runs into it.
    if (q.mid && into_q)
        add_remainder(at_q, std::move(q_rest), block_q, nest, splice);
    // The higher index first, so the lower one still names its stroke.
    if (ip < iq && into_q)
        replace_stroke(strokes, iq, std::move(at_q));
    if (from_p)
        replace_stroke(strokes, ip, std::move(at_p));
    if (ip > iq && into_q)
        replace_stroke(strokes, iq, std::move(at_q));
    if (from_p && into_q)
        ++splice.bridged;
    else
        ++splice.tailed;
}
} // namespace

BlockSplice splice_into_block(const std::vector<Polylines> &block, const Polylines &pieces, coord_t join, coord_t nest,
                              coord_t min_stroke)
{
    // The strokes start as the block's, their parts as they were given.
    std::vector<Stroke> strokes;
    strokes.reserve(block.size());
    for (size_t i = 0; i < block.size(); ++i)
    {
        std::vector<SplicePart> parts(block[i].size());
        for (size_t j = 0; j < parts.size(); ++j)
        {
            parts[j].index = i;
            parts[j].sub = j;
            parts[j].polyline = block[i][j];
        }
        strokes.push_back(make_stroke(std::move(parts), i));
    }

    // Longest piece first, the lower index first of two as long.
    std::vector<double> lengths(pieces.size());
    std::vector<size_t> order(pieces.size());
    for (size_t k = 0; k < pieces.size(); ++k)
    {
        lengths[k] = pieces[k].length();
        order[k] = k;
    }
    std::stable_sort(order.begin(), order.end(), [&lengths](size_t a, size_t b) { return lengths[a] > lengths[b]; });

    BlockSplice splice;
    std::vector<char> placed(pieces.size(), 0);
    for (size_t n = 0; n < order.size(); ++n)
    {
        const size_t k = order[n];
        const Polyline &piece = pieces[k];
        if (placed[k] || !has_length(piece))
            continue;
        const Joint first = find_joint(strokes, piece.points.front(), join);
        const Joint last = find_joint(strokes, piece.points.back(), join);
        if (first.found && last.found && first.stroke == last.stroke)
        {
            // Both ends on one stroke. a is the joint that comes first along it, and the piece is
            // printed from a to b.
            const bool backwards = last.at.at < first.at.at;
            const Joint &a = backwards ? last : first;
            const Joint &b = backwards ? first : last;
            Nested inner;
            if (b.at_end || a.at_start)
            {
                // A joint at an end of the stroke: the piece is added there, running from its
                // end at b to its end at a, and the stroke is not split.
                add_at_end(strokes, a.stroke, !b.at_end, k, piece, !backwards);
                ++splice.tailed;
            }
            else if (find_nested(strokes, pieces, order, n, placed, a.stroke, a.at, b.at, join, nest, inner))
            {
                splice_nested(strokes, a.stroke, a.at, b.at, inner.a2, inner.b2,
                              piece_part(k, piece, backwards, &a.at.pt, &b.at.pt),
                              piece_part(inner.piece, pieces[inner.piece], inner.backwards, &inner.b2.pt, &inner.a2.pt),
                              splice);
                placed[inner.piece] = 1;
            }
            else
                splice_between(strokes, a.stroke, a.at, b.at, k, piece, backwards, join, min_stroke, splice);
            placed[k] = 1;
        }
        else if (first.found && last.found)
        {
            // Ends on two strokes, P the one the piece starts on and Q the one it ends on. Of the
            // ways of bridge_ways() the one first_way() puts first is used, the earlier of two it
            // rates alike. A way that leads with Q prints the piece backwards. One of the ways
            // always holds for strokes that have a length: the piece is left only when none does.
            CutStroke p = cut_stroke(strokes[first.stroke], first);
            CutStroke q = cut_stroke(strokes[last.stroke], last);
            mark_awaited(strokes, pieces, order, n, placed, join, first, p, last, q);
            const std::vector<BridgeWay> ways = bridge_ways(p, q);
            BridgeWay way = ways.front();
            Rating rating = rate_bridge(p, q, piece, way, nest, min_stroke);
            for (size_t w = 1; w < ways.size(); ++w)
            {
                const BridgeWay &other = ways[w];
                const Rating rated = rate_bridge(other.backwards ? q : p, other.backwards ? p : q, piece, other, nest,
                                                 min_stroke);
                if (!first_way(rating, rated))
                {
                    way = other;
                    rating = rated;
                }
            }
            if (rating.holds)
            {
                if (way.backwards)
                    bridge(strokes, last.stroke, std::move(q), first.stroke, std::move(p), k, piece, way, nest, splice);
                else
                    bridge(strokes, first.stroke, std::move(p), last.stroke, std::move(q), k, piece, way, nest, splice);
                placed[k] = 1;
            }
        }
        else if (first.found || last.found)
            placed[k] = add_tail(strokes, first.found ? first : last, k, piece, last.found, nest, min_stroke, splice);
    }

    splice.strokes.reserve(strokes.size());
    splice.stroke_of_block.reserve(strokes.size());
    for (Stroke &stroke : strokes)
    {
        splice.strokes.push_back(std::move(stroke.parts));
        splice.stroke_of_block.push_back(stroke.block);
    }
    for (size_t k = 0; k < pieces.size(); ++k)
        if (!placed[k])
            splice.left.push_back(k);
    return splice;
}

} // namespace Luminary::FFFSupport
