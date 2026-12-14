///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "luminary/fill/contract/BridgeStrandFit.hpp"

#include <algorithm>

namespace Luminary
{

namespace
{

// Fits strands that overlap or touch. Every strand keeps the set overlap at its own width, so its spacing stands to
// strand_pitch as its width stands to strand_width.
BridgeStrandFit fit_overlapping(coord_t region, coord_t strand_width, coord_t strand_pitch, coord_t wall_reach)
{
    // Every product below stays within 64 bits for a region of up to two metres and a reach no wider than the region.
    const coord_t slack = wall_reach > 0 ? BRIDGE_FIT_WALL_SLACK_PERCENT * wall_reach / 100 : 0;
    // The least the strands may span when each outer strand stops the whole slack short of its edge.
    const coord_t least_span = region - 2 * slack;

    // The most strands that fit at the set width or wider, what they span at the set width, and what one more spans.
    const int64_t n_lo = 1 + (region - strand_width) / strand_pitch;
    const coord_t d_lo = strand_width + (n_lo - 1) * strand_pitch;
    const coord_t d_hi = d_lo + strand_pitch;

    const bool floor_ok = 100 * region >= BRIDGE_FIT_MIN_SPACING_PERCENT * d_hi;
    const bool lo_fits = 100 * region <= (100 + BRIDGE_FIT_MAX_WIDENING_PERCENT) * d_lo;
    // One strand more is nearer the set width; a tie goes to the thinner strands.
    const bool hi_nearer = (d_hi - region) * d_lo <= (region - d_lo) * d_hi;
    const bool slack_fits = slack > 0 && 100 * least_span <= (100 + BRIDGE_FIT_MAX_WIDENING_PERCENT) * d_lo;
    const bool cap_ok = 100 * least_span <= BRIDGE_FIT_MAX_EXPANSION_PERCENT * d_lo;

    BridgeStrandFit out;
    out.count = n_lo;
    // What the strands span: the region, except on slack, where they go no wider than 2 percent and use as little of
    // the slack as that allows, and on expanded, where they use all of it.
    coord_t span = region;
    if (region == d_lo)
        out.pick = BridgeFitPick::exact;
    else if (floor_ok && hi_nearer)
    {
        out.count = n_lo + 1;
        out.pick = BridgeFitPick::nearest;
    }
    else if (floor_ok && !lo_fits)
    {
        out.count = n_lo + 1;
        out.pick = BridgeFitPick::step_down;
    }
    else if (lo_fits)
        out.pick = BridgeFitPick::nearest;
    else if (slack_fits)
    {
        out.pick = BridgeFitPick::slack;
        span = (100 + BRIDGE_FIT_MAX_WIDENING_PERCENT) * d_lo / 100;
    }
    else if (cap_ok)
    {
        out.pick = BridgeFitPick::expanded;
        span = least_span;
    }
    else
        out.pick = BridgeFitPick::capped;

    // The width at which the strands span `span` at the set overlap, rounded half up, and never past the cap.
    const coord_t cap = BRIDGE_FIT_MAX_EXPANSION_PERCENT * strand_width / 100;
    if (out.pick == BridgeFitPick::capped)
        out.width = cap;
    else
    {
        const coord_t set_span = strand_width + (out.count - 1) * strand_pitch;
        out.width = (2 * span * strand_width + set_span) / (2 * set_span);
        if (out.pick == BridgeFitPick::expanded)
            out.width = std::min(out.width, cap);
    }

    // One strand's pitch is its width, so it is never 0. Capped strands keep the set overlap at the capped width.
    if (out.count == 1)
        out.pitch = out.width;
    else if (out.pick == BridgeFitPick::capped)
        out.pitch = out.width * strand_pitch / strand_width;
    else
        out.pitch = (span - out.width) / (out.count - 1);
    return out;
}

// Fits strands at a negative overlap, on a region at least two strand widths wide. The strands keep strand_width and
// the gaps between them take the fit, so no strand is drawn wider than its flow and no flow is scaled.
BridgeStrandFit fit_spaced(coord_t region, coord_t strand_width, coord_t strand_pitch)
{
    // From the first strand's centre to the last.
    const coord_t centres = region - strand_width;
    // The most strands whose gaps are the set gap or wider, the distance their centres span at the set pitch, and
    // the distance with one strand more.
    const int64_t n_lo = 1 + centres / strand_pitch;
    const coord_t a_lo = (n_lo - 1) * strand_pitch;
    const coord_t a_hi = n_lo * strand_pitch;
    // One strand more still leaves a gap of 0 or more between neighbours.
    const bool hi_fits = centres >= n_lo * strand_width;
    // One strand more has the gap nearer the set gap; a tie goes to more strands.
    const bool hi_nearer = (a_hi - centres) * a_lo <= (centres - a_lo) * a_hi;

    BridgeStrandFit out;
    out.count = n_lo;
    out.pick = BridgeFitPick::nearest;
    if (centres == a_lo)
        out.pick = BridgeFitPick::exact;
    else if (hi_fits && hi_nearer)
        out.count = n_lo + 1;
    else if (hi_nearer)
        out.pick = BridgeFitPick::spread;

    // The count is two or more here: a region of two strand widths always takes two strands with a gap of 0 or more.
    out.width = strand_width;
    out.pitch = centres / (out.count - 1);
    return out;
}

} // namespace

BridgeStrandFit fit_bridge_strands(coord_t region, coord_t strand_width, coord_t strand_pitch, coord_t wall_reach)
{
    if (region <= 0 || strand_width <= 0 || strand_pitch <= 0)
    {
        BridgeStrandFit out;
        out.reject = BridgeFitReject::degenerate;
        return out;
    }
    if (region < strand_width)
    {
        BridgeStrandFit out;
        out.reject = BridgeFitReject::narrow;
        return out;
    }
    if (strand_pitch <= strand_width)
        return fit_overlapping(region, strand_width, strand_pitch, wall_reach);
    // At a negative overlap a region under two strand widths has no room for two strands with a gap between them, so
    // it is fitted as if the overlap were 0.
    if (region < 2 * strand_width)
        return fit_overlapping(region, strand_width, strand_width, wall_reach);
    return fit_spaced(region, strand_width, strand_pitch);
}

} // namespace Luminary
