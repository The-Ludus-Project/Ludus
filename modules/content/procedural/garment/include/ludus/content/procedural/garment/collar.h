#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/content/procedural/core/generation_bytes.h>

namespace ludus::content::procedural
{
/// One rectangular cut. Both stitch runs start at opposite ends of the same top edge.
struct CollarPanel final
{
    /// Persistent nonzero pattern identity.
    uint32 Panel = 0;
    /// Matched seam identity.
    uint32 Seam = 0;
    /// Length of the stitch line, excluding allowance, in millimetres.
    uint32 Span = 0;
    /// Height below the stitch line in millimetres.
    uint32 Drop = 0;
    /// Stitch from right to left when viewed from outside.
    bool IsReversed = false;
};

/// Offline fitted two-layer storm collar for a curved shoulder, with a shared pinned seam.
struct CollarPattern final
{
    /// Inner cut, stitched left to right.
    CollarPanel Lining;
    /// Outer cut, stitched right to left.
    CollarPanel Shell;
    /// Shoulder span before lateral ease, millimetres.
    uint32 Shoulder = 0;
    /// Extra width across the shoulder, millimetres.
    uint32 Ease = 0;
    /// Lining offset from the collision surface in millimetres. A negative value starts inside the body.
    int32 Offset = 0;
    /// Maximum permitted outward placement correction in millimetres.
    uint32 PlacementBudget = 0;
    /// Mass-normalized restoring coefficient in inverse seconds squared.
    uint32 Stiffness = 0;
    /// Viscous contact drag in inverse seconds.
    uint32 Drag = 0;
};

/// Cook result. Every failure leaves the caller's bytes intact.
enum class CollarIssue : uint8
{
    /// Complete canonical asset written.
    None,
    /// Supply distinct nonzero panel IDs and one nonzero shared seam with opposing directions.
    Pairing,
    /// Match both cuts to the same drop and eased shoulder span within the template limits.
    Fit,
    /// Move the lining outward within the allowed offset range or correct the placement budget.
    Placement,
    /// Choose positive stiffness and bounded drag.
    Material,
    /// Free memory and retry.
    Allocation,
};

/// Fit and triangulate the fixed V1 grid. On success replaces outAsset including its integrity digest.
/// The caller owns both objects and provides exclusive access to outAsset for the call.
[[nodiscard]] CollarIssue TryCookCollar(const CollarPattern& pattern, GenerationByteWriter& outAsset) noexcept;
} // namespace ludus::content::procedural
