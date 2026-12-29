#pragma once

/// @file
/// The openings of a planar mask: a thin opaque screen in the local plane z = 0 whose openings run along local Y
/// without ends. One ordered list decides both which points are opaque and where the diffraction boundaries are, for
/// authoring, cooked bundles and rendering alike. docs/development/render-graph-authoring.md, "Read a planar mask in a
/// graph", owns the conventions.

#include <ludus/content/scene_format/limits.h>
#include <ludus/foundation/base/types.h>

namespace ludus::content::scene_format
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint8;
/// Ends of one opening, and so the most boundaries that it contributes.
inline constexpr uint32 PLANAR_MASK_OPENING_ENDS = 2;
/// Most boundaries of one mask.
inline constexpr uint32 MAX_PLANAR_MASK_BOUNDARIES = MAX_PLANAR_MASK_OPENINGS * PLANAR_MASK_OPENING_ENDS;
/// Largest absolute boundary coordinate, in local units.
inline constexpr float32 MAX_PLANAR_MASK_COORDINATE = 1000000;
/// PlanarMask::Flags bit: the first opening has no lower end, and its BeginLocal is ignored.
inline constexpr uint32 PLANAR_MASK_OPEN_BELOW = 1;
/// PlanarMask::Flags bit: the last opening has no upper end, and its EndLocal is ignored.
inline constexpr uint32 PLANAR_MASK_OPEN_ABOVE = 2;
/// One opening: the open interval BeginLocal < x < EndLocal along local X. Both ends belong to the opaque part.
struct PlanarMaskOpening final
{
    float32 BeginLocal = 0; ///< Lower end in local units.
    float32 EndLocal = 0;   ///< Upper end in local units.
};
/// Maximum directed sides per evaluated screen, including the finite plate.
inline constexpr uint32 MAX_PLANAR_SEGMENTS = 32;
/// One directed side of a closed loop in local metres, with material on the right.
struct PlanarMaskSegment final
{
    float32 BeginU = 0; ///< First vertex along the local U axis.
    float32 BeginV = 0; ///< First vertex along the local V axis.
    float32 EndU = 0;   ///< Following vertex along U.
    float32 EndV = 0;   ///< Following vertex along V.
};
/// A screen represented by directed loops or ordered open intervals. The rim belongs to the material.
/// For intervals, boundary 2 * index + end (0 lower, 1 upper) identifies each finite end.
struct PlanarMask final
{
    uint32 OpeningCount = 0; ///< Interval count. Zero for contours and unmasked surfaces.
    uint32 Flags = 0;        ///< PLANAR_MASK_OPEN_BELOW and PLANAR_MASK_OPEN_ABOVE.
    PlanarMaskOpening Openings[MAX_PLANAR_MASK_OPENINGS]{}; ///< The first OpeningCount entries; others are ignored.
    uint32 SegmentCount =
        0; ///< Nonzero selects finite loops instead of intervals. OpeningCount and Flags must be zero.
    bool IsOccupiedAtInfinity = false; ///< For loops only, true for a perforated infinite plane, false for a plate.
    PlanarMaskSegment Segments[MAX_PLANAR_SEGMENTS]{}; ///< Consecutive directed loops. Each closes at its first vertex.
};
/// Why a mask was refused.
enum class PlanarMaskError : uint8
{
    None,           ///< The mask is valid.
    OpeningCount,   ///< OpeningCount is outside [1, MAX_PLANAR_MASK_OPENINGS], or Flags has an unknown bit.
    Coordinate,     ///< An end is not finite or exceeds MAX_PLANAR_MASK_COORDINATE.
    Inverted,       ///< An opening's upper end is not above its lower end.
    Overlapping,    ///< An opening begins below the end of the one before it, so the list overlaps or is out of order.
    Touching,       ///< An opening begins exactly at the end of the one before it: no opaque strip separates them.
    NoBoundary,     ///< One opening without ends leaves no screen.
    InvalidContour, ///< The finite record has an invalid count, disconnected sides or a collapsed loop.
};
/// The first problem of a mask and the opening that has it.
struct PlanarMaskProblem final
{
    PlanarMaskError Error = PlanarMaskError::None; ///< None for a valid mask.
    uint32 Opening = 0;                            ///< Opening index; the later one for Overlapping and Touching.
};
/// A valid mask's finite boundaries, from which every consumer derives membership and diffraction edges.
struct PlanarMaskBoundaries final
{
    uint32 Count = 0;                                  ///< 1..MAX_PLANAR_MASK_BOUNDARIES for a valid mask.
    bool IsOpenBelow = false;                          ///< The screen is open below the first boundary.
    float32 ValuesLocal[MAX_PLANAR_MASK_BOUNDARIES]{}; ///< Strictly ascending in the first Count entries.
};
/// Whether opening `index` of a mask has a lower end.
[[nodiscard]] constexpr bool HasPlanarMaskBegin(const PlanarMask& mask, uint32 index) noexcept
{
    return index != 0 || (mask.Flags & PLANAR_MASK_OPEN_BELOW) == 0;
}
/// Whether opening `index` of a mask has an upper end.
[[nodiscard]] constexpr bool HasPlanarMaskEnd(const PlanarMask& mask, uint32 index) noexcept
{
    return index + 1 != mask.OpeningCount || (mask.Flags & PLANAR_MASK_OPEN_ABOVE) == 0;
}
/// Check a mask's count, flags, coordinates and order.
/// @return The first problem in opening order; Error is None for a valid mask.
[[nodiscard]] constexpr PlanarMaskProblem FindPlanarMaskProblem(const PlanarMask& mask) noexcept
{
    if (mask.SegmentCount != 0)
    {
        if (mask.SegmentCount > MAX_PLANAR_SEGMENTS || mask.OpeningCount != 0 || mask.Flags != 0)
        {
            return {PlanarMaskError::InvalidContour, 0};
        }
        uint32 first = 0;
        for (uint32 index = 0; index < mask.SegmentCount; ++index)
        {
            const PlanarMaskSegment& edge = mask.Segments[index];
            const PlanarMaskSegment& start = mask.Segments[first];
            if ((edge.BeginU >= -MAX_PLANAR_MASK_COORDINATE && edge.BeginU <= MAX_PLANAR_MASK_COORDINATE &&
                 edge.BeginV >= -MAX_PLANAR_MASK_COORDINATE && edge.BeginV <= MAX_PLANAR_MASK_COORDINATE) == false)
            {
                return {PlanarMaskError::Coordinate, index};
            }
            if ((edge.BeginU == edge.EndU && edge.BeginV == edge.EndV) ||
                (index != first &&
                 (mask.Segments[index - 1].EndU != edge.BeginU || mask.Segments[index - 1].EndV != edge.BeginV)))
            {
                return {PlanarMaskError::InvalidContour, index};
            }
            if (edge.EndU == start.BeginU && edge.EndV == start.BeginV)
            {
                if (index - first < 2)
                {
                    return {PlanarMaskError::InvalidContour, index};
                }
                first = index + 1;
            }
        }
        return first == mask.SegmentCount ? PlanarMaskProblem{}
                                          : PlanarMaskProblem{PlanarMaskError::InvalidContour, first};
    }
    if (mask.OpeningCount == 0 || mask.OpeningCount > MAX_PLANAR_MASK_OPENINGS ||
        (mask.Flags & ~(PLANAR_MASK_OPEN_BELOW | PLANAR_MASK_OPEN_ABOVE)) != 0)
    {
        return {PlanarMaskError::OpeningCount, 0};
    }
    const auto isCoordinate = [](float32 value) noexcept {
        return value >= -MAX_PLANAR_MASK_COORDINATE && value <= MAX_PLANAR_MASK_COORDINATE;
    };
    for (uint32 index = 0; index < mask.OpeningCount; ++index)
    {
        const PlanarMaskOpening& opening = mask.Openings[index];
        const bool hasBegin = HasPlanarMaskBegin(mask, index);
        const bool hasEnd = HasPlanarMaskEnd(mask, index);
        if ((hasBegin == true && isCoordinate(opening.BeginLocal) == false) ||
            (hasEnd == true && isCoordinate(opening.EndLocal) == false))
        {
            return {PlanarMaskError::Coordinate, index};
        }
        if (hasBegin == false && hasEnd == false)
        {
            return {PlanarMaskError::NoBoundary, index};
        }
        if (hasBegin == true && hasEnd == true && opening.EndLocal <= opening.BeginLocal)
        {
            return {PlanarMaskError::Inverted, index};
        }
        if (index != 0 && opening.BeginLocal <= mask.Openings[index - 1].EndLocal)
        {
            return {opening.BeginLocal == mask.Openings[index - 1].EndLocal ? PlanarMaskError::Touching
                                                                            : PlanarMaskError::Overlapping,
                    index};
        }
    }
    return {};
}
/// The finite boundaries of a valid mask, or an empty list for an invalid one. Boundary `i` of the list has the
/// identity i, or i + 1 when IsOpenBelow is set (PlanarMask).
[[nodiscard]] constexpr PlanarMaskBoundaries GetPlanarMaskBoundaries(const PlanarMask& mask) noexcept
{
    PlanarMaskBoundaries result;
    if (mask.SegmentCount != 0 || FindPlanarMaskProblem(mask).Error != PlanarMaskError::None)
    {
        return result;
    }
    result.IsOpenBelow = HasPlanarMaskBegin(mask, 0) == false;
    for (uint32 index = 0; index < mask.OpeningCount; ++index)
    {
        if (HasPlanarMaskBegin(mask, index) == true)
        {
            result.ValuesLocal[result.Count] = mask.Openings[index].BeginLocal;
            ++result.Count;
        }
        if (HasPlanarMaskEnd(mask, index) == true)
        {
            result.ValuesLocal[result.Count] = mask.Openings[index].EndLocal;
            ++result.Count;
        }
    }
    return result;
}
/// Whether local coordinate x lies in an opening. A boundary itself is opaque, and so is every x of an empty list.
[[nodiscard]] constexpr bool IsPlanarMaskOpen(const PlanarMaskBoundaries& boundaries, float64 x) noexcept
{
    bool isOpen = boundaries.IsOpenBelow;
    for (uint32 index = 0; index < boundaries.Count; ++index)
    {
        const float64 boundary = static_cast<float64>(boundaries.ValuesLocal[index]);
        if (x == boundary)
        {
            return false;
        }
        isOpen = x > boundary ? isOpen == false : isOpen;
    }
    return isOpen;
}
} // namespace ludus::content::scene_format
