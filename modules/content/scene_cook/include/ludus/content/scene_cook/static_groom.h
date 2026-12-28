#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/geometry/strand.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/content/content.h>

namespace ludus::content::scene_cook
{
/// Maximum encoded geometry include in bytes. Check before reading the source.
inline constexpr foundation::usize MAX_GROOM_SOURCE_BYTES = 32u << 20;
/// Static Hair Curls profile limit on the total number of cubic spans.
inline constexpr foundation::usize MAX_GROOM_SPANS = 640000;
/// Maximum shape records in the static profile. The zero-based record number is the strand ID.
inline constexpr foundation::usize MAX_GROOM_STRANDS = 10000;
/// Maximum B-spline controls in one shape, including the three extra end controls.
inline constexpr foundation::usize MAX_GROOM_CONTROLS = 128;

/// Saved World staticGroom member. The finite orthographic camera looks down -Z with +Y up.
/// The backlight peaks along -Z and falls off as the squared positive cosine.
struct StaticGroomSettings final
{
    /// Regular PBRT geometry include relative to the project root. Resolve within that root.
    ResourcePath Source;
    /// Nonnegative linear RGB absorption per fiber radius.
    foundation::math::Vector3 Absorption;
    /// Peak scene-linear RGB radiance.
    foundation::math::Vector3 Backlight;
    /// Orthographic camera origin in world metres.
    foundation::math::Vector3 EyeWorld;
    /// Vertical image span in metres.
    foundation::float32 VerticalSpan = 0;
    /// Distance to the near plane in metres.
    foundation::float32 NearPlane = 0;
    /// Distance to the far plane in metres.
    foundation::float32 FarPlane = 0;
};

/// Read the staticGroom object from a borrowed World JSON node. No file I/O.
/// Returns false on missing, unexpected or invalid fields and preserves outSettings.
[[nodiscard]] bool ReadStaticGroomSettings(foundation::parsing::JsonValue member,
                                           StaticGroomSettings& outSettings) noexcept;

/// Result of converting a static groom to world-space spans.
enum class GroomStatus : foundation::uint8
{
    Ready,            ///< Replaced the destination with the complete groom.
    InvalidSource,    ///< Empty, malformed or unsupported geometry.
    CapacityExceeded, ///< Encoded bytes, strand, control or span limit exceeded.
    OutOfMemory,      ///< Could not reserve the counted spans.
};

/// Cook a borrowed PBRT-v4 geometry include of cylindrical uniform cubic B-splines.
/// Each shape supplies point3 P in world metres and one positive float width (diameter).
/// Preserve source order and cap only physical endpoints. No file references are followed.
/// The caller owns the returned storage. Failure leaves it unchanged.
[[nodiscard]] GroomStatus CookStaticGroom(foundation::BorrowedView<const foundation::uint8> source,
                                          foundation::Array<foundation::geometry::StrandSpan>& outSpans) noexcept;
} // namespace ludus::content::scene_cook
