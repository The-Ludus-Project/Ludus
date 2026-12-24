#include <ludus/content/procedural/character/human_motion.h>

#include "internal/human_rig_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <ludus/animation/pose.hpp>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using animation::AnimationStatus;
using foundation::Array;
using namespace foundation::math;

/// Bit of a box corner index that selects the larger coordinate of each axis.
constexpr usize BOX_CORNERS = 8;
constexpr usize X_BIT = 1;
constexpr usize Y_BIT = 2;
constexpr usize Z_BIT = 4;

/// An axis-aligned box in double precision that grows from nothing.
struct Box final
{
    Vector3d Minimum;
    Vector3d Maximum;
    bool HasPoint = false;
};

void Expand(Vector3d point, Box& inoutBox) noexcept
{
    if (inoutBox.HasPoint == false)
    {
        inoutBox = { .Minimum = point, .Maximum = point, .HasPoint = true };
        return;
    }
    inoutBox.Minimum = {Min(inoutBox.Minimum.X, point.X),
                        Min(inoutBox.Minimum.Y, point.Y),
                        Min(inoutBox.Minimum.Z, point.Z)};
    inoutBox.Maximum = {Max(inoutBox.Maximum.X, point.X),
                        Max(inoutBox.Maximum.Y, point.Y),
                        Max(inoutBox.Maximum.Z, point.Z)};
}

float64 MeasureOutside(const Box& box, Vector3d point) noexcept
{
    return Length(Vector3d{Max(Max(box.Minimum.X - point.X, point.X - box.Maximum.X), 0.0),
                           Max(Max(box.Minimum.Y - point.Y, point.Y - box.Maximum.Y), 0.0),
                           Max(Max(box.Minimum.Z - point.Z, point.Z - box.Maximum.Z), 0.0)});
}

float64 MeasureSegmentDistance(Vector3d point, Vector3d start, Vector3d end) noexcept
{
    const Vector3d edge = end - start;
    const float64 square = Dot(edge, edge);
    const float64 fraction = square > 0 ? Clamp(Dot(point - start, edge) / square, 0.0, 1.0) : 0;
    return Distance(point, start + (edge * fraction));
}

// Distance to the plane when the projection falls inside every edge, else to the closest edge.
float64 MeasureTriangleDistance(Vector3d point, const StaticArray<Vector3d, CORNERS>& corners) noexcept
{
    const Vector3d normal = Cross(corners[1] - corners[0], corners[2] - corners[0]);
    const float64 length = Length(normal);
    bool isInside = length > 0;
    float64 closest = MeasureSegmentDistance(point, corners[CORNERS - 1], corners[0]);
    for (usize c = 0; c < CORNERS; ++c)
    {
        const Vector3d start = corners[c];
        const Vector3d end = corners[(c + 1) % CORNERS];
        isInside = isInside == true && Dot(Cross(end - start, point - start), normal) >= 0;
        closest = Min(closest, MeasureSegmentDistance(point, start, end));
    }
    return isInside == true ? Abs(Dot(point - corners[0], normal)) / length : closest;
}

/// A posed triangle of a simplified level with its bounds.
struct PosedTriangle final
{
    StaticArray<Vector3d, CORNERS> Corners;
    Box Bounds;
};

void RecordPeak(float64 value, float64 time, uint32 element, HumanMotionPeak& inoutPeak) noexcept
{
    if (value > inoutPeak.Value)
    {
        inoutPeak = { .Value = value, .TimeSeconds = time, .Element = element };
    }
}

/// Reused buffers and running results of one evaluation.
struct Evaluation final
{
    animation::LocalPose Local;
    animation::ComponentPose Component;
    Array<Affine3> Palette;
    /// Skinned component-space positions of each level.
    StaticArray<Array<Vector3>, MAX_HUMAN_LEVELS> Skinned;
    /// Canonical vertices each simplified level removed.
    StaticArray<Array<uint32>, MAX_HUMAN_LEVELS> Removed;
    /// Posed triangles of the level being measured.
    Array<PosedTriangle> Triangles;
    StaticArray<float64, MAX_HUMAN_JOINT_LOOPS> BindPerimeters{};
    /// World position of each contact's socket at its first sampled time.
    StaticArray<Vector3d, MAX_HUMAN_CONTACTS> ContactStarts{};
    StaticArray<bool, MAX_HUMAN_CONTACTS> HasContactStart{};
    /// When each loop reached its smallest and largest ratio.
    StaticArray<float64, MAX_HUMAN_JOINT_LOOPS> MinimumTimes{};
    StaticArray<float64, MAX_HUMAN_JOINT_LOOPS> MaximumTimes{};
    Box Bounds;
    HumanMotionMeasurements Measurements;
};

