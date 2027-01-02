#include "player_camera_shot.h"

#include "player_view.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/sequencer/binding.hpp>

#include <new>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace camera = gameplay::camera;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
LUDUS_DEFINE_LOG_CATEGORY(LOG_SHOT, "WorldCameraShot");

/// Prepare a clip that holds only perspective sequence cameras.
bool TryPrepareShot(const PlayerSequenceBinding& binding, sequencer::PreparedSequencePlan& outPlan) noexcept
{
    sequence::SequenceDocument document;
    sequence::SequenceContentError error;
    if (sequence::TryDecodeSequence({binding.Clip.GetData(), binding.Clip.GetSize()}, document, error) !=
            sequence::SequenceContentStatus::Success ||
        document.Bindings.IsEmpty() == true)
    {
        return false;
    }
    for (const sequence::SequenceBindingRecord& record : document.Bindings)
    {
        if (record.Kind != sequencer::SequenceBindingKind::SequenceCamera ||
            record.Camera.Lens.Projection == camera::CameraProjection::OrthographicFinite)
        {
            return false;
        }
    }
    // Play preparation compared the clip with the World it was saved for. Cameras need no target of that World.
    sequencer::SequenceSceneCatalog catalog;
    catalog.WorldDocument = document.World.Document;
    catalog.ContentDigest = document.World.ContentDigest;
    catalog.HasContentDigest = document.World.HasContentDigest;
    sequence::SequenceDefinitionView definition;
    sequencer::SequenceDiagnostic diagnostic;
    return sequence::TryMakeSequenceDefinition(document, definition) == sequence::SequenceContentStatus::Success &&
           sequencer::TryPrepareSequencePlan(definition.GetDefinition(),
                                             catalog,
                                             sequence::GetSequenceContentLimits(),
                                             outPlan,
                                             diagnostic) == sequencer::SequenceStatus::Success;
}

float64 GetDistanceSquared(const PlayerSequenceBinding& binding, const math::Vector3d& eyeWorld) noexcept
{
    const math::Vector3 originWorld = binding.PivotToWorld.Translation;
    const math::Vector3d offsetWorld = eyeWorld - math::Vector3d{static_cast<float64>(originWorld.X),
                                                                 static_cast<float64>(originWorld.Y),
                                                                 static_cast<float64>(originWorld.Z)};
    return math::Dot(offsetWorld, offsetWorld);
}
} // namespace

bool TryAimPlayerView(const camera::CameraPose& pose,
                      float32 verticalFov,
                      float32 viewportAspect,
                      graphics::renderer::ViewDescription& inoutView) noexcept
{
    constexpr float32 NEAR_METRES = 0.05F;
    constexpr float32 FAR_METRES = 10000.0F;
    const math::Vector3 positionWorld{static_cast<float32>(pose.Position.X),
                                      static_cast<float32>(pose.Position.Y),
                                      static_cast<float32>(pose.Position.Z)};
    math::Matrix4 worldToView;
    math::Matrix4 viewToClip;
    if (TryBuildPlayerWorldToView(positionWorld, pose.Orientation, worldToView) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(verticalFov, viewportAspect, NEAR_METRES, FAR_METRES, viewToClip) !=
            math::MathStatus::Success)
    {
        return false;
    }
    inoutView.CameraPosition = positionWorld;
    inoutView.CameraForward = math::Rotate(pose.Orientation, {0, 0, -1});
    inoutView.Depth = graphics::renderer::DepthConvention::ReverseZ;
    inoutView.WorldToClip = viewToClip * worldToView;
    return true;
}

struct PlayerCameraShots::State final
{
    struct Shot final
    {
        const PlayerSequenceBinding* Source;
        sequencer::PreparedSequencePlan Plan;
    };
    struct View final
    {
        camera::CameraSample Sample;
        bool HasShot = false;
        [[nodiscard]] friend bool operator==(const View&, const View&) noexcept = default;
    };

