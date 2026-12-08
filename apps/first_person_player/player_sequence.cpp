#include "player_sequence.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <new>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
LUDUS_DEFINE_LOG_CATEGORY(LOG_SEQUENCE, "WorldSequence");

bool MatchesEntity(const sequence::SequenceBindingRecord& binding, std::string_view entity) noexcept
{
    if (binding.Kind == sequencer::SequenceBindingKind::LegacyWorldObject)
    {
        return binding.LegacyKey.View() == entity;
    }
    identity::Uuid object;
    return binding.Kind == sequencer::SequenceBindingKind::WorldObject && binding.SubobjectKey == 0 &&
           identity::TryParseUuid(entity.data(), entity.size(), identity::UuidPolicy::RequireVersion4, object) ==
               identity::UuidStatus::Success &&
           binding.Object.Value == object;
}
} // namespace

struct PlayerSequences::State final
{
    struct Part final
    {
        usize ObjectIndex = 0;
        math::Affine3 RestToWorld;
        math::Affine3 PreviousToWorld;
    };

    struct Clip final
    {
        const PlayerSequenceBinding* Source;
        sequencer::PreparedSequence Sampler;
        Array<Part> Parts;
        uint64 Binding = 0;
        uint64 FirstTick = 0;
        uint64 LastTick = 0;
        uint32 TicksPerSecond = 0;
        float64 StartedSeconds = 0;
        bool IsRunning = false;
        bool IsFinished = false;
        bool HasStagedPose = false;
        bool HasStagedEnd = false;
    };

    Array<Clip> Clips;
};

PlayerSequences::PlayerSequences() noexcept = default;
PlayerSequences::~PlayerSequences() noexcept = default;

bool PlayerSequences::Open(const PlayableSnapshot& snapshot, const PlayerScene& scene) noexcept
{
    if (snapshot.Sequences.IsEmpty() == true)
    {
        mState.Reset();
        return true;
    }
    UniquePtr<State> candidate;
    candidate.Reset(new (std::nothrow) State);
    if (candidate.Get() == nullptr || candidate->Clips.TryEnsureCapacity(snapshot.Sequences.GetSize()) == false)
    {
        return false;
    }
    for (const PlayerSequenceBinding& binding : snapshot.Sequences)
    {
        sequence::SequenceDocument document;
        sequence::SequenceContentError error;
        if (sequence::TryDecodeSequence({binding.Clip.GetData(), binding.Clip.GetSize()}, document, error) !=
                sequence::SequenceContentStatus::Success ||
            document.Tracks.GetSize() != 1 || document.Bindings.GetSize() != 1 ||
            document.Tracks[0].Channel != sequencer::SequenceChannel::Rotation ||
            document.Tracks[0].IsEnabled == false || MatchesEntity(document.Bindings[0], binding.Entity) == false)
        {
            LUDUS_LOG_ERROR(LOG_SEQUENCE,
                            "{} / Interact Sequence: save its rotation clip and prepare Play again.",
                            binding.Entity);
            return false;
        }
        State::Clip clip;
        clip.Source = &binding;
        const sequence::SequenceTrackRecord& track = document.Tracks[0];
        const sequencer::SequenceObjectTrack object
        {
            .BindingId = track.BindingId,
            .RotationKeys = {document.RotationKeys.GetData() + track.KeyOffset, track.KeyCount},
        };
        clip.Binding = track.BindingId;
        clip.FirstTick = document.PlaybackStartTick;
        clip.LastTick = document.PlaybackEndTick - 1;
        clip.TicksPerSecond = document.TicksPerSecond;
        if (sequencer::TryPrepareSequence({ .Objects = {&object, 1} }, {}, clip.Sampler) !=
                sequencer::SequenceStatus::Success ||
            clip.Parts.TryEnsureCapacity(binding.Objects.GetSize()) == false)
        {
            return false;
        }
        for (usize index : binding.Objects)
        {
            if (index >= scene.Items.GetSize() ||
                clip.Parts.TryAdd({index, scene.Items[index].MeshToWorld, scene.Items[index].MeshToWorld}) == false)
            {
                return false;
            }
        }
        if (candidate->Clips.TryAdd(Move(clip)) == false)
        {
            return false;
        }
    }
    mState = Move(candidate);
    return true;
}

