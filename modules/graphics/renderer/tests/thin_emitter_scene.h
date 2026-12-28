#pragma once

// The micrometre-scale emitter scenes shared by every shadow-ray endpoint regression.
// See docs/architecture/renderer-systems.md, "Exclude a shadow ray's own endpoint".

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::testing
{
using namespace foundation;

constexpr usize THIN_EMITTER_QUAD_CORNERS = 4;
constexpr usize THIN_EMITTER_QUAD_INDICES = 6;
/// Corners in winding order: the geometric normal is cross(c1 - c0, c3 - c0).
using ThinEmitterQuad = StaticArray<math::Vector3, THIN_EMITTER_QUAD_CORNERS>;
/// Two triangles of one ThinEmitterQuad with its winding.
constexpr StaticArray<uint32, THIN_EMITTER_QUAD_INDICES> THIN_EMITTER_TRIANGULATION{{0, 1, 2, 0, 2, 3}};

/// The thin wire: a square tube whose faces no world axis is normal to, because traversal solves axis-aligned faces
/// with an exact plane distance that hides hit-distance error.
constexpr usize WIRE_FACE_COUNT = 4;
constexpr float32 WIRE_RADIUS_WORLD = 1.5e-6F;
constexpr float32 WIRE_HALF_LENGTH_WORLD = 1e-5F;
constexpr float32 WIRE_ROLL_RADIANS = .35F;
/// Orthonormal axis and cross-section frame. The axis leans toward the receiver, so light leaves the faces at grazing
/// angles, where a small direction error moves a hit far along the ray.
constexpr math::Vector3 WIRE_AXIS_WORLD{.28F, 0, .96F};
constexpr math::Vector3 WIRE_SIDE_WORLD{0, 1, 0};
constexpr math::Vector3 WIRE_FRONT_WORLD{.96F, 0, -.28F};
constexpr float32 WIRE_RADIANCE = 8000;
/// The wire enlarged this much is ordinary geometry. A convex tube does not occlude itself, and both sizes are tiny
/// beside the receiver distance, so equal random draws light the receiver in proportion to the emitting area.
constexpr float32 WIRE_CONTROL_SCALE = 1000;
constexpr float64 WIRE_CONTROL_AREA_SCALE =
    static_cast<float64>(WIRE_CONTROL_SCALE) * static_cast<float64>(WIRE_CONTROL_SCALE);

constexpr float32 THIN_RECEIVER_DISTANCE_WORLD = 3;
constexpr float32 THIN_RECEIVER_HALF_EXTENT_WORLD = 4;
constexpr math::Vector3 THIN_RECEIVER_ALBEDO{.75F, .5F, .25F};
/// Beyond the wire's end and about five times the length that a shadow ray leaves out at the receiver distance.
constexpr float32 THIN_BLOCKER_DISTANCE_WORLD = 1.5e-5F;
constexpr float32 THIN_BLOCKER_HALF_EXTENT_WORLD = 1e-2F;
/// Moves the blocker along +x, so shadow rays cross one of its triangles instead of the seam between both.
constexpr float32 THIN_BLOCKER_OFFSET_WORLD = 5e-3F;
/// A blocker this far in front of a point light at the origin lies inside the length that a ray toward a surface
/// leaves out, about 2.9e-6 at the receiver distance, and about nine float32 steps from the light.
constexpr float32 POINT_LIGHT_BLOCKER_DISTANCE_WORLD = 2.2e-6F;

/// The wire variants that one regression compares.
enum class ThinEmitterVariant : uint8
{
    Control, ///< The wire enlarged by WIRE_CONTROL_SCALE.
    Thin,    ///< The micrometre wire.
    Blocked, ///< The micrometre wire behind a square that hides it from the whole receiver.
};

/// The receiver, the wire's faces and the blocker, in that order.
constexpr usize THIN_RECEIVER_QUAD = 0;
constexpr usize THIN_FIRST_WIRE_QUAD = 1;
constexpr usize THIN_BLOCKER_QUAD = THIN_FIRST_WIRE_QUAD + WIRE_FACE_COUNT;
constexpr usize THIN_EMITTER_QUAD_COUNT = THIN_BLOCKER_QUAD + 1;
using ThinEmitterQuads = StaticArray<ThinEmitterQuad, THIN_EMITTER_QUAD_COUNT>;

/// The wire's outward face `face`, with its cross-section and length multiplied by `scale`.
[[nodiscard]] inline ThinEmitterQuad MakeWireFace(usize face, float32 scale) noexcept
{
    constexpr float32 QUARTER_TURN = math::kPiF / 2;
    const auto getCorner = [scale](float32 angleRadians) noexcept {
        return (WIRE_SIDE_WORLD * math::Sin(angleRadians) + WIRE_FRONT_WORLD * math::Cos(angleRadians)) *
               (WIRE_RADIUS_WORLD * scale);
    };
    const math::Vector3 alongWorld = WIRE_AXIS_WORLD * (WIRE_HALF_LENGTH_WORLD * scale);
    const float32 angleRadians = WIRE_ROLL_RADIANS + QUARTER_TURN * static_cast<float32>(face);
    const math::Vector3 firstWorld = getCorner(angleRadians);
    const math::Vector3 secondWorld = getCorner(angleRadians + QUARTER_TURN);
    if (math::Dot(math::Cross(alongWorld, secondWorld - firstWorld), firstWorld + secondWorld) < 0)
    {
        return {{firstWorld - alongWorld, secondWorld - alongWorld, secondWorld + alongWorld, firstWorld + alongWorld}};
    }
    return {{firstWorld - alongWorld, firstWorld + alongWorld, secondWorld + alongWorld, secondWorld - alongWorld}};
}
/// A square facing -z, centred on the z axis.
[[nodiscard]] inline ThinEmitterQuad MakeFacingSquare(float32 halfExtentWorld, float32 depthWorld) noexcept
{
    return {{{-halfExtentWorld, -halfExtentWorld, depthWorld},
             {-halfExtentWorld, halfExtentWorld, depthWorld},
             {halfExtentWorld, halfExtentWorld, depthWorld},
             {halfExtentWorld, -halfExtentWorld, depthWorld}}};
}
/// The square that hides the origin from the whole receiver.
[[nodiscard]] inline ThinEmitterQuad MakeThinBlocker(float32 depthWorld) noexcept
{
    ThinEmitterQuad quad = MakeFacingSquare(THIN_BLOCKER_HALF_EXTENT_WORLD, depthWorld);
    for (math::Vector3& cornerWorld : quad)
    {
        cornerWorld.X += THIN_BLOCKER_OFFSET_WORLD;
    }
    return quad;
}
/// Every quad of `variant`. The blocker takes part only when the variant is Blocked.
[[nodiscard]] inline ThinEmitterQuads MakeThinEmitterQuads(ThinEmitterVariant variant) noexcept
{
    ThinEmitterQuads quads{};
    quads[THIN_RECEIVER_QUAD] = MakeFacingSquare(THIN_RECEIVER_HALF_EXTENT_WORLD, THIN_RECEIVER_DISTANCE_WORLD);
    const float32 scale = variant == ThinEmitterVariant::Control ? WIRE_CONTROL_SCALE : 1;
    for (usize face = 0; face < WIRE_FACE_COUNT; ++face)
    {
        quads[THIN_FIRST_WIRE_QUAD + face] = MakeWireFace(face, scale);
    }
    quads[THIN_BLOCKER_QUAD] = MakeThinBlocker(THIN_BLOCKER_DISTANCE_WORLD);
    return quads;
}
/// Quads of MakeThinEmitterQuads that take part in `variant`.
[[nodiscard]] constexpr usize GetThinEmitterQuadCount(ThinEmitterVariant variant) noexcept
{
    return variant == ThinEmitterVariant::Blocked ? THIN_EMITTER_QUAD_COUNT : THIN_BLOCKER_QUAD;
}
} // namespace ludus::graphics::renderer::testing
