#pragma once

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/graphics/renderer/foliage.hpp>

namespace ludus::graphics::renderer
{
class FoliageStand final
{
public:
    struct Root final
    {
        foundation::math::Affine3 Transform;
        foundation::float32 Rank;
        foundation::int32 CellX;
        foundation::int32 CellZ;
        foundation::uint16 Layer;
        foundation::uint16 Slot;
    };
    struct Run final
    {
        foundation::math::Aabb3 Roots;
        foundation::float32 MaximumScale;
        foundation::uint32 First;
        foundation::uint32 Count;
    };
    foundation::Array<Root> Roots;
    foundation::Array<Run> Runs;
    foundation::uint64 Domain = 0;
    bool IsCosmetic = false;
};

namespace internal
{
/// Sphere radius about the root covering any rotation of the near/far union.
[[nodiscard]] foundation::float32 GetFoliageRadius(const foundation::math::Aabb3& boundsMesh) noexcept;
[[nodiscard]] foundation::math::Aabb3 GetRunBounds(const FoliageStand::Run& run, foundation::float32 radius) noexcept;
[[nodiscard]] foundation::math::Aabb3 GetStandBounds(const FoliageStand& stand, foundation::float32 radius) noexcept;
} // namespace internal
} // namespace ludus::graphics::renderer

namespace ludus::graphics::renderer
{
struct ViewDescription;
namespace internal
{
enum class FoliageChoice : foundation::uint8
{
    HiddenFine,
    HiddenCoarse,
    Fine,
    Coarse
};
struct FoliageSelection final
{
    foundation::usize Fine = 0;
    foundation::usize Coarse = 0;
    foundation::uint32 CulledPages = 0;
};
/// One result per cooked root. Hidden roots retain the previous LOD when available.
[[nodiscard]] rhi::RasterStatus SelectFoliage(const FoliageStand& stand,
                                              const foundation::math::Aabb3& boundsMesh,
                                              foundation::float32 threshold,
                                              const foundation::math::Frustum& frustum,
                                              const ViewDescription& view,
                                              foundation::BorrowedView<const FoliageChoice> previous,
                                              foundation::BorrowedView<FoliageChoice> choices,
                                              FoliageSelection& outSelection,
                                              foundation::float32 windMargin = 0) noexcept;
} // namespace internal
} // namespace ludus::graphics::renderer