    /// Closest shot in reach and nearer than `inoutDistanceSquared`, which receives its distance, or null.
    [[nodiscard]] const Shot* FindClosestOrNull(const math::Vector3d& eyeWorld,
                                                float64& inoutDistanceSquared) const noexcept
    {
        const Shot* closestOrNull = nullptr;
        for (const Shot& shot : Shots)
        {
            const float64 distanceSquared = GetDistanceSquared(*shot.Source, eyeWorld);
            const float64 reach = static_cast<float64>(shot.Source->ReachMetres);
            if (distanceSquared <= reach * reach && distanceSquared < inoutDistanceSquared)
            {
                inoutDistanceSquared = distanceSquared;
                closestOrNull = &shot;
            }
        }
        return closestOrNull;
    }
    /// Seconds from the first to the last frame of a shot.
    [[nodiscard]] static float64 GetDuration(const Shot& shot) noexcept
    {
        return static_cast<float64>(shot.Plan.GetPlaybackEndTick() - 1 - shot.Plan.GetPlaybackStartTick()) /
               static_cast<float64>(shot.Plan.GetTicksPerSecond());
    }

    Array<Shot> Shots;
    const Shot* PlayingOrNull = nullptr;
    float64 StartedSeconds = 0;
    View Accepted;
    View Staged;
    bool HasCompleted = false;
};

PlayerCameraShots::PlayerCameraShots() noexcept = default;
PlayerCameraShots::~PlayerCameraShots() noexcept = default;

bool PlayerCameraShots::Open(const PlayableSnapshot& snapshot) noexcept
{
    UniquePtr<State> candidate;
    for (const PlayerSequenceBinding& binding : snapshot.Sequences)
    {
        if (binding.Objects.IsEmpty() == false)
        {
            continue;
        }
        if (candidate.Get() == nullptr)
        {
            candidate.Reset(new (std::nothrow) State);
            if (candidate.Get() == nullptr)
            {
                return false;
            }
        }
        State::Shot shot;
        shot.Source = &binding;
        if (TryPrepareShot(binding, shot.Plan) == false)
        {
            LUDUS_LOG_ERROR(LOG_SHOT,
                            "{} / Interact Sequence: save a clip with only perspective sequence cameras and prepare "
                            "Play again.",
                            binding.Entity);
            return false;
        }
        if (candidate->Shots.TryAdd(Move(shot)) == false)
        {
            return false;
        }
    }
    mState = Move(candidate);
    return true;
}

float64 PlayerCameraShots::GetReachableDistanceSquared(const math::Vector3d& eyeWorld, float64 limit) const noexcept
{
    float64 distanceSquared = limit;
    if (mState.Get() != nullptr)
    {
        static_cast<void>(mState->FindClosestOrNull(eyeWorld, distanceSquared));
    }
    return distanceSquared;
}

bool PlayerCameraShots::Start(const math::Vector3d& eyeWorld, float64 simulationSeconds) noexcept
{
    if (mState.Get() == nullptr || math::IsFinite(simulationSeconds) == false)
    {
        return false;
    }
    constexpr float64 MAX_REACH = static_cast<float64>(content::scene_format::MAX_PLAYABLE_INTERACT_REACH_METRES);
    float64 distanceSquared = MAX_REACH * MAX_REACH + 1;
    const State::Shot* closestOrNull = mState->FindClosestOrNull(eyeWorld, distanceSquared);
    if (closestOrNull == nullptr)
    {
        return false;
    }
    mState->PlayingOrNull = closestOrNull;
    mState->StartedSeconds = simulationSeconds;
    LUDUS_LOG_INFO(LOG_SHOT, "{} / Interact Sequence camera started.", closestOrNull->Source->Entity);
    return true;
}

void PlayerCameraShots::Stop() noexcept
{
    if (mState.Get() != nullptr)
    {
        mState->PlayingOrNull = nullptr;
    }
}

bool PlayerCameraShots::IsPlaying() const noexcept
{
    return mState.Get() != nullptr && mState->PlayingOrNull != nullptr;
}