bool PlayerSequences::Interact(math::Vector3d eyeWorld,
                               float64 simulationSeconds,
                               float64 otherDistanceSquared) noexcept
{
    if (mState.Get() == nullptr || math::IsFinite(simulationSeconds) == false)
    {
        return false;
    }
    State::Clip* closestOrNull = nullptr;
    float64 bestDistanceSquared = otherDistanceSquared;
    for (State::Clip& clip : mState->Clips)
    {
        if (clip.IsFinished == true)
        {
            continue;
        }
        const math::Vector3 originWorld = clip.Source->PivotToWorld.Translation;
        const math::Vector3d offsetWorld = eyeWorld - math::Vector3d{static_cast<float64>(originWorld.X),
                                                                     static_cast<float64>(originWorld.Y),
                                                                     static_cast<float64>(originWorld.Z)};
        const float64 distanceSquared = math::Dot(offsetWorld, offsetWorld);
        const float64 reach = static_cast<float64>(clip.Source->ReachMetres);
        if (distanceSquared <= reach * reach && distanceSquared < bestDistanceSquared)
        {
            bestDistanceSquared = distanceSquared;
            closestOrNull = &clip;
        }
    }
    if (closestOrNull == nullptr)
    {
        return false;
    }
    if (closestOrNull->IsRunning == false)
    {
        closestOrNull->StartedSeconds = simulationSeconds;
        closestOrNull->IsRunning = true;
        LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence started.", closestOrNull->Source->Entity);
    }
    return true;
}

bool PlayerSequences::Stage(float64 simulationSeconds, PlayerScene& inoutScene) noexcept
{
    if (mState.Get() == nullptr || math::IsFinite(simulationSeconds) == false)
    {
        return false;
    }
    bool hasChanges = false;
    for (State::Clip& clip : mState->Clips)
    {
        if (clip.IsRunning == false)
        {
            continue;
        }
        const uint64 span = clip.LastTick - clip.FirstTick;
        const float64 ticks =
            math::Max(simulationSeconds - clip.StartedSeconds, 0.0) * static_cast<float64>(clip.TicksPerSecond);
        const uint64 offset = ticks >= static_cast<float64>(span) ? span : static_cast<uint64>(ticks);
        sequencer::SequenceObjectSample sample;
        if (sequencer::TryEvaluateSequenceObject(clip.Sampler, clip.Binding, {clip.FirstTick + offset}, sample) !=
            sequencer::SequenceStatus::Success)
        {
            clip.IsRunning = false;
            LUDUS_LOG_WARN(LOG_SEQUENCE,
                           "{} / Interact Sequence stopped. Save the clip and prepare Play again.",
                           clip.Source->Entity);
            continue;
        }
        const math::Affine3 rotatedToWorld =
            math::Compose(clip.Source->PivotToWorld, math::ToAffine3(sample.TransformLocal));
        const math::Affine3 restWorldToPosedWorld = math::Compose(rotatedToWorld, clip.Source->WorldToRest);
        bool hasChangedPose = false;
        for (State::Part& part : clip.Parts)
        {
            math::Affine3& meshToWorld = inoutScene.Items[part.ObjectIndex].MeshToWorld;
            part.PreviousToWorld = meshToWorld;
            meshToWorld = math::Compose(restWorldToPosedWorld, part.RestToWorld);
            hasChangedPose = hasChangedPose == true || meshToWorld != part.PreviousToWorld;
        }
        clip.HasStagedPose = hasChangedPose;
        clip.HasStagedEnd = offset == span;
        if (hasChangedPose == false && clip.HasStagedEnd == true)
        {
            clip.IsRunning = false;
            clip.IsFinished = true;
            LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence completed.", clip.Source->Entity);
        }
        hasChanges = hasChanges == true || hasChangedPose == true;
    }
    return hasChanges;
}

bool PlayerSequences::HasCompletedClip() const noexcept
{
    if (mState.Get() != nullptr)
    {
        for (const State::Clip& clip : mState->Clips)
        {
            if (clip.IsFinished == true)
            {
                return true;
            }
        }
    }
    return false;
}

void PlayerSequences::Finish(bool hasAcceptedScene, PlayerScene& inoutScene) noexcept
{
    for (State::Clip& clip : mState->Clips)
    {
        if (clip.HasStagedPose == false)
        {
            continue;
        }
        if (hasAcceptedScene == false)
        {
            for (const State::Part& part : clip.Parts)
            {
                inoutScene.Items[part.ObjectIndex].MeshToWorld = part.PreviousToWorld;
            }
            clip.IsRunning = false;
            LUDUS_LOG_WARN(LOG_SEQUENCE,
                           "{} / Interact Sequence stopped. Raster rejected the pose.",
                           clip.Source->Entity);
        }
        else if (clip.HasStagedEnd == true)
        {
            clip.IsRunning = false;
            clip.IsFinished = true;
            LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence completed.", clip.Source->Entity);
        }
        clip.HasStagedPose = false;
    }
}
} // namespace ludus::first_person