float64 MeasurePerimeter(const HumanJointLoop& loop, const Array<Vector3>& positions) noexcept
{
    float64 perimeter = 0;
    for (usize i = 0; i < loop.Vertices.GetSize(); ++i)
    {
        const uint32 next = loop.Vertices[(i + 1) % loop.Vertices.GetSize()];
        perimeter += Distance(ToDouble(positions[loop.Vertices[i]]), ToDouble(positions[next]));
    }
    return perimeter;
}

bool TryPrepareEvaluation(const HumanRig& rig, Evaluation& outEvaluation) noexcept
{
    const usize vertexCount = rig.Levels[FULL_LEVEL_INDEX].Positions.GetSize();
    for (usize l = 0; l < rig.Levels.GetSize(); ++l)
    {
        const HumanSkinLevel& level = rig.Levels[l];
        if (outEvaluation.Skinned[l].TryResize(level.Positions.GetSize()) == false)
        {
            return false;
        }
        // SourceVertices increase, so one pass finds the vertices they skip.
        usize next = 0;
        for (uint32 v = 0; v < vertexCount; ++v)
        {
            if (next < level.SourceVertices.GetSize() && level.SourceVertices[next] == v)
            {
                ++next;
            }
            else if (outEvaluation.Removed[l].TryAdd(v) == false)
            {
                return false;
            }
        }
    }
    for (usize i = 0; i < rig.Loops.GetSize(); ++i)
    {
        outEvaluation.BindPerimeters[i] = MeasurePerimeter(rig.Loops[i], rig.Levels[FULL_LEVEL_INDEX].Positions);
    }
    return true;
}

GenerationStatus RejectPose(AnimationStatus animation, float64 time, HumanMotionReport& outReport) noexcept
{
    outReport.Issue = HumanMotionIssue::InvalidPose;
    outReport.Animation = animation;
    outReport.TimeSeconds = time;
    return animation == AnimationStatus::OutOfMemory ? GenerationStatus::OutOfMemory
                                                     : GenerationStatus::ConstraintFailed;
}

AnimationStatus TrySkinLevels(const HumanRig& rig, Evaluation& inoutEvaluation) noexcept
{
    for (usize l = 0; l < rig.Levels.GetSize(); ++l)
    {
        const HumanSkinLevel& level = rig.Levels[l];
        if (inoutEvaluation.Palette.TryResize(level.Binding.GetPaletteSize()) == false)
        {
            return AnimationStatus::OutOfMemory;
        }
        const AnimationStatus status =
            animation::TryComputeSkinningPalette(level.Binding, inoutEvaluation.Component, inoutEvaluation.Palette);
        if (status != AnimationStatus::Success)
        {
            return status;
        }
        if (TrySkinHumanLevel(level, inoutEvaluation.Palette, inoutEvaluation.Skinned[l]) == false)
        {
            return AnimationStatus::InvalidArgument;
        }
    }
    return AnimationStatus::Success;
}

void MeasureBounds(const HumanRig& rig, float64 time, Evaluation& inoutEvaluation) noexcept
{
    const BorrowedView<const Affine3> pose = inoutEvaluation.Component.GetJoints();
    for (usize l = 0; l < rig.Levels.GetSize(); ++l)
    {
        const HumanSkinLevel& level = rig.Levels[l];
        const BorrowedView<const uint32> joints = level.Binding.GetJointIndices();
        Box box;
        for (usize p = 0; p < level.Bounds.GetSize(); ++p)
        {
            const HumanJointBounds& bounds = level.Bounds[p];
            for (usize c = 0; c < BOX_CORNERS; ++c)
            {
                const Vector3 corner = {(c & X_BIT) != 0 ? bounds.Maximum.X : bounds.Minimum.X,
                                        (c & Y_BIT) != 0 ? bounds.Maximum.Y : bounds.Minimum.Y,
                                        (c & Z_BIT) != 0 ? bounds.Maximum.Z : bounds.Minimum.Z};
                Expand(ToDouble(TransformPoint(pose[joints[p]], corner)), box);
            }
        }
        Expand(box.Minimum, inoutEvaluation.Bounds);
        Expand(box.Maximum, inoutEvaluation.Bounds);
        for (usize v = 0; v < inoutEvaluation.Skinned[l].GetSize(); ++v)
        {
            RecordPeak(MeasureOutside(box, ToDouble(inoutEvaluation.Skinned[l][v])),
                       time,
                       level.SourceVertices[v],
                       inoutEvaluation.Measurements.BoundsEscape);
        }
    }
}