float64 PlayerCameraShots::GetShotSeconds(float64 simulationSeconds) const noexcept
{
    return IsPlaying() == true ? math::Clamp(simulationSeconds - mState->StartedSeconds,
                                             0.0,
                                             State::GetDuration(*mState->PlayingOrNull))
                               : 0;
}

void PlayerCameraShots::Seek(float64 seconds, float64 simulationSeconds) noexcept
{
    if (IsPlaying() == false || math::IsFinite(seconds) == false || math::IsFinite(simulationSeconds) == false)
    {
        return;
    }
    const float64 position =
        math::Clamp(GetShotSeconds(simulationSeconds) + seconds, 0.0, State::GetDuration(*mState->PlayingOrNull));
    mState->StartedSeconds = simulationSeconds - position;
}

bool PlayerCameraShots::Stage(float64 simulationSeconds, float32 viewportAspect) noexcept
{
    if (mState.Get() == nullptr)
    {
        return false;
    }
    mState->Staged = {};
    if (mState->PlayingOrNull == nullptr)
    {
        return mState->Staged != mState->Accepted;
    }
    const State::Shot& shot = *mState->PlayingOrNull;
    const uint64 firstTick = shot.Plan.GetPlaybackStartTick();
    const uint64 span = shot.Plan.GetPlaybackEndTick() - 1 - firstTick;
    const float64 ticks = math::Max(simulationSeconds - mState->StartedSeconds, 0.0) *
                          static_cast<float64>(shot.Plan.GetTicksPerSecond());
    if (ticks > static_cast<float64>(span))
    {
        // The last frame was shown. Return to the walking view.
        LUDUS_LOG_INFO(LOG_SHOT, "{} / Interact Sequence camera completed.", shot.Source->Entity);
        mState->HasCompleted = true;
        mState->PlayingOrNull = nullptr;
        return mState->Staged != mState->Accepted;
    }
    const sequencer::SequenceTime time{firstTick + static_cast<uint64>(ticks)};
    sequencer::SequenceCameraSelection selection;
    camera::CameraSample sample;
    if (sequencer::TryEvaluateSequenceCameraSelection(shot.Plan, time, selection) !=
            sequencer::SequenceStatus::Success ||
        sequencer::TryEvaluateSequenceCamera(shot.Plan.GetSequence(),
                                             selection.CameraBindingId,
                                             time,
                                             { .ViewportAspect = viewportAspect },
                                             sample) != sequencer::SequenceStatus::Success)
    {
        LUDUS_LOG_WARN(LOG_SHOT,
                       "{} / Interact Sequence camera stopped. Save the clip and prepare Play again.",
                       shot.Source->Entity);
        mState->PlayingOrNull = nullptr;
        return mState->Staged != mState->Accepted;
    }
    mState->Staged.Sample = sample;
    mState->Staged.HasShot = true;
    return mState->Staged != mState->Accepted;
}

void PlayerCameraShots::Finish(bool hasAcceptedView) noexcept
{
    if (mState.Get() == nullptr)
    {
        return;
    }
    if (hasAcceptedView == true)
    {
        mState->Accepted = mState->Staged;
        return;
    }
    mState->Staged = mState->Accepted;
    if (mState->PlayingOrNull != nullptr)
    {
        LUDUS_LOG_WARN(LOG_SHOT,
                       "{} / Interact Sequence camera stopped. Raster rejected the view.",
                       mState->PlayingOrNull->Source->Entity);
        mState->PlayingOrNull = nullptr;
    }
}

const camera::CameraSample* PlayerCameraShots::GetViewOrNull() const noexcept
{
    return mState.Get() != nullptr && mState->Staged.HasShot == true ? &mState->Staged.Sample : nullptr;
}

bool PlayerCameraShots::HasCompletedShot() const noexcept
{
    return mState.Get() != nullptr && mState->HasCompleted == true;
}
} // namespace ludus::first_person
