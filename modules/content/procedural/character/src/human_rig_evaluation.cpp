#include "internal/human_rig_model.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/animation/pose.hpp>

// Linear blend skinning, inverse binds and palette order follow Animation's contract:
// docs/architecture/skeletal-animation.md#a0-skeleton-and-pose-foundation.

namespace ludus::content::procedural::human
{
namespace
{
using animation::AnimationStatus;
using animation::SkeletonJointRecord;
using foundation::Array;
using namespace foundation::math;

/// Shortest bone, in metres, that defines a direction.
constexpr float64 MIN_BONE_METRES = 1e-4;
/// Smallest sine between a bone and its pole that defines a frame.
constexpr float64 MIN_POLE_SINE = 1e-3;

GenerationStatus RejectFrame(const RigJoint& joint, const BrokenLimit& broken, HumanRigReport& outReport) noexcept
{
    outReport.Subject = joint.Id;
    outReport.Value = broken.Value;
    outReport.Limit = broken.Limit;
    return RejectRig(HumanRigDocument::Rig,
                     HumanRigIssue::DegenerateFrame,
                     GenerationStatus::ConstraintFailed,
                     outReport);
}

GenerationStatus RejectAnimation(HumanRigIssue issue, AnimationStatus animation, HumanRigReport& outReport) noexcept
{
    outReport.Animation = animation;
    return RejectRig(HumanRigDocument::Rig,
                     issue,
                     animation == AnimationStatus::OutOfMemory ? GenerationStatus::OutOfMemory
                                                               : GenerationStatus::ConstraintFailed,
                     outReport);
}

Vector3 MinimizeCorner(Vector3 corner, Vector3 point) noexcept
{
    return {Min(corner.X, point.X), Min(corner.Y, point.Y), Min(corner.Z, point.Z)};
}

Vector3 MaximizeCorner(Vector3 corner, Vector3 point) noexcept
{
    return {Max(corner.X, point.X), Max(corner.Y, point.Y), Max(corner.Z, point.Z)};
}

usize FindInfluence(const RigInfluences& influences, uint32 joint) noexcept
{
    usize slot = 0;
    while (slot < influences.Count && influences.Joints[slot] != joint)
    {
        ++slot;
    }
    return slot;
}

// Give the moved weight to the correction's target joint, keeping the joint order. False when the vertex already has
// the most influences.
bool TryAddInfluence(const RigCorrection& correction, float64 weight, RigInfluences& inoutInfluences) noexcept
{
    const uint32 joint = correction.To;
    const usize existing = FindInfluence(inoutInfluences, joint);
    if (existing < inoutInfluences.Count)
    {
        inoutInfluences.Weights[existing] += weight;
        return true;
    }
    if (inoutInfluences.Count == MAX_HUMAN_INFLUENCES)
    {
        return false;
    }
    usize slot = inoutInfluences.Count;
    while (slot > 0 && inoutInfluences.Joints[slot - 1] > joint)
    {
        inoutInfluences.Joints[slot] = inoutInfluences.Joints[slot - 1];
        inoutInfluences.Weights[slot] = inoutInfluences.Weights[slot - 1];
        --slot;
    }
    inoutInfluences.Joints[slot] = joint;
    inoutInfluences.Weights[slot] = weight;
    ++inoutInfluences.Count;
    return true;
}

void RemoveInfluence(usize slot, RigInfluences& inoutInfluences) noexcept
{
    for (usize i = slot + 1; i < inoutInfluences.Count; ++i)
    {
        inoutInfluences.Joints[i - 1] = inoutInfluences.Joints[i];
        inoutInfluences.Weights[i - 1] = inoutInfluences.Weights[i];
    }
    --inoutInfluences.Count;
}

GenerationStatus
ApplyCorrections(const RigModel& model, Array<RigInfluences>& inoutInfluences, HumanRigReport& outReport) noexcept
{
    for (const RigCorrection& correction : model.Corrections)
    {
        for (const uint32 v : correction.Vertices)
        {
            RigInfluences& influences = inoutInfluences[v];
            const usize source = FindInfluence(influences, correction.From);
            bool isValid = source < influences.Count;
            if (isValid == true)
            {
                const float64 moved = influences.Weights[source] * correction.Fraction;
                influences.Weights[source] -= moved;
                if (influences.Weights[source] <= 0)
                {
                    RemoveInfluence(source, influences);
                }
                isValid = TryAddInfluence(correction, moved, influences);
            }
            if (isValid == false)
            {
                outReport.Subject = correction.Id;
                outReport.Element = v;
                return RejectRig(HumanRigDocument::Rig,
                                 HumanRigIssue::InvalidCorrection,
                                 GenerationStatus::InvalidInput,
                                 outReport);
            }
        }
    }
    return GenerationStatus::Success;
}

// The canonical level keeps every vertex, so its level and canonical indices agree.
bool TryTransferLevel(const RigLevel& level,
                      bool isFull,
                      const Array<RigInfluences>& influences,
                      usize jointCount,
                      SkinTransfer& outLevel) noexcept
{
    Array<uint32> levelVertices;
    StaticArray<uint32, MAX_HUMAN_GUIDES> palette{};
    StaticArray<bool, MAX_HUMAN_GUIDES> isUsed{};
    if (levelVertices.TryResize(influences.GetSize(), isFull == true ? 0 : NO_INDEX) == false ||
        outLevel.Indices.TryEnsureCapacity(level.Faces.GetSize() * CORNERS) == false)
    {
        return false;
    }
    for (const Triangle& face : level.Faces)
    {
        for (const uint32 corner : face)
        {
            levelVertices[corner] = 0;
        }
    }
    for (usize v = 0; v < levelVertices.GetSize(); ++v)
    {
        if (levelVertices[v] == NO_INDEX)
        {
            continue;
        }
        levelVertices[v] = static_cast<uint32>(outLevel.SourceVertices.GetSize());
        if (outLevel.SourceVertices.TryAdd(static_cast<uint32>(v)) == false)
        {
            return false;
        }
        for (usize i = 0; i < influences[v].Count; ++i)
        {
            isUsed[influences[v].Joints[i]] = true;
        }
    }
    for (const Triangle& face : level.Faces)
    {
        for (const uint32 corner : face)
        {
            if (outLevel.Indices.TryAdd(levelVertices[corner]) == false)
            {
                return false;
            }
        }
    }
    for (uint32 j = 0; j < jointCount; ++j)
    {
        if (isUsed[j] == true)
        {
            palette[j] = static_cast<uint32>(outLevel.Palette.GetSize());
            if (outLevel.Palette.TryAdd(j) == false)
            {
                return false;
            }
        }
    }
    if (outLevel.Vertices.TryResize(outLevel.SourceVertices.GetSize()) == false)
    {
        return false;
    }
    for (usize v = 0; v < outLevel.Vertices.GetSize(); ++v)
    {
        const RigInfluences& source = influences[outLevel.SourceVertices[v]];
        float64 sum = 0;
        for (usize i = 0; i < source.Count; ++i)
        {
            sum += source.Weights[i];
        }
        for (usize i = 0; i < source.Count; ++i)
        {
            outLevel.Vertices[v].Palette[i] = static_cast<uint16>(palette[source.Joints[i]]);
            outLevel.Vertices[v].Weights[i] = static_cast<float32>(source.Weights[i] / sum);
        }
    }
    outLevel.Id = level.Id;
    return true;
}

Vector3d ToFamilySpace(const JointFrame& frame, Vector3d position) noexcept
{
    return frame.Origin + (frame.X * position.X) + (frame.Y * position.Y) + (frame.Z * position.Z);
}

/// The unit rotation of a frame, with columns X, Y and Z.
bool TryReadRotation(const JointFrame& frame, Quaternion& outRotation) noexcept
{
    return TryToRotation(Matrix3{{ToSingle(frame.X), ToSingle(frame.Y), ToSingle(frame.Z)}}, outRotation) ==
           MathStatus::Success;
}

GenerationStatus TryPlaceJoint(const RigModel& model,
                               usize index,
                               const Array<Vector3d>& guides,
                               JointFrame& outFrame,
                               HumanRigReport& outReport) noexcept
{
    const RigJoint& joint = model.Joints[index];
    const Vector3d guide = guides[joint.Guide];
    Vector3d bone;
    if (joint.Aim != NO_INDEX)
    {
        bone = guides[model.Joints[joint.Aim].Guide] - guide;
    }
    else if (joint.Parent != NO_PARENT)
    {
        bone = guide - guides[model.Joints[joint.Parent].Guide];
    }
    const float64 length = Length(bone);
    if (length < MIN_BONE_METRES)
    {
        return RejectFrame(joint, { .Value = length, .Limit = MIN_BONE_METRES }, outReport);
    }
    outFrame.Y = bone * (1 / length);
    const float64 poleLength = Length(joint.Pole);
    const Vector3d side = Cross(outFrame.Y, joint.Pole);
    const float64 sine = poleLength > 0 ? Length(side) / poleLength : 0;
    if (sine < MIN_POLE_SINE)
    {
        return RejectFrame(joint, { .Value = sine, .Limit = MIN_POLE_SINE }, outReport);
    }
    outFrame.X = side * (1 / Length(side));
    outFrame.Z = Cross(outFrame.X, outFrame.Y);
    outFrame.Origin = guide;
    outFrame.Origin = ToFamilySpace(outFrame, joint.Offset);
    return GenerationStatus::Success;
}
} // namespace

Vector3 ToSingle(Vector3d value) noexcept
{
    return {static_cast<float32>(value.X), static_cast<float32>(value.Y), static_cast<float32>(value.Z)};
}

Vector3d ToDouble(Vector3 value) noexcept
{
    return {static_cast<float64>(value.X), static_cast<float64>(value.Y), static_cast<float64>(value.Z)};
}

Vector3d ToJointSpace(const JointFrame& frame, Vector3d position) noexcept
{
    const Vector3d offset = position - frame.Origin;
    return {Dot(frame.X, offset), Dot(frame.Y, offset), Dot(frame.Z, offset)};
}

Vector3 SkinPosition(const HumanSkinVertex& vertex, Vector3 position, BorrowedView<const Affine3> palette) noexcept
{
    Vector3 skinned{};
    for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
    {
        if (vertex.Weights[i] > 0)
        {
            skinned = skinned + (TransformPoint(palette[vertex.Palette[i]], position) * vertex.Weights[i]);
        }
    }
    return skinned;
}

GenerationStatus
TryTransferSkin(const RigModel& model, Array<SkinTransfer>& outLevels, HumanRigReport& outReport) noexcept
{
    Array<RigInfluences> influences;
    if (influences.TryAddRange({model.Influences.GetData(), model.Influences.GetSize()}) == false ||
        outLevels.TryResize(model.Levels.GetSize()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const GenerationStatus status = ApplyCorrections(model, influences, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (usize l = 0; l < model.Levels.GetSize(); ++l)
    {
        if (TryTransferLevel(model.Levels[l],
                             l == FULL_LEVEL_INDEX,
                             influences,
                             model.Joints.GetSize(),
                             outLevels[l]) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus TryAdaptSkeleton(const RigModel& model,
                                  const BodySurface& surface,
                                  SkeletonFrames& outFrames,
                                  HumanRigReport& outReport) noexcept
{
    const usize jointCount = model.Joints.GetSize();
    if (surface.Guides.GetSize() != jointCount)
    {
        return GenerationStatus::InvalidInput;
    }
    Array<Quaternion> rotations;
    if (outFrames.Frames.TryResize(jointCount) == false || outFrames.Joints.TryResize(jointCount) == false ||
        outFrames.Sockets.TryResize(model.Sockets.GetSize()) == false || rotations.TryResize(jointCount) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (usize i = 0; i < jointCount; ++i)
    {
        const RigJoint& joint = model.Joints[i];
        const GenerationStatus status = TryPlaceJoint(model, i, surface.Guides, outFrames.Frames[i], outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (TryReadRotation(outFrames.Frames[i], rotations[i]) == false)
        {
            return RejectFrame(joint, { .Value = 0, .Limit = MIN_POLE_SINE }, outReport);
        }
        SkeletonJointRecord& record = outFrames.Joints[i];
        record.JointId = joint.JointId;
        record.ParentIndex = joint.Parent;
        record.SubtreeEnd = static_cast<uint32>(i + 1);
        if (joint.Parent == NO_PARENT)
        {
            record.RestLocal.Translation = ToSingle(outFrames.Frames[i].Origin);
            record.RestLocal.Rotation = rotations[i];
            continue;
        }
        if (joint.Parent >= i)
        {
            // Animation requires parents first; report its status without reading an unplaced parent.
            return RejectAnimation(HumanRigIssue::InvalidSkeleton, AnimationStatus::InvalidHierarchy, outReport);
        }
        record.RestLocal.Translation =
            ToSingle(ToJointSpace(outFrames.Frames[joint.Parent], outFrames.Frames[i].Origin));
        if (TryNormalize(Conjugate(rotations[joint.Parent]) * rotations[i], record.RestLocal.Rotation) !=
            MathStatus::Success)
        {
            return RejectFrame(joint, { .Value = 0, .Limit = MIN_POLE_SINE }, outReport);
        }
    }
    for (usize i = jointCount; i > 0; --i)
    {
        const SkeletonJointRecord& record = outFrames.Joints[i - 1];
        if (record.ParentIndex != NO_PARENT)
        {
            SkeletonJointRecord& parent = outFrames.Joints[record.ParentIndex];
            parent.SubtreeEnd = Max(parent.SubtreeEnd, record.SubtreeEnd);
        }
    }
    for (usize s = 0; s < model.Sockets.GetSize(); ++s)
    {
        const RigSocket& socket = model.Sockets[s];
        Vector3d sum;
        for (usize i = 0; i < socket.VertexCount; ++i)
        {
            if (socket.Vertices[i] >= surface.Points.GetSize())
            {
                return GenerationStatus::InvalidInput;
            }
            sum = sum + surface.Points[socket.Vertices[i]];
        }
        const Vector3d anchor =
            ToJointSpace(outFrames.Frames[socket.Joint], sum * (1 / static_cast<float64>(socket.VertexCount)));
        outFrames.Sockets[s] = { .Anchor = ToSingle(anchor), .Offset = ToSingle(anchor + socket.Offset) };
    }
    animation::Skeleton skeleton;
    const AnimationStatus status = TryPrepareRigSkeleton(model.SkeletonId, model.Revision, outFrames, skeleton);
    if (status != AnimationStatus::Success)
    {
        return RejectAnimation(HumanRigIssue::InvalidSkeleton, status, outReport);
    }
    outFrames.Compatibility = skeleton.GetCompatibility();
    return GenerationStatus::Success;
}

AnimationStatus TryPrepareRigSkeleton(uint64 skeletonId,
                                      uint64 revision,
                                      const SkeletonFrames& frames,
                                      animation::Skeleton& outSkeleton) noexcept
{
    const animation::SkeletonPackage package =
    {
        .Identity =
        {
            .AuthoringId = skeletonId,
            .Revision = revision,
        },
        .MetersPerUnit = 1,
        .Joints = {frames.Joints.GetData(), frames.Joints.GetSize()},
    };
    return animation::TryPrepareSkeleton(package, { .MaxJoints = MAX_HUMAN_GUIDES }, outSkeleton);
}

GenerationStatus TryBindLevel(const SkinTransfer& level,
                              const BodySurface& surface,
                              const SkeletonFrames& frames,
                              const animation::Skeleton& skeleton,
                              float64 tolerance,
                              LevelBinding& outBinding,
                              HumanRigReport& outReport) noexcept
{
    const usize paletteSize = level.Palette.GetSize();
    outReport.Subject = level.Id;
    Array<Affine3> palette;
    if (outBinding.Palette.TryResize(paletteSize) == false || outBinding.Bounds.TryResize(paletteSize) == false ||
        palette.TryResize(paletteSize) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    StaticArray<bool, MAX_HUMAN_GUIDES> hasBounds{};
    for (usize p = 0; p < paletteSize; ++p)
    {
        const uint32 joint = level.Palette[p];
        if (joint >= frames.Frames.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        const JointFrame& frame = frames.Frames[joint];
        outBinding.Palette[p].JointId = frames.Joints[joint].JointId;
        // The inverse of an orthonormal frame is its transpose, so the bind transforms keep float64 accuracy until
        // this one rounding.
        Affine3& inverse = outBinding.Palette[p].InverseBindComponent;
        inverse.Columns[0] = ToSingle({frame.X.X, frame.Y.X, frame.Z.X});
        inverse.Columns[1] = ToSingle({frame.X.Y, frame.Y.Y, frame.Z.Y});
        inverse.Columns[2] = ToSingle({frame.X.Z, frame.Y.Z, frame.Z.Z});
        inverse.Translation = ToSingle(ToJointSpace(frame, {}));
    }
    for (usize v = 0; v < level.Vertices.GetSize(); ++v)
    {
        const uint32 source = level.SourceVertices[v];
        if (source >= surface.Points.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
        {
            const usize entry = level.Vertices[v].Palette[i];
            if (level.Vertices[v].Weights[i] <= 0)
            {
                continue;
            }
            const Vector3 local = ToSingle(ToJointSpace(frames.Frames[level.Palette[entry]], surface.Points[source]));
            HumanJointBounds& bounds = outBinding.Bounds[entry];
            const bool isFirst = hasBounds[entry] == false;
            hasBounds[entry] = true;
            bounds.Minimum = isFirst == true ? local : MinimizeCorner(bounds.Minimum, local);
            bounds.Maximum = isFirst == true ? local : MaximizeCorner(bounds.Maximum, local);
        }
    }

    const animation::SkinBindingPackage package =
    {
        .SkeletonCompatibility = skeleton.GetCompatibility(),
        .Palette = {outBinding.Palette.GetData(), paletteSize},
    };
    animation::SkinBinding binding;
    animation::LocalPose local;
    animation::ComponentPose component;
    AnimationStatus status = animation::TryPrepareSkinBinding(skeleton, package, {}, binding);
    if (status == AnimationStatus::Success)
    {
        status = animation::TryPrepareLocalPose(skeleton, local);
    }
    if (status == AnimationStatus::Success)
    {
        status = animation::TryPrepareComponentPose(skeleton, component);
    }
    if (status == AnimationStatus::Success)
    {
        status = animation::TryEvaluateComponentPose(skeleton, local, component);
    }
    if (status == AnimationStatus::Success)
    {
        status = animation::TryComputeSkinningPalette(binding, component, palette);
    }
    if (status != AnimationStatus::Success)
    {
        return RejectAnimation(HumanRigIssue::InvalidBinding, status, outReport);
    }
    uint32 worst = 0;
    outBinding.BindError = 0;
    for (usize v = 0; v < level.Vertices.GetSize(); ++v)
    {
        const Vector3d point = surface.Points[level.SourceVertices[v]];
        const Vector3 skinned = SkinPosition(level.Vertices[v], ToSingle(point), palette);
        const float64 error = Distance(ToDouble(skinned), point);
        if (error > outBinding.BindError)
        {
            outBinding.BindError = error;
            worst = static_cast<uint32>(v);
        }
    }
    if (outBinding.BindError > tolerance)
    {
        outReport.Element = worst;
        outReport.Value = outBinding.BindError;
        outReport.Limit = tolerance;
        return RejectRig(HumanRigDocument::Rig,
                         HumanRigIssue::BindMismatch,
                         GenerationStatus::ConstraintFailed,
                         outReport);
    }
    outReport.Subject = {};
    return GenerationStatus::Success;
}

bool AreLevelFacesUpright(const SkinTransfer& level,
                          const Array<Vector3d>& neutral,
                          const Array<Vector3d>& shaped,
                          float64 minimumAlignment,
                          HumanRigReport& outReport) noexcept
{
    for (usize f = 0; f < level.Indices.GetSize(); f += CORNERS)
    {
        Triangle face{};
        for (usize c = 0; c < CORNERS; ++c)
        {
            face[c] = level.SourceVertices[level.Indices[f + c]];
        }
        const Vector3d before = ComputeNormal(neutral, face);
        const Vector3d after = ComputeNormal(shaped, face);
        const float64 areas = Length(before) * Length(after);
        const float64 alignment = areas > 0 ? Dot(before, after) / areas : -1;
        if (alignment < minimumAlignment)
        {
            outReport.Subject = level.Id;
            outReport.Element = f / CORNERS;
            outReport.Value = alignment;
            outReport.Limit = minimumAlignment;
            (void)RejectRig(HumanRigDocument::Skin,
                            HumanRigIssue::CollapsedLevel,
                            GenerationStatus::ConstraintFailed,
                            outReport);
            return false;
        }
    }
    return true;
}
} // namespace ludus::content::procedural::human
