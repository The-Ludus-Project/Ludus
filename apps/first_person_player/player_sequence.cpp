#include "player_sequence.h"

#include <ludus/content/sequence_content/sequence_content.h>
#include <ludus/foundation/logging/log.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/traversal/walking_controller.h>

#include <new>

namespace ludus::first_person
{
namespace
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
LUDUS_DEFINE_LOG_CATEGORY(LOG_SEQUENCE, "WorldSequence");

math::Vector3d Widen(math::Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

bool ArePosesEqual(const gameplay::traversal::ColliderGroupPose& first,
                   const gameplay::traversal::ColliderGroupPose& second) noexcept
{
    const bool isSameRotation = first.Rotation == second.Rotation ||
                                (first.Rotation.X == -second.Rotation.X && first.Rotation.Y == -second.Rotation.Y &&
                                 first.Rotation.Z == -second.Rotation.Z && first.Rotation.W == -second.Rotation.W);
    return first.TranslationWorld == second.TranslationWorld && isSameRotation == true;
}

bool HasSimilarityFrame(const math::Affine3& frame) noexcept
{
    if (math::IsFinite(frame) == false)
    {
        return false;
    }
    const math::Vector3d column0 = Widen(frame.Columns[0]);
    const math::Vector3d column1 = Widen(frame.Columns[1]);
    const math::Vector3d column2 = Widen(frame.Columns[2]);
    const float64 lengthSquared0 = math::Dot(column0, column0);
    const float64 lengthSquared1 = math::Dot(column1, column1);
    const float64 lengthSquared2 = math::Dot(column2, column2);
    constexpr float64 FRAME_TOLERANCE = 1.0e-3;
    if (lengthSquared0 <= 0.0 || math::IsFinite(lengthSquared0) == false ||
        math::Abs(lengthSquared1 - lengthSquared0) > FRAME_TOLERANCE * lengthSquared0 ||
        math::Abs(lengthSquared2 - lengthSquared0) > FRAME_TOLERANCE * lengthSquared0)
    {
        return false;
    }
    return math::Abs(math::Dot(column0, column1)) <= FRAME_TOLERANCE * lengthSquared0 &&
           math::Abs(math::Dot(column1, column2)) <= FRAME_TOLERANCE * lengthSquared0 &&
           math::Abs(math::Dot(column2, column0)) <= FRAME_TOLERANCE * lengthSquared0;
}

bool TryExtractRigidPose(const math::Affine3& frame, gameplay::traversal::ColliderGroupPose& outPose) noexcept
{
    if (math::IsFinite(frame) == false)
    {
        return false;
    }
    math::Vector3d column0 = Widen(frame.Columns[0]);
    math::Vector3d column1 = Widen(frame.Columns[1]);
    math::Vector3d column2 = Widen(frame.Columns[2]);
    constexpr float64 RIGID_TOLERANCE = 1.0e-3;
    const float64 lengthSquared0 = math::Dot(column0, column0);
    const float64 lengthSquared1 = math::Dot(column1, column1);
    const float64 lengthSquared2 = math::Dot(column2, column2);
    if (math::Abs(lengthSquared0 - 1.0) > RIGID_TOLERANCE || math::Abs(lengthSquared1 - 1.0) > RIGID_TOLERANCE ||
        math::Abs(lengthSquared2 - 1.0) > RIGID_TOLERANCE || math::Abs(math::Dot(column0, column1)) > RIGID_TOLERANCE ||
        math::Abs(math::Dot(column1, column2)) > RIGID_TOLERANCE ||
        math::Abs(math::Dot(column2, column0)) > RIGID_TOLERANCE)
    {
        return false;
    }
    const float64 determinant = math::Dot(column0, math::Cross(column1, column2));
    if (determinant <= 0.0)
    {
        return false;
    }
    // Gram-Schmidt orthonormalization in float64 removes float32 composition drift before quaternion conversion.
    column0 = column0 * (1.0 / math::Sqrt(lengthSquared0));
    column1 = column1 - column0 * math::Dot(column0, column1);
    const float64 orthoLength1 = math::Length(column1);
    if (orthoLength1 <= 0.0)
    {
        return false;
    }
    column1 = column1 * (1.0 / orthoLength1);
    column2 = math::Cross(column0, column1);

    // Shepperd's method: branch on the largest diagonal term of the proper rotation matrix to avoid a small divisor.
    // Reference: Stanley W. Shepperd, "Quaternion from Rotation Matrix", Journal of Guidance and Control,
    // Vol. 1, No. 3, 1978, pp. 223-224 (doi:10.2514/3.55767b).
    const float64 m00 = column0.X;
    const float64 m10 = column0.Y;
    const float64 m20 = column0.Z;
    const float64 m01 = column1.X;
    const float64 m11 = column1.Y;
    const float64 m21 = column1.Z;
    const float64 m02 = column2.X;
    const float64 m12 = column2.Y;
    const float64 m22 = column2.Z;
    const float64 trace = m00 + m11 + m22;
    constexpr float64 QUARTER = 0.25;
    float64 x = 0.0;
    float64 y = 0.0;
    float64 z = 0.0;
    float64 w = 1.0;
    if (trace > 0.0)
    {
        const float64 root = math::Sqrt(trace + 1.0) * 2.0;
        w = QUARTER * root;
        x = (m21 - m12) / root;
        y = (m02 - m20) / root;
        z = (m10 - m01) / root;
    }
    else if (m00 > m11 && m00 > m22)
    {
        const float64 root = math::Sqrt(1.0 + m00 - m11 - m22) * 2.0;
        x = QUARTER * root;
        w = (m21 - m12) / root;
        y = (m01 + m10) / root;
        z = (m02 + m20) / root;
    }
    else if (m11 > m22)
    {
        const float64 root = math::Sqrt(1.0 + m11 - m00 - m22) * 2.0;
        y = QUARTER * root;
        w = (m02 - m20) / root;
        x = (m01 + m10) / root;
        z = (m12 + m21) / root;
    }
    else
    {
        const float64 root = math::Sqrt(1.0 + m22 - m00 - m11) * 2.0;
        z = QUARTER * root;
        w = (m10 - m01) / root;
        x = (m02 + m20) / root;
        y = (m12 + m21) / root;
    }
    const float64 norm = math::Sqrt(x * x + y * y + z * z + w * w);
    if (norm <= 0.0 || math::IsFinite(norm) == false)
    {
        return false;
    }
    const float64 sign = w < 0.0 ? -1.0 : 1.0;
    const float64 inverseNorm = sign / norm;
    outPose.TranslationWorld = Widen(frame.Translation);
    outPose.Rotation = {static_cast<float32>(x * inverseNorm),
                        static_cast<float32>(y * inverseNorm),
                        static_cast<float32>(z * inverseNorm),
                        static_cast<float32>(w * inverseNorm)};
    return true;
}

bool HasColliderObject(const PlayableSnapshot& snapshot, const PlayerSequenceBinding& binding) noexcept
{
    for (const usize objectIndex : binding.Objects)
    {
        for (const usize colliderIndex : snapshot.ColliderObjects)
        {
            if (objectIndex == colliderIndex)
            {
                return true;
            }
        }
    }
    return false;
}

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
        gameplay::traversal::ColliderGroupPose AcceptedPose{};
        gameplay::traversal::ColliderGroupPose StagedPose{};
        uint64 Binding = 0;
        uint64 FirstTick = 0;
        uint64 LastTick = 0;
        uint32 TicksPerSecond = 0;
        uint32 ColliderGroup = 0;
        float64 StartedSeconds = 0;
        float64 BlockedAtSeconds = 0;
        float64 StagedSimulationSeconds = 0;
        bool IsRunning = false;
        bool IsFinished = false;
        bool IsBlocked = false;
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
        if (binding.Objects.IsEmpty() == true)
        {
            // PlayerCameraShots owns clips that move only the camera.
            continue;
        }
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
        if (HasColliderObject(snapshot, binding) == true)
        {
            math::Affine3 restToWorld;
            if (math::TryInverse(binding.WorldToRest, restToWorld) != math::MathStatus::Success ||
                HasSimilarityFrame(binding.PivotToWorld) == false || HasSimilarityFrame(restToWorld) == false)
            {
                LUDUS_LOG_ERROR(
                    LOG_SEQUENCE,
                    "{} / Interact Sequence: moving Static Collider cannot follow a non-uniformly scaled or "
                    "sheared parent. Set the parent's scale to uniform values or remove Static Collider from "
                    "the animated assembly.",
                    binding.Entity);
                return false;
            }
            clip.ColliderGroup = GetSequenceColliderGroup(binding);
        }
        if (candidate->Clips.TryAdd(Move(clip)) == false)
        {
            return false;
        }
    }
    mState = Move(candidate);
    return true;
}

