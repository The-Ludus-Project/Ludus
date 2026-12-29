#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/animation/clip.hpp>
#include <ludus/content/procedural/character/human_motion.h>
#include <ludus/content/procedural/character/human_rig.h>

#include <string_view>

namespace ludus::character_demo
{
using foundation::float32;
using foundation::float64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Clip slots in pose-plan player order.
enum class Motion : uint8
{
    Idle,
    Walk,
    Run,
    RunLate, ///< The run again, entered half a cycle later so either foot can lead.
    Carry,
    Aim,
    Reach,
    Count,
};
inline constexpr usize MOTION_COUNT = static_cast<usize>(Motion::Count);

/// One body build with its skeleton, mesh levels and motions cooked for that skeleton.
struct CharacterAssets final
{
    content::procedural::HumanRig Rig;
    /// One clip per Motion, contiguous as animation::PosePlan borrows them.
    foundation::Array<animation::Clip> Clips;
    /// Authored foot contacts per Motion.
    foundation::StaticArray<foundation::Array<content::procedural::HumanContact>, MOTION_COUNT> Contacts;
};

/// Read the character documents below directory, shape the named build and cook its motions.
/// @param recipe Build recipe relative to directory, such as "builds/neutral.json".
/// @param outAssets Replaced only on success.
/// @return False after logging the document or motion to repair.
[[nodiscard]] bool
TryLoadCharacter(std::string_view directory, std::string_view recipe, CharacterAssets& outAssets) noexcept;
} // namespace ludus::character_demo
