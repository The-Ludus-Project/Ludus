#pragma once

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/geometry/planar_csg.hpp>
#include <ludus/foundation/geometry/status.hpp>
#include <ludus/graphics/renderer/planar_screen.hpp>

namespace ludus::testing::screens
{
namespace geometry = foundation::geometry;
using Operation = geometry::PlanarOperation;
using Node = geometry::PlanarNode;

/// Two equivalent constructions, expressed independently in metres. Neither uses the expected mask records.
constexpr foundation::usize CUT_NODES = 4;
constexpr foundation::usize OPAQUE_NODES = 5;
inline constexpr foundation::StaticArray<Node, CUT_NODES> CUT_SCREEN = {{
    { .Id = 11, .Operation = Operation::Plane },
    { .Id = 12, .Operation = Operation::Strip, .Width = 0.04 },
    { .Id = 13, .Operation = Operation::LinearArray, .First = 1, .Count = 2, .Pitch = 0.2 },
    { .Id = 14, .Operation = Operation::Difference, .First = 0, .Second = 2 },
}};
inline constexpr foundation::StaticArray<Node, OPAQUE_NODES> OPAQUE_SCREEN = {{
    { .Id = 21, .Operation = Operation::HalfPlane, .CentreU = -0.12, .Side = geometry::PlanarSide::Negative },
    { .Id = 22, .Operation = Operation::Strip, .Width = 0.16 },
    { .Id = 23, .Operation = Operation::HalfPlane, .CentreU = 0.12 },
    { .Id = 24, .Operation = Operation::Union, .First = 0, .Second = 1 },
    { .Id = 25, .Operation = Operation::Union, .First = 3, .Second = 2 },
}};
constexpr foundation::usize SCREEN_BYTES = foundation::usize{64} * 1024;
[[nodiscard]] inline bool BuildDoubleSlit(bool isCut, graphics::renderer::PlanarMask& outMask) noexcept
{
    const geometry::PlanarConstruction input =
    {
        .Nodes = isCut == true ? foundation::BorrowedView<const Node>{CUT_SCREEN.GetData(), CUT_NODES}
                               : foundation::BorrowedView<const Node>{OPAQUE_SCREEN.GetData(), OPAQUE_NODES},
        .Root = isCut == true ? CUT_NODES - 1 : OPAQUE_NODES - 1,
        .MaxBytes = SCREEN_BYTES,
        .IsStrictSlitScreen = isCut,
    };
    return graphics::renderer::TryBuildPlanarMask(input, outMask) == geometry::GeometryStatus::Success;
}
} // namespace ludus::testing::screens
