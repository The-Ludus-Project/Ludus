#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
struct ViewDescription;
/// Number of minor grid intervals on either side of the snapped camera focus.
inline constexpr foundation::int32 WORLD_GRID_HALF_LINE_COUNT = 40;
/// Number of Cartesian coordinate axes in a world grid.
inline constexpr foundation::usize WORLD_GRID_AXIS_COUNT = 3;
/// Maximum line ribbons in one world grid, including its coordinate axes.
inline constexpr foundation::usize WORLD_GRID_LINE_CAPACITY =
    2 * (2 * static_cast<foundation::usize>(WORLD_GRID_HALF_LINE_COUNT) + 1) + WORLD_GRID_AXIS_COUNT;
/// Optional camera-relative world guide. It is never part of a scene snapshot or shadow caster set.
struct WorldGridDescription final
{
    /// Largest supported grid focus depth in world units.
    static constexpr foundation::float32 MAXIMUM_FOCUS_DISTANCE = 10000000;
    /// Draw the guide with the view's ordinary depth convention. Disabled by default.
    bool IsVisible = false;
    /// Positive finite camera focus distance in world units, at most MAXIMUM_FOCUS_DISTANCE.
    foundation::float32 FocusDistance = 1;
    /// Positive drawable width in pixels when visible; controls grid coverage on wide views.
    foundation::uint32 Width = 0;
    /// Positive drawable height in pixels when visible; controls ribbon thickness.
    foundation::uint32 Height = 0;
};
/// One world-space line ribbon for grids and precipitation. Its four corners are start/end plus/minus HalfWidthWorld.
struct WorldGridLine final
{
    /// Center of the ribbon's first edge, in world units.
    foundation::math::Vector3 StartWorld{};
    /// Center of the ribbon's last edge, in world units.
    foundation::math::Vector3 EndWorld{};
    /// Half-width vector perpendicular to the line, in world units.
    foundation::math::Vector3 HalfWidthWorld{};
    /// Premultiplied linear RGBA. Grid guides have unit alpha.
    foundation::math::Vector4 Color{};
};
/// Camera-relative plane of an adaptive world grid, drawn analytically by renderer_grid.lusl.
/// Lines sit at integer multiples of SpacingWorld along the two unit axes; every tenth is major.
struct WorldGridPlane final
{
    /// Snapped grid centre on the plane, in world units; the radial fade is measured from it.
    foundation::math::Vector3 CenterWorld{};
    /// Unit direction of the first plane coordinate (the X axis, or the orthographic horizontal).
    foundation::math::Vector3 HorizontalWorld{1, 0, 0};
    /// Unit direction of the second plane coordinate (the Z axis, or the orthographic vertical).
    foundation::math::Vector3 VerticalWorld{0, 0, 1};
    /// Minor line spacing in world units, a power of ten.
    foundation::float32 SpacingWorld = 1;
    /// Half the side of the drawn quad in world units; lines are fully faded at this distance.
    foundation::float32 ExtentWorld = 0;
    /// Distance from the centre where the radial fade begins, in world units.
    foundation::float32 FadeStartWorld = 0;
    /// Width in pixels of minor and major lines.
    foundation::float32 LinePixels = 1;
    /// Width in pixels of the two coordinate axis lines on the plane.
    foundation::float32 AxisPixels = 1;
    /// Straight linear RGBA colour of minor lines.
    foundation::math::Vector4 MinorColor{};
    /// Straight linear RGBA colour of every tenth line.
    foundation::math::Vector4 MajorColor{};
    /// Straight linear RGBA colour of the line along HorizontalWorld through the origin (a coordinate axis).
    foundation::math::Vector4 HorizontalAxisColor{};
    /// Straight linear RGBA colour of the line along VerticalWorld through the origin (a coordinate axis).
    foundation::math::Vector4 VerticalAxisColor{};
    /// Index (0 X, 1 Y, 2 Z) of the coordinate axis perpendicular to the plane. It is not on the
    /// plane, so it stays the ribbon among the last WORLD_GRID_AXIS_COUNT lines of BuildWorldGridLines.
    foundation::usize NormalAxisIndex = 1;
};
/// Build the plane that BuildWorldGridLines draws as ribbons, for the analytic grid path.
/// @param view Camera, projection and WorldGrid inputs, validated as BuildWorldGridLines does.
/// @param outPlane Receives the plane; untouched on failure or for a disabled grid.
/// @param outIsVisible Receives false for a disabled grid or a shadow caster view, true otherwise.
/// @return False for invalid visible-grid camera inputs. No allocation, GPU work or thread affinity.
[[nodiscard]] bool
BuildWorldGridPlane(const ViewDescription& view, WorldGridPlane& outPlane, bool& outIsVisible) noexcept;
/// Build an adaptive XZ grid (perspective), or the Cartesian plane most facing an orthographic
/// camera, plus red X, green Y and blue Z axes. Storage is borrowed only during this call.
/// @param view Camera, projection and optional WorldGrid inputs. Shadow caster views omit the guide.
/// @param outLines Valid caller-owned storage of at least WORLD_GRID_LINE_CAPACITY elements.
/// @param outCount Receives the number of initialized lines; zero for a disabled grid.
/// @param outSpacing Receives minor spacing in world units; zero for a disabled grid.
/// @return False for insufficient storage or invalid visible-grid camera inputs, preserving all
/// outputs. Success writes only the first outCount elements. No allocation, GPU work or thread affinity.
[[nodiscard]] bool BuildWorldGridLines(const ViewDescription& view,
                                       foundation::BorrowedView<WorldGridLine> outLines,
                                       foundation::usize& outCount,
                                       foundation::float32& outSpacing) noexcept;
} // namespace ludus::graphics::renderer