void MeasureSockets(const HumanRig& rig,
                    const HumanClip& clip,
                    Vector3 travel,
                    float64 time,
                    Evaluation& inoutEvaluation) noexcept
{
    const BorrowedView<const Affine3> pose = inoutEvaluation.Component.GetJoints();
    HumanMotionMeasurements& measurements = inoutEvaluation.Measurements;
    const Array<Vector3>& skinned = inoutEvaluation.Skinned[FULL_LEVEL_INDEX];
    for (usize s = 0; s < rig.Sockets.GetSize(); ++s)
    {
        const HumanSocket& socket = rig.Sockets[s];
        Vector3d surface;
        for (usize i = 0; i < socket.VertexCount; ++i)
        {
            surface = surface + ToDouble(skinned[socket.Vertices[i]]);
        }
        surface = surface * (1 / static_cast<float64>(socket.VertexCount));
        const Vector3d anchor = ToDouble(TransformPoint(pose[socket.Joint], socket.Anchor));
        RecordPeak(Distance(anchor, surface), time, socket.Vertices[0], measurements.SocketDrift[s]);

        const Vector3d world =
            ToDouble(TransformPoint(pose[socket.Joint], socket.Local.Translation)) + ToDouble(travel);
        for (usize c = 0; c < clip.Contacts.GetSize(); ++c)
        {
            const HumanContact& contact = clip.Contacts[c];
            if (contact.SocketId != socket.SocketId || time < contact.BeginSeconds || time > contact.EndSeconds)
            {
                continue;
            }
            if (inoutEvaluation.HasContactStart[c] == false)
            {
                inoutEvaluation.HasContactStart[c] = true;
                inoutEvaluation.ContactStarts[c] = world;
            }
            RecordPeak(Distance(world, inoutEvaluation.ContactStarts[c]), time, 0, measurements.ContactSlip[c]);
            if (contact.IsGrounded == true)
            {
                RecordPeak(Abs(world.Y - rig.Body.Landmarks.Sole.Y), time, 0, measurements.GroundGap[c]);
            }
        }
    }
}

void MeasureLoops(const HumanRig& rig, float64 time, Evaluation& inoutEvaluation) noexcept
{
    for (usize i = 0; i < rig.Loops.GetSize(); ++i)
    {
        const float64 ratio = MeasurePerimeter(rig.Loops[i], inoutEvaluation.Skinned[FULL_LEVEL_INDEX]) /
                              inoutEvaluation.BindPerimeters[i];
        HumanLoopMeasurement& loop = inoutEvaluation.Measurements.Loops[i];
        if (ratio < loop.MinimumRatio)
        {
            loop.MinimumRatio = ratio;
            inoutEvaluation.MinimumTimes[i] = time;
        }
        if (ratio > loop.MaximumRatio)
        {
            loop.MaximumRatio = ratio;
            inoutEvaluation.MaximumTimes[i] = time;
        }
    }
}

bool TryPoseTriangles(const HumanSkinLevel& level,
                      const Array<Vector3>& positions,
                      Array<PosedTriangle>& outTriangles) noexcept
{
    if (outTriangles.TryResize(level.Indices.GetSize() / CORNERS) == false)
    {
        return false;
    }
    for (usize f = 0; f < outTriangles.GetSize(); ++f)
    {
        PosedTriangle& triangle = outTriangles[f];
        triangle.Bounds = {};
        for (usize c = 0; c < CORNERS; ++c)
        {
            triangle.Corners[c] = ToDouble(positions[level.Indices[(f * CORNERS) + c]]);
            Expand(triangle.Corners[c], triangle.Bounds);
        }
    }
    return true;
}

float64 MeasureSurfaceDistance(Vector3d point, const Array<PosedTriangle>& triangles) noexcept
{
    float64 closest = MeasureTriangleDistance(point, triangles[0].Corners);
    for (const PosedTriangle& triangle : triangles)
    {
        if (MeasureOutside(triangle.Bounds, point) < closest)
        {
            closest = Min(closest, MeasureTriangleDistance(point, triangle.Corners));
        }
    }
    return closest;
}