bool PlayerSequences::Interact(const SequenceInteraction& interaction) noexcept
{
    if (mState.Get() == nullptr || math::IsFinite(interaction.SimulationSeconds) == false)
    {
        return false;
    }
    State::Clip* closestOrNull = nullptr;
    float64 bestDistanceSquared = interaction.OtherDistanceSquared;
    for (State::Clip& clip : mState->Clips)
    {
        if (clip.IsFinished == true)
        {
            continue;
        }
        const math::Vector3 originWorld = clip.Source->PivotToWorld.Translation;
        const math::Vector3d offsetWorld = interaction.EyeWorld - math::Vector3d{static_cast<float64>(originWorld.X),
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
        closestOrNull->StartedSeconds = interaction.SimulationSeconds;
        closestOrNull->IsRunning = true;
        LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence started.", closestOrNull->Source->Entity);
    }
    return true;
}

bool PlayerSequences::Stage(float64 simulationSeconds,
                            PlayerScene& inoutScene,
                            const gameplay::traversal::WalkingController& walk) noexcept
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
        const float64 sampleSeconds = clip.IsBlocked == true ? clip.BlockedAtSeconds : simulationSeconds;
        const float64 ticks =
            math::Max(sampleSeconds - clip.StartedSeconds, 0.0) * static_cast<float64>(clip.TicksPerSecond);
        const uint64 offset = ticks >= static_cast<float64>(span) ? span : static_cast<uint64>(ticks);
        sequencer::SequenceObjectSample sample;
        if (sequencer::TryEvaluateSequenceObject(clip.Sampler, clip.Binding, {clip.FirstTick + offset}, sample) !=
            sequencer::SequenceStatus::Success)
        {
            clip.IsRunning = false;
            clip.IsBlocked = false;
            LUDUS_LOG_WARN(LOG_SEQUENCE,
                           "{} / Interact Sequence stopped. Save the clip and prepare Play again.",
                           clip.Source->Entity);
            continue;
        }
        const math::Affine3 rotatedToWorld =
            math::Compose(clip.Source->PivotToWorld, math::ToAffine3(sample.TransformLocal));
        const math::Affine3 restWorldToPosedWorld = math::Compose(rotatedToWorld, clip.Source->WorldToRest);
        bool hasChangedCollider = false;
        if (clip.ColliderGroup != 0)
        {
            gameplay::traversal::ColliderGroupPose candidatePose;
            if (TryExtractRigidPose(restWorldToPosedWorld, candidatePose) == false)
            {
                clip.IsRunning = false;
                clip.IsBlocked = false;
                clip.HasStagedPose = false;
                clip.HasStagedEnd = false;
                LUDUS_LOG_WARN(LOG_SEQUENCE,
                               "{} / Interact Sequence stopped. The moving Static Collider pose is not rigid; set its "
                               "parent's scale to uniform values and prepare Play again.",
                               clip.Source->Entity);
                continue;
            }
            hasChangedCollider = ArePosesEqual(candidatePose, clip.AcceptedPose) == false;
            if (hasChangedCollider == true && walk.CanSetGroupPose(clip.ColliderGroup, candidatePose) == false)
            {
                clip.HasStagedPose = false;
                clip.HasStagedEnd = false;
                if (clip.IsBlocked == false)
                {
                    clip.IsBlocked = true;
                    clip.BlockedAtSeconds = simulationSeconds;
                    LUDUS_LOG_INFO(LOG_SEQUENCE,
                                   "{} / Interact Sequence paused while the player blocks the moving collider.",
                                   clip.Source->Entity);
                }
                continue;
            }
            if (clip.IsBlocked == true)
            {
                clip.StartedSeconds += math::Max(simulationSeconds - clip.BlockedAtSeconds, 0.0);
                clip.IsBlocked = false;
            }
            clip.StagedPose = candidatePose;
            clip.StagedSimulationSeconds = simulationSeconds;
        }
        bool hasChangedPose = false;
        for (State::Part& part : clip.Parts)
        {
            math::Affine3& meshToWorld = inoutScene.Items[part.ObjectIndex].MeshToWorld;
            part.PreviousToWorld = meshToWorld;
            meshToWorld = math::Compose(restWorldToPosedWorld, part.RestToWorld);
            hasChangedPose = hasChangedPose == true || meshToWorld != part.PreviousToWorld;
        }
        clip.HasStagedPose = hasChangedPose == true || hasChangedCollider == true;
        clip.HasStagedEnd = offset == span;
        if (clip.HasStagedPose == false && clip.HasStagedEnd == true)
        {
            clip.IsRunning = false;
            clip.IsFinished = true;
            LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence completed.", clip.Source->Entity);
        }
        hasChanges = hasChanges == true || clip.HasStagedPose == true;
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

void PlayerSequences::Finish(bool hasAcceptedScene,
                             PlayerScene& inoutScene,
                             gameplay::traversal::WalkingController& inoutWalk) noexcept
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
            clip.IsBlocked = false;
            LUDUS_LOG_WARN(LOG_SEQUENCE,
                           "{} / Interact Sequence stopped. Raster rejected the pose.",
                           clip.Source->Entity);
        }
        else if (clip.ColliderGroup != 0 && inoutWalk.SetGroupPose(clip.ColliderGroup, clip.StagedPose) == false)
        {
            for (const State::Part& part : clip.Parts)
            {
                inoutScene.Items[part.ObjectIndex].MeshToWorld = part.PreviousToWorld;
            }
            if (clip.IsBlocked == false)
            {
                clip.IsBlocked = true;
                clip.BlockedAtSeconds = clip.StagedSimulationSeconds;
                LUDUS_LOG_INFO(LOG_SEQUENCE,
                               "{} / Interact Sequence paused while the player blocks the moving collider.",
                               clip.Source->Entity);
            }
        }
        else
        {
            if (clip.ColliderGroup != 0)
            {
                clip.AcceptedPose = clip.StagedPose;
            }
            if (clip.HasStagedEnd == true)
            {
                clip.IsRunning = false;
                clip.IsFinished = true;
                LUDUS_LOG_INFO(LOG_SEQUENCE, "{} / Interact Sequence completed.", clip.Source->Entity);
            }
        }
        clip.HasStagedPose = false;
    }
}
} // namespace ludus::first_person
