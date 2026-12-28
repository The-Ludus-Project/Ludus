#pragma once

#include "character_assets.h"

#include <ludus/animation/modifiers.hpp>
#include <ludus/animation/pose.hpp>
#include <ludus/content/content.h>
#include <ludus/foundation/math/transform.hpp>

namespace ludus::character_demo
{
inline constexpr float32 MAX_OFFSET_METRES = 2;
inline constexpr float64 CLIP_SECONDS = 2;
inline constexpr float64 DEFAULT_HALF_WINDOW = 0.4;
inline constexpr float64 MIN_HALF_WINDOW = 0.05;
inline constexpr float64 MAX_BEND_RADIANS = 0.35;
inline constexpr float32 POSITION_TOLERANCE_METRES = 0.001F;
inline constexpr std::string_view EDIT_PATH = "character-animation.json";

/// A derived clip on the A5 neutral rig. Distances in metres, angles in radians.
/// The reach goal is a world-space displacement of the unmodified left wrist at PeakSeconds.
struct AnimationEdit final
{
    bool IsWalking = false;
    float64 CarryWeight = 0;
    bool ShouldTurn = false;
    bool ShouldAlign = true;
    float64 PeakSeconds = 1;
    float64 HalfWindowSeconds = DEFAULT_HALF_WINDOW;
    float64 BendRadians = 0;
    foundation::math::Vector3 OffsetWorld{};
    bool ShouldPin = true;
    bool operator==(const AnimationEdit&) const noexcept = default;
};

/// Check the document bounds before converting seconds to timeline indices. Rig feasibility requires Configure.
[[nodiscard]] bool IsValidAnimationEdit(const AnimationEdit& edit) noexcept;

struct EditResult final
{
    const char* ErrorOrNull = nullptr;
    float32 HandError = 0;
    float32 SoleError = 0;
    uint32 Iterations = 0;
};

/// One absolute seek. World points and joint axes come from this same evaluation.
struct EditSample final
{
    foundation::math::Affine3 MeshToWorld;
    foundation::math::Vector3 WristWorld;
    foundation::math::Vector3 ElbowWorld;
    foundation::math::Vector3 AxisWorld;
    foundation::math::Vector3 SoleWorld;
    foundation::math::Affine3 ToolToWorld;
    foundation::math::Vector3 SupportGripWorld;
    float64 ActionSeconds = 0;
};

/// Single-thread scratch. The caller owns the assets and publishes only a fully sampled candidate.
class EditSampler final
{
public:
    [[nodiscard]] bool TryPrepare(const CharacterAssets& assets) noexcept;
    [[nodiscard]] EditResult Configure(const CharacterAssets& assets, const AnimationEdit& edit) noexcept;
    [[nodiscard]] bool TrySample(const CharacterAssets& assets, float64 seconds, EditSample& outSample) noexcept;
    [[nodiscard]] const animation::ComponentPose& GetPose() const noexcept;
    [[nodiscard]] const animation::LocalPose& GetLocal() const noexcept;

private:
    [[nodiscard]] bool sampleSource(const CharacterAssets& assets, float64 seconds, EditSample& outSample) noexcept;
    [[nodiscard]] bool evaluate(const CharacterAssets& assets, EditSample& inoutSample) noexcept;
    static constexpr usize CORRECTION_JOINT_COUNT = 2;
    animation::ModifierPipeline mArm;
    animation::LocalPose mLocal;
    animation::LocalPose mCarry;
    animation::ComponentPose mPose;
    AnimationEdit mEdit;
    foundation::StaticArray<foundation::math::Quaternion, CORRECTION_JOINT_COUNT> mCorrection{};
    foundation::math::Vector3 mSoleLocal{};
    foundation::math::Vector3 mAnchorWorld{};
    uint32 mElbow = 0;
    uint32 mShoulder = 0;
    uint32 mWrist = 0;
    uint32 mFoot = 0;
    uint32 mMainHand = 0;
    uint32 mSupportHand = 0;
    foundation::math::Affine3 mToolToHand;
    foundation::math::Vector3 mGripLocal{};
    uint32 mChest = 0;
    float64 mStrike = 0;
    bool mIsConfigured = false;
};

/// The project owns one bounded, versioned document. A failed read or publication preserves the caller's revision.
[[nodiscard]] content::Status
ReadAnimationEdit(std::string_view root, AnimationEdit& outEdit, content::Digest& outDigest) noexcept;
[[nodiscard]] content::Status SaveAnimationEdit(std::string_view root,
                                                const AnimationEdit& edit,
                                                const content::Digest* expectedOrNull,
                                                content::Digest& outDigest) noexcept;
} // namespace ludus::character_demo