bool HasInfluence(const HumanSkinLevel& level, const HumanSkinVertex& influences, uint32 joint) noexcept
{
    const BorrowedView<const uint32> joints = level.Binding.GetJointIndices();
    for (usize i = 0; i < MAX_HUMAN_INFLUENCES; ++i)
    {
        if (influences.Weights[i] > 0 && joints[influences.Palette[i]] == joint)
        {
            return true;
        }
    }
    return false;
}

bool TryMeasureLevels(const HumanRig& rig, float64 time, Evaluation& inoutEvaluation) noexcept
{
    const HumanSkinLevel& full = rig.Levels[FULL_LEVEL_INDEX];
    HumanMotionMeasurements& measurements = inoutEvaluation.Measurements;
    for (usize l = FULL_LEVEL_INDEX + 1; l < rig.Levels.GetSize(); ++l)
    {
        if (TryPoseTriangles(rig.Levels[l], inoutEvaluation.Skinned[l], inoutEvaluation.Triangles) == false)
        {
            return false;
        }
        const bool isCoarsest = l + 1 == rig.Levels.GetSize();
        for (const uint32 v : inoutEvaluation.Removed[l])
        {
            const float64 distance = MeasureSurfaceDistance(ToDouble(inoutEvaluation.Skinned[FULL_LEVEL_INDEX][v]),
                                                            inoutEvaluation.Triangles);
            RecordPeak(distance, time, v, measurements.LevelDistance[l]);
            for (usize i = 0; i < rig.Loops.GetSize() && isCoarsest == true; ++i)
            {
                if (HasInfluence(full, full.Vertices[v], rig.Loops[i].Joint) == true)
                {
                    RecordPeak(distance, time, v, measurements.Loops[i].LevelDistance);
                }
            }
        }
    }
    return true;
}

GenerationStatus RejectPeak(HumanMotionIssue issue,
                            const ResourceId& subject,
                            const HumanMotionPeak& peak,
                            float64 limit,
                            HumanMotionReport& outReport) noexcept
{
    outReport.Issue = issue;
    outReport.Subject = subject;
    outReport.Element = peak.Element;
    outReport.TimeSeconds = peak.TimeSeconds;
    outReport.Value = peak.Value;
    outReport.Limit = limit;
    return GenerationStatus::ConstraintFailed;
}

GenerationStatus CheckContacts(const HumanRig& rig,
                               const HumanClip& clip,
                               const HumanMotionMeasurements& measurements,
                               HumanMotionReport& outReport) noexcept
{
    const HumanRigTolerances& limits = rig.Tolerances;
    for (usize c = 0; c < clip.Contacts.GetSize(); ++c)
    {
        ResourceId name;
        for (const HumanSocket& socket : rig.Sockets)
        {
            if (socket.SocketId == clip.Contacts[c].SocketId)
            {
                name = socket.Socket;
            }
        }
        if (measurements.ContactSlip[c].Value > limits.ContactSlip)
        {
            return RejectPeak(HumanMotionIssue::ContactSlip,
                              name,
                              measurements.ContactSlip[c],
                              limits.ContactSlip,
                              outReport);
        }
        if (measurements.GroundGap[c].Value > limits.GroundGap)
        {
            return RejectPeak(HumanMotionIssue::GroundGap,
                              name,
                              measurements.GroundGap[c],
                              limits.GroundGap,
                              outReport);
        }
    }
    return GenerationStatus::Success;
}

