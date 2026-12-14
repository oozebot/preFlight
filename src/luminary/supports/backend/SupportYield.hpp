///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <vector>

#include "luminary/core/Prelude.hpp"
#include "luminary/geometry/contours/ExPolygon.hpp"
#include "luminary/geometry/contours/Polygon.hpp"
#include "luminary/geometry/contours/Polyline.hpp"
#include "luminary/geometry/primitives/Point.hpp"

namespace Luminary::FFFSupport
{

// What a later support pass is cut by on a layer of an earlier pass: the earlier islands without
// their sparse base. The sparse base prints as spaced lines, so a later pass may print through
// it; contacts, interfaces and everything else of the earlier layer still exclude the later
// pass. The sparse base is grown by `fuse` first, so the margin by which the islands were grown
// when they were unioned leaves no ring around it. With no sparse base the islands come back as
// they are.
Polygons support_exclusion(const ExPolygons &islands, const ExPolygons &sparse_base, coord_t fuse);

// The region an earlier layer gives up to later passes: `later` (their islands over its z span)
// without the part the earlier layer keeps, which is support_exclusion() of it. Empty when the
// earlier layer has no sparse base or the later passes print nothing there.
ExPolygons sparse_base_claim(const ExPolygons &islands, const ExPolygons &sparse_base, const Polygons &later,
                             coord_t fuse);

// How far a path of a later support pass is followed into the region an earlier pass prints, to
// end it on or beside one of the earlier pass's lines. Shorter: more cut ends stay at the outline
// with no line near them. Longer: a path may run further into the region before it comes to a
// line. Where a line is close it changes nothing, the walk stops at the first one. Safe range 1
// to 6 mm.
inline constexpr double support_weld_reach_mm = 3.0;
inline constexpr coord_t support_weld_reach = scaled<coord_t>(support_weld_reach_mm);

// What weld_path_to_block() keeps of a path, and how its cut ends came out. Each cut end is counted
// once in cut_ends and is one of: joined, no_line, or one of the two ends of a through run.
struct BlockWeld
{
    Polylines kept;       // in the order and direction they lie along the path
    size_t cut_ends = 0;  // points where the path was cut at the region's outline
    size_t joined = 0;    // cut ends that ran on to a line or stopped beside one
    size_t through = 0;   // runs through the region kept whole
    size_t no_line = 0;   // cut ends left at the outline
    size_t slivers = 0;   // kept pieces left out for being shorter than min_length
    bool dropped = false; // the path lay wholly inside the region
};

// Cuts a path of a later support pass at the outline of `region`, the area an earlier pass prints
// on the same layer, and ends the cut path on or beside the earlier pass's `lines`. min_length is
// the path's width. A point of the path is beside a line when it is no further from it than half
// of min_length: the two extrusions then touch.
//  - What lies outside the region is kept. A stretch along the outline counts as inside.
//  - Where a run inside meets a run outside the path has a cut end. From a cut end the run inside
//    is followed over at most `reach`, to the first point that is beside a line. When the run
//    crosses a line no more than min_length further on, it is kept up to that crossing and ends on
//    the line. Otherwise it is kept up to the point where it came beside the line and no further,
//    so nothing is kept along a line the run does not cross. Either way the cut end is joined. A
//    cut end that is beside a line already, with no crossing that near, stays where it was cut.
//  - A run with no point beside a line that is no longer than `reach` and is cut at both ends is
//    kept whole (through): that part of the region holds no line. A cut end whose walk comes
//    beside no line otherwise keeps nothing of the run (no_line). An end of the path itself is not
//    a cut end and nothing is kept from it.
//  - A kept part of a run inside and the run outside it continues are one polyline. Two kept
//    parts of one run that end on the same point are one polyline through it.
//  - A path whose ends are closer than min_length, and which is at least twice min_length long,
//    is a loop opened by a seam gap. Where such a path is cut it is followed across the gap as
//    along one more segment, so a kept piece that passes the seam is one polyline. The gap alone
//    never makes a path cut.
//  - A kept piece shorter than min_length is left out (slivers).
// The kept polylines are ordered by where they start along the path; of a loop, the one that
// passes the seam comes last.
// A path with nothing inside the region comes back as the one kept polyline, point for point,
// with every count zero. So does a path of which nothing is removed, with its counts and its
// seam gap. A path with nothing outside is dropped: nothing is kept and every count is zero.
// The result depends on the arguments only.
BlockWeld weld_path_to_block(const Polyline &path, const ExPolygons &region, const Polylines &lines, coord_t reach,
                             coord_t min_length);

// Where the loop of an anchored wall loop begins: the index of its first vertex, or 0 when the
// path is not one. An anchored loop is an open path that starts with a hook and then runs the
// loop, ending on the loop's first vertex. The index is not 0 only when all of these hold:
//  - the path's ends are not closer than min_length: a path with closer ends is a plain loop
//    opened by its seam gap;
//  - the vertex is the first one in path order within a quarter of min_length of the last point;
//  - the path before that vertex, the hook, is no longer than max_anchor;
//  - the path from that vertex on, the loop, is at least twice min_length long.
size_t anchored_loop_start(const Polyline &path, coord_t min_length, coord_t max_anchor);

// A part of a stroke that splice_into_block() returns.
struct SplicePart
{
    bool from_block = true; // a part of a block stroke, or of a piece
    size_t index = 0;       // which block stroke or which piece
    size_t sub = 0;         // for a block part: which part of that input stroke it lies in
    Polyline polyline;      // in the direction it is printed
};

// What splice_into_block() makes of the block's strokes and of the pieces.
struct BlockSplice
{
    // What the block paths become: each stroke is printed without a stop, its parts end to end
    // (the first point of a part is the last point of the part before it).
    std::vector<std::vector<SplicePart>> strokes;
    // For every stroke, the block path it replaces in place. The strokes of one block path are
    // consecutive. A block path whose parts all went into strokes of other block paths, or are
    // not printed, has none.
    std::vector<size_t> stroke_of_block;
    // Pieces not spliced, ascending.
    std::vector<size_t> left;
    // Pieces spliced into one block path, both ends on it and neither at an end of it.
    size_t spliced = 0;
    // Of them, pieces printed on the way back inside another piece.
    size_t nested = 0;
    // Pieces that join two block paths into one stroke.
    size_t bridged = 0;
    // Pieces added to a block path at one joint: at a split of the path, or at an end of it.
    size_t tailed = 0;
    // Replaced parts that became strokes of their own.
    size_t kept_apart = 0;
    // Length of block path that is not printed: the run a piece replaced, the run left beside a
    // nested piece, and a remainder of block parts only that is shorter than half of `nest`.
    coord_t edge_dropped = 0;
};

// Splices pieces of a later pass's cut wall loops into the strokes of the earlier pass's block,
// so that a stroke runs along the block's path to a joint, round the piece, and on.
// block: every stroke of the earlier layer as its parts, end to end (a plain path is one part).
// Joints, lengths and cuts are taken on a stroke as a whole; a part that is cut comes back as
// parts with its `index` and `sub`. An end of a piece is joined to a stroke when it lies within
// `join` of it; the joint is the nearest point of the nearest stroke, the lower index of two as
// near, and a joint within `join` of an end of the stroke, along it, is that end. Pieces are
// taken longest first, the lower index first of two as long. Joints and lengths are taken on
// what the strokes are when the piece is placed, parts of earlier pieces included.
//  - Both ends on one stroke P, neither at an end of it, joints a before b: P becomes one stroke
//    P[..a], the piece from a to b, P[b..]. The run P[a..b] the piece replaces is dropped and
//    counted in edge_dropped when it is edge link only: it lies in one part that is the block's,
//    it is no longer than the piece, it is no longer than 1.6 times the straight distance between
//    the joints plus `join`, and it is at most min_stroke long. Otherwise it becomes a stroke of
//    its own, placed right after (kept_apart): a straight run longer than min_stroke is a line of
//    the block.
//  - A piece not placed yet is nested in that piece when both its ends are on P at joints a2
//    before b2 with a - join <= a2 <= a + nest and b - nest <= b2 <= b + join, both then moved
//    into [a, b], and P[a..a2] holds no part of a piece; the first such piece in the order pieces
//    are taken is used. Then P becomes the stroke P[..a], the outer piece a to b, P[b2..b]
//    backwards, the inner piece b2 to a2, P[a2..b2]; and P[b..] is a second stroke. P[a..a2] is
//    not printed and is counted in edge_dropped. Both pieces count as spliced, the inner one as
//    nested too.
//  - Both ends on one stroke with a joint at an end of it: the piece is added at that end and the
//    stroke is not split. At the stroke's end it runs on from there; at its start the stroke
//    begins with the piece running towards it (tailed).
//  - Ends on two strokes, P the one the piece starts on and Q the one it ends on, joints a and
//    b. A stroke is printed in either direction, so a side of a stroke cut in its middle may be
//    taken reversed: its parts in reverse order, each reversed, with their `index` and `sub`. The
//    stroke that holds the piece is one side of P, the piece and one side of Q, in one of four
//    ways, in this order:
//      1. P[..a], the piece, Q[b..];
//      2. Q[..b], the piece backwards, P[a..];
//      3. P[..a], the piece, Q[..b] reversed;
//      4. P[a..] reversed, the piece, Q[b..].
//    The whole stroke reversed is the same way. A stroke with its joint at an end is neither split
//    nor reversed: where 3 or 4 would reverse it, the way is its mirror image, Q[..b], the piece
//    backwards, P[..a] reversed, or Q[b..] reversed, the piece backwards, P[a..]. 3 and 4 need
//    both their sides and one stroke cut in its middle. The stroke is placed where the stroke it
//    starts with was, with that stroke's other side, its remainder, right behind it; the
//    remainder of the other stroke is placed where that stroke was. A way whose stroke would hold
//    no part of the block is not used. Counted as bridged when the stroke holds a part of both
//    strokes, as tailed when a joint at an end leaves only one in it.
//  - One end joined, at a on P, in one of two ways. The first: P[..a] and the piece running on
//    from a are one stroke, with the remainder P[a..] right behind it. The second: the piece
//    running towards a and P[a..] are one stroke, with the remainder P[..a] right behind it; that
//    is P[a..] reversed and then the piece, stored the other way round. A joint at an end of P
//    adds the piece there with no split. Counted as tailed.
//  - A remainder is what a cut leaves of a stroke beside the stroke that holds the piece. It
//    becomes a stroke of its own, whatever its length, unless it is shorter than half of `nest`
//    and holds no part of a piece: then it is not printed and is counted in edge_dropped. A
//    remainder that holds a part of a piece is always printed, that part prints nowhere else. A
//    joint at an end of a stroke cuts nothing off and leaves no remainder. No piece with an end on
//    a stroke is left for the length of a remainder.
//  - Of the ways the one is used that leaves the fewest extrusions shorter than min_stroke: its
//    stroke, its printed remainders, and P or Q where the way leaves it as it is and out of the
//    stroke. Between two strokes, a side a way leaves is not counted when an end of a piece not
//    placed yet is joined to it: that piece is added to it. Of ways as good the one with the
//    longest stroke is used, and of ways as long the first in the order given.
//  - No end joined, or a piece with fewer than two distinct points: left.
// Where a joint is not the piece's own end point the piece's part starts or ends with the joint,
// so the parts of a stroke always meet point for point. A part, a remainder or a stroke with
// fewer than two distinct points does not exist. A block stroke nothing touched comes back with
// its parts as they were given. The result depends on the arguments only.
BlockSplice splice_into_block(const std::vector<Polylines> &block, const Polylines &pieces, coord_t join, coord_t nest,
                              coord_t min_stroke);

} // namespace Luminary::FFFSupport
