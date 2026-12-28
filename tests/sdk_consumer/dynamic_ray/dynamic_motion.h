#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/dynamic_ray_scene.hpp>
#include <ludus/runtime/resources/scene.h>

namespace ludus::testing::dynamic
{
using namespace foundation;
using namespace graphics::renderer;
namespace rhi = graphics::rhi;
constexpr usize BYTE_LIMIT = 64 * 1024 * 1024;
constexpr usize GEOMETRIES = 3;
constexpr usize BASE_COUNT = 4;
constexpr usize CORNERS = 3;
constexpr usize JOINTS = 2;
constexpr usize ROWS = 8;
constexpr usize COLUMNS = 16;
constexpr usize TRIANGLES = ROWS * COLUMNS;
constexpr usize VERTICES = TRIANGLES * CORNERS;
constexpr usize RAYS = 4096;
constexpr usize PRIMARY = RAYS / 2;
constexpr float32 TOLERANCE_METRES = 0.0001F;
constexpr float32 FAR_X = 8192;
constexpr float32 RAY_HEIGHT = 5;
constexpr float32 CELL = 0.125F;
constexpr float32 INSET = 0.027F;
constexpr float32 SIDE = 0.11F;
constexpr float32 SEPARATION = 0.25F;
constexpr float32 THRESHOLD_METRES = 0.75F;
constexpr float64 REGION = 1.0e12;
constexpr usize MOVING = 2;
constexpr usize FIXED = 3;
constexpr usize ADDED = BASE_COUNT;
constexpr usize LAST_PRIMITIVE = VERTICES - CORNERS;
using Results = Array<rhi::RayResult>;
using Rays = Array<rhi::RayInput>;

enum class Route : uint8
{
    Rebuild,
    Refit,
    Threshold,
    Grouped,
    RebuildActor,
};
enum class Step : uint8
{
    Initial,
    Static,
    Move,
    Small,
    Overlap,
    Rest,
    Separate,
    HeldOut,
    Return,
    Insert,
    Teleport,
    Back,
    Remove,
    Topology,
    Mask,
    Reveal,
    Mirror,
    Rebase,
    Count
};
constexpr usize STEPS = static_cast<usize>(Step::Count);

struct Motion final
{
    StaticArray<DynamicRayGeometry, GEOMETRIES> Geometry{};
    StaticArray<DynamicRayInstance, BASE_COUNT + 1> Items{};
    StaticArray<math::Vector3, VERTICES> Positions{};
    StaticArray<math::Vector3, VERTICES> Deltas{};
    StaticArray<uint32, VERTICES> Indices{};
    StaticArray<SkinInfluence, VERTICES> Skin{};
    StaticArray<math::Affine3, JOINTS> Palette{};
    StaticArray<math::Affine3, JOINTS> Other{};
    usize Count = BASE_COUNT;
    math::Vector3d OriginWorld{};

    explicit Motion(const resources::SceneDefinition* worldOrNull);
    DynamicRayFrame Apply(Step step, Route route, uint64 generation);
};
void FillRays(Rays& outRays);
} // namespace ludus::testing::dynamic