GenerationStatus CheckLimits(const HumanRig& rig,
                             const HumanClip& clip,
                             const Evaluation& evaluation,
                             HumanMotionReport& outReport) noexcept
{
    const HumanMotionMeasurements& measurements = evaluation.Measurements;
    const HumanRigTolerances& limits = rig.Tolerances;
    const GenerationStatus status = CheckContacts(rig, clip, measurements, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (usize s = 0; s < rig.Sockets.GetSize(); ++s)
    {
        if (measurements.SocketDrift[s].Value > limits.SocketDrift)
        {
            return RejectPeak(HumanMotionIssue::SocketDrift,
                              rig.Sockets[s].Socket,
                              measurements.SocketDrift[s],
                              limits.SocketDrift,
                              outReport);
        }
    }
    for (usize i = 0; i < rig.Loops.GetSize(); ++i)
    {
        const HumanLoopMeasurement& loop = measurements.Loops[i];
        if (loop.MinimumRatio < limits.MinimumLoopRatio)
        {
            return RejectPeak(HumanMotionIssue::CollapsedJoint,
                              rig.Loops[i].Loop,
                              { .Value = loop.MinimumRatio, .TimeSeconds = evaluation.MinimumTimes[i] },
                              limits.MinimumLoopRatio,
                              outReport);
        }
        if (loop.MaximumRatio > limits.MaximumLoopRatio)
        {
            return RejectPeak(HumanMotionIssue::StretchedJoint,
                              rig.Loops[i].Loop,
                              { .Value = loop.MaximumRatio, .TimeSeconds = evaluation.MaximumTimes[i] },
                              limits.MaximumLoopRatio,
                              outReport);
        }
    }
    if (measurements.BoundsEscape.Value > limits.BindReconstruction)
    {
        return RejectPeak(HumanMotionIssue::EscapedBounds,
                          {},
                          measurements.BoundsEscape,
                          limits.BindReconstruction,
                          outReport);
    }
    for (usize l = 0; l < rig.Levels.GetSize(); ++l)
    {
        if (measurements.LevelDistance[l].Value > limits.LevelDistance)
        {
            return RejectPeak(HumanMotionIssue::LevelTransition,
                              rig.Levels[l].Level,
                              measurements.LevelDistance[l],
                              limits.LevelDistance,
                              outReport);
        }
    }
    return GenerationStatus::Success;
}
} // namespace

GenerationStatus TryEvaluateHumanMotion(const HumanRig& rig,
                                        const HumanClip& clip,
                                        uint32 sampleCount,
                                        HumanMotionMeasurements& outMeasurements,
                                        HumanMotionReport& outReport) noexcept
{
    outReport = {};
    if (rig.Skeleton.IsPrepared() == false || rig.Levels.IsEmpty() == true || clip.Clip.IsPrepared() == false ||
        sampleCount < 2 || sampleCount > MAX_HUMAN_EVALUATION_SAMPLES)
    {
        return GenerationStatus::InvalidInput;
    }
    if (clip.Clip.GetSkeletonCompatibility() != rig.Skeleton.GetCompatibility())
    {
        outReport.Issue = HumanMotionIssue::StaleClip;
        outReport.Subject = clip.Motion;
        outReport.Animation = AnimationStatus::IncompatibleSkeleton;
        return GenerationStatus::ConstraintFailed;
    }
    Evaluation evaluation;
    if (TryPrepareEvaluation(rig, evaluation) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    AnimationStatus status = animation::TryPrepareLocalPose(rig.Skeleton, evaluation.Local);
    if (status == AnimationStatus::Success)
    {
        status = animation::TryPrepareComponentPose(rig.Skeleton, evaluation.Component);
    }
    if (status != AnimationStatus::Success)
    {
        return RejectPose(status, 0, outReport);
    }
    for (uint32 i = 0; i < sampleCount; ++i)
    {
        const float64 time = i + 1 == sampleCount ? clip.Clip.GetDurationSeconds()
                                                  : clip.Clip.GetDurationSeconds() * static_cast<float64>(i) /
                                                        static_cast<float64>(sampleCount - 1);
        animation::RootTransform travel;
        status = animation::TrySampleClip(clip.Clip, time, evaluation.Local);
        if (status == AnimationStatus::Success)
        {
            status = animation::TrySampleClipRoot(clip.Clip, time, travel);
        }
        if (status == AnimationStatus::Success)
        {
            status = animation::TryEvaluateComponentPose(rig.Skeleton, evaluation.Local, evaluation.Component);
        }
        if (status == AnimationStatus::Success)
        {
            status = TrySkinLevels(rig, evaluation);
        }
        if (status != AnimationStatus::Success)
        {
            return RejectPose(status, time, outReport);
        }
        MeasureBounds(rig, time, evaluation);
        MeasureSockets(rig, clip, travel.Translation, time, evaluation);
        MeasureLoops(rig, time, evaluation);
        if (TryMeasureLevels(rig, time, evaluation) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    evaluation.Measurements.SampleCount = sampleCount;
    evaluation.Measurements.BoundsMinimum = ToSingle(evaluation.Bounds.Minimum);
    evaluation.Measurements.BoundsMaximum = ToSingle(evaluation.Bounds.Maximum);
    const GenerationStatus checked = CheckLimits(rig, clip, evaluation, outReport);
    if (checked == GenerationStatus::Success)
    {
        outMeasurements = evaluation.Measurements;
    }
    return checked;
}
} // namespace ludus::content::procedural
