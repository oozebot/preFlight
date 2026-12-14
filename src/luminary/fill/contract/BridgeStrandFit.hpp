///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstdint>

#include "luminary/core/Prelude.hpp"

namespace Luminary
{

// The tightest a bridge's strands may lie, in percent of the set bridge width. One strand more is taken only while
// every strand stays at least this wide. Safe from 70 to 90.
constexpr int BRIDGE_FIT_MIN_SPACING_PERCENT = 80;

// How much wider than the set bridge width a strand may be drawn, in percent, before the fit takes one strand more or
// scales the flow. Safe from 0 to 5, and it must stay under 100 less the minimum spacing.
constexpr int BRIDGE_FIT_MAX_WIDENING_PERCENT = 2;

// The widest a strand is drawn, and so the most its flow is scaled, in percent of the set bridge width. Safe from 110
// to 130, and it must stay above 100 plus the widening percent.
constexpr int BRIDGE_FIT_MAX_EXPANSION_PERCENT = 120;

// How much of the region's reach into the wall the outer strands may leave uncovered at each wall, in percent, before
// a flow is scaled. Safe from 0 to 50: at 0 no slack is taken, and above 50 a strand overlaps its wall by less than
// half of the reach.
constexpr int BRIDGE_FIT_WALL_SLACK_PERCENT = 50;

// The inner contour of a fitted bridge is inset by this share of the strand width, where other fills use half. The
// outermost strand lies half a width from the region's edge, so it still crosses the contour beside a side that
// leans a few degrees to the strands.
constexpr float BRIDGE_INNER_INSET = 0.45f;

// The rule that chose the strand count.
enum class BridgeFitPick
{
    // The strands at the set width and spacing span the region exactly.
    exact,
    // The count whose strands, or at a negative overlap the gaps between them, are nearer the set width or gap.
    nearest,
    // The nearer count was more than 2 percent wide, so one strand more was taken.
    step_down,
    // The strands are drawn 2 percent wide with their flow as set, and stop short of the region's edges by no more
    // than the wall slack.
    slack,
    // The floor refused one strand more, so the strands are drawn wider and their flow is scaled with them. With a
    // reach into the wall they stop short of the region's edges by the whole wall slack.
    expanded,
    // As expanded, but held at the widest a strand may be, so the strand stops short of the region's edges.
    capped,
    // At a negative overlap one strand more had the nearer gap but would overlap its neighbours, so the gaps are
    // stretched.
    spread
};

// Why the fit was refused. The filler then lays a refused surface with its usual spacing and the bridging flow's width.
enum class BridgeFitReject
{
    none,
    // The region is narrower than one strand.
    narrow,
    // The region, the strand width or the pitch is zero or negative.
    degenerate
};

struct BridgeStrandFit
{
    // Strands across the region.
    int64_t count = 0;
    // The width each strand is drawn at.
    coord_t width = 0;
    // The distance between neighbouring strands' centres. For one strand it is the strand's width.
    coord_t pitch = 0;
    BridgeFitPick pick = BridgeFitPick::exact;
    BridgeFitReject reject = BridgeFitReject::none;
};

// Fits a whole number of strands across a bridge region, in scaled integers. The region is measured across the
// strands; strand_width is the bridging flow's width and strand_pitch the spacing its overlap sets. wall_reach is how
// far the region reaches into the walls, the smaller of its two sides; 0 or less gives no slack.
//
// Where the strands overlap or touch, they keep that overlap at their new width, so the outer strands' edges lie on
// the region's edges. Before a flow is scaled they may stop short of the edges by up to the wall slack, and only an
// expanded or capped pick scales a strand's flow, by width over strand_width. At a negative overlap the strands keep
// strand_width and the gaps between them take the fit, except that a region under two strand widths is fitted as if
// the overlap were 0. A refused fit has a count, a width and a pitch of 0, and its pick means nothing.
BridgeStrandFit fit_bridge_strands(coord_t region, coord_t strand_width, coord_t strand_pitch, coord_t wall_reach);

} // namespace Luminary
