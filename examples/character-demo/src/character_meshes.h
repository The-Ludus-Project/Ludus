#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::character_demo
{
/// CPU vertices of one rigid prop, in metres.
struct PropMesh final
{
    foundation::Array<foundation::math::Vector3> Positions;
    foundation::Array<foundation::math::Vector3> Normals;
    foundation::Array<foundation::math::Vector2> Uvs;
    foundation::Array<foundation::uint32> Indices;
};
/// Area-weighted vertex normals of a triangle list.
/// @return False when storage cannot grow; outNormals is then unspecified.
[[nodiscard]] bool TryComputeNormals(foundation::BorrowedView<const foundation::math::Vector3> positions,
                                     foundation::BorrowedView<const foundation::uint32> indices,
                                     foundation::Array<foundation::math::Vector3>& outNormals) noexcept;
/// The two-handed tool: its main grip is the origin, Z points forward and TOOL_FORE_GRIP_METRES holds the fore grip.
[[nodiscard]] bool TryMakeTool(PropMesh& outMesh) noexcept;
/// A square floor at Y zero whose UVs repeat once per metre.
[[nodiscard]] bool TryMakeFloor(foundation::float32 halfExtent, PropMesh& outMesh) noexcept;
} // namespace ludus::character_demo
