#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

/// @file
/// Per-role scene domains: which World classes a Scene is authored to supply to each role, and which classes a pass
/// serves. Both are one word per pass, written by the cooker (render_graph_domains.py) and read by Renderer.
///
/// An intent word holds one bit per role and class, then one declared bit per role. A service word holds one served bit
/// per role and class, then one approximate and one unproved bit per role. The Field class was added after those bits,
/// so its one bit per role follows them all in both words. A zero intent declares nothing, and a zero service was not
/// recorded by the cooker.
namespace ludus::content::render_graph_format
{
/// How a pass uses a World member. Values are serialized bit positions.
// NOLINTNEXTLINE(performance-enum-size): serialized bit positions use explicit 32-bit words.
enum class SceneRole : foundation::uint32
{
    Receiver, ///< Seen directly by the camera.
    Blocker,  ///< Occludes shadow and visibility tests, on or off camera.
    Surface,  ///< Hit by reflected or continued paths, on or off camera.
    Boundary, ///< Supplies the edges that diffract.
};
/// Coverage class of a World member. Values are serialized bit positions.
// NOLINTNEXTLINE(performance-enum-size): serialized bit positions use explicit 32-bit words.
enum class SceneClass : foundation::uint32
{
    Opaque,      ///< Solid triangles.
    Masked,      ///< Triangles with an authored coverage function.
    Transparent, ///< Blended triangles.
    Analytic,    ///< Spheres, unbounded planes and half-planes.
    Voxel,       ///< Cells of placed voxel grids.
    Field,       ///< Bounded signed-distance fields. No feature model exists, so no word names it for Boundary.
};
/// Number of SceneRole values.
inline constexpr foundation::usize SCENE_ROLE_COUNT = 4;
/// Number of SceneClass values.
inline constexpr foundation::usize SCENE_CLASS_COUNT = 6;
/// Classes whose bits are packed together by role at the start of a word: every class before Field.
inline constexpr foundation::usize SCENE_PACKED_CLASS_COUNT = 5;
/// First of the per-role bits that follow the class bits: declared in an intent word, approximate in a service word.
inline constexpr foundation::uint32 SCENE_ROLE_FLAG_SHIFT = SCENE_ROLE_COUNT * SCENE_PACKED_CLASS_COUNT;
/// First of a service word's unproved bits, one per role.
inline constexpr foundation::uint32 SCENE_UNPROVED_SHIFT = SCENE_ROLE_FLAG_SHIFT + SCENE_ROLE_COUNT;
/// First of the Field class bits, one per role.
inline constexpr foundation::uint32 SCENE_FIELD_CLASS_SHIFT = SCENE_UNPROVED_SHIFT + SCENE_ROLE_COUNT;

/// Intent flag for a declared role whose collection filters the shared ray scene at traversal time.
/// These positions are unproved flags in the separate service word.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSceneCollectionBit(SceneRole role) noexcept
{
    return foundation::uint32{1} << (SCENE_UNPROVED_SHIFT + static_cast<foundation::uint32>(role));
}
/// Whether this role queries a collection, including one with no members.
[[nodiscard]] LUDUS_INLINE constexpr bool HasSceneCollection(foundation::uint32 intent, SceneRole role) noexcept
{
    return (intent & GetSceneCollectionBit(role)) != 0;
}
/// Bit of one class in one role, shared by intent and service words.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSceneClassBit(SceneRole role, SceneClass sceneClass) noexcept
{
    return foundation::uint32{1} << (sceneClass == SceneClass::Field
                                         ? SCENE_FIELD_CLASS_SHIFT + static_cast<foundation::uint32>(role)
                                         : static_cast<foundation::uint32>(role) * SCENE_PACKED_CLASS_COUNT +
                                               static_cast<foundation::uint32>(sceneClass));
}
/// Service bit that marks a role as served by an approximation.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSceneApproximateBit(SceneRole role) noexcept
{
    return foundation::uint32{1} << (SCENE_ROLE_FLAG_SHIFT + static_cast<foundation::uint32>(role));
}
/// Service bit that marks a role whose use no declaration establishes.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSceneUnprovedBit(SceneRole role) noexcept
{
    return foundation::uint32{1} << (SCENE_UNPROVED_SHIFT + static_cast<foundation::uint32>(role));
}
/// Bits of every class in one role.
[[nodiscard]] LUDUS_INLINE constexpr foundation::uint32 GetSceneRoleMask(SceneRole role) noexcept
{
    return (((foundation::uint32{1} << SCENE_PACKED_CLASS_COUNT) - 1)
            << (static_cast<foundation::uint32>(role) * SCENE_PACKED_CLASS_COUNT)) |
           GetSceneClassBit(role, SceneClass::Field);
}
/// Whether any renderer can supply a class in a role. Diffracting edges need a feature model, which fields lack.
[[nodiscard]] LUDUS_INLINE constexpr bool HasSceneRoleModel(SceneRole role, SceneClass sceneClass) noexcept
{
    return role != SceneRole::Boundary || sceneClass != SceneClass::Field;
}
/// Whether the Scene declares the role at all. An undeclared role has no intent to compare coverage with.
[[nodiscard]] LUDUS_INLINE constexpr bool IsSceneRoleDeclared(foundation::uint32 intent, SceneRole role) noexcept
{
    return ((intent >> (SCENE_ROLE_FLAG_SHIFT + static_cast<foundation::uint32>(role))) & 1U) != 0;
}
/// Whether a declared role names the class. False for an undeclared role; check IsSceneRoleDeclared first.
[[nodiscard]] LUDUS_INLINE constexpr bool
IsSceneClassIntended(foundation::uint32 intent, SceneRole role, SceneClass sceneClass) noexcept
{
    return (intent & GetSceneClassBit(role, sceneClass)) != 0;
}
/// Whether the pass declares that it serves the class in the role.
[[nodiscard]] LUDUS_INLINE constexpr bool
IsSceneClassServed(foundation::uint32 service, SceneRole role, SceneClass sceneClass) noexcept
{
    return (service & GetSceneClassBit(role, sceneClass)) != 0;
}
/// Whether the pass serves the role by an approximation, such as a shadow map, instead of per-ray or per-pixel tests.
[[nodiscard]] LUDUS_INLINE constexpr bool IsSceneServiceApproximate(foundation::uint32 service, SceneRole role) noexcept
{
    return ((service >> (SCENE_ROLE_FLAG_SHIFT + static_cast<foundation::uint32>(role))) & 1U) != 0;
}
/// Whether the pass may serve the role although no declaration establishes which classes.
[[nodiscard]] LUDUS_INLINE constexpr bool IsSceneServiceUnproved(foundation::uint32 service, SceneRole role) noexcept
{
    return ((service >> (SCENE_UNPROVED_SHIFT + static_cast<foundation::uint32>(role))) & 1U) != 0;
}
/// Whether an intent word has no unknown bits, names classes only for declared roles and asks no field for edges.
[[nodiscard]] LUDUS_INLINE constexpr bool IsSceneIntentAdmitted(foundation::uint32 intent) noexcept
{
    for (foundation::uint32 index = 0; index < SCENE_ROLE_COUNT; ++index)
    {
        const SceneRole role = static_cast<SceneRole>(index);
        if (IsSceneRoleDeclared(intent, role) == false &&
            (intent & (GetSceneRoleMask(role) | GetSceneCollectionBit(role))) != 0)
        {
            return false;
        }
    }
    return (intent & (GetSceneCollectionBit(SceneRole::Boundary) |
                      GetSceneClassBit(SceneRole::Boundary, SceneClass::Field))) == 0;
}
/// Whether a service word claims no edges of fields, and qualifies as approximate only a role it serves and as unproved
/// only a role it does not claim to serve.
[[nodiscard]] LUDUS_INLINE constexpr bool IsSceneServiceAdmitted(foundation::uint32 service) noexcept
{
    for (foundation::uint32 index = 0; index < SCENE_ROLE_COUNT; ++index)
    {
        const SceneRole role = static_cast<SceneRole>(index);
        const bool isServed = (service & GetSceneRoleMask(role)) != 0;
        if ((IsSceneServiceApproximate(service, role) == true && isServed == false) ||
            (IsSceneServiceUnproved(service, role) == true && isServed == true))
        {
            return false;
        }
    }
    return IsSceneClassServed(service, SceneRole::Boundary, SceneClass::Field) == false;
}
} // namespace ludus::content::render_graph_format
