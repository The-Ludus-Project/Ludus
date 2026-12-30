#include "internal/human_wardrobe_fit.h"

#include "internal/human_clearance.h"
#include "internal/human_rig_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using animation::AnimationStatus;

struct BodyMesh final
{
    Array<Triangle> Faces;
    Array<FaceNeighbors> Neighbors;
    Array<Vector3d> Normals;
    Array<uint32> Coverage;
};

bool TryPrepareBody(const HumanSkinLevel& level, BodyMesh& outBody) noexcept
{
    const usize count = level.Indices.GetSize() / CORNERS;
    if (outBody.Faces.TryResize(count) == false || outBody.Coverage.TryResize(count, 0) == false ||
        outBody.Normals.TryResize(level.Positions.GetSize()) == false)
    {
        return false;
    }
    for (usize f = 0; f < count; ++f)
    {
        Triangle& face = outBody.Faces[f];
        for (usize c = 0; c < CORNERS; ++c)
        {
            face[c] = level.Indices[(f * CORNERS) + c];
        }
        const Vector3d start = ToDouble(level.Positions[face[0]]);
        const Vector3d normal =
            Cross(ToDouble(level.Positions[face[1]]) - start, ToDouble(level.Positions[face[2]]) - start);
        for (uint32 anchor : face)
        {
            outBody.Normals[anchor] = outBody.Normals[anchor] + normal;
        }
    }
    for (Vector3d& normal : outBody.Normals)
    {
        const float64 length = Length(normal);
        if (length > 0)
        {
            normal = normal * (1 / length);
        }
    }
    return TryFindNeighbors({outBody.Faces, level.SourceVertices}, outBody.Neighbors);
}

GenerationStatus TryBindPanels(const HumanSkinLevel& level,
                               const SelectedGarment& selection,
                               BodyMesh& inoutBody,
                               HumanFittedGarment& outGarment) noexcept
{
    outGarment.Selection = selection.Selection;
    Array<uint32> indices;
    for (const HumanGarmentPanel& panel : selection.Pattern->Panels)
    {
        // Keep panel edges independent. Equal anchor IDs across panels form the seam pairs.
        indices.Clear();
        if (indices.TryResize(level.Positions.GetSize(), NO_INDEX) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        for (uint32 face : panel.Faces)
        {
            if (face >= inoutBody.Faces.GetSize() || inoutBody.Coverage[face] == selection.Pattern->Layer)
            {
                return GenerationStatus::InvalidInput;
            }
            inoutBody.Coverage[face] = selection.Pattern->Layer;
            for (uint32 anchor : inoutBody.Faces[face])
            {
                if (indices[anchor] == NO_INDEX)
                {
                    indices[anchor] = static_cast<uint32>(outGarment.Positions.GetSize());
                    const Vector3d rest =
                        ToDouble(level.Positions[anchor]) + (inoutBody.Normals[anchor] * selection.Ease) + panel.Offset;
                    if (outGarment.Positions.TryAdd(ToSingle(rest)) == false ||
                        outGarment.Anchors.TryAdd(anchor) == false)
                    {
                        return GenerationStatus::OutOfMemory;
                    }
                }
                if (outGarment.Indices.TryAdd(indices[anchor]) == false)
                {
                    return GenerationStatus::OutOfMemory;
                }
            }
        }
    }
    return GenerationStatus::Success;
}

struct PosedOutfit final
{
    Array<Affine3> Palette;
    Array<Vector3> Skin;
    Array<SkinFace> Surface;
    Array<Vector3d> Points;
    Array<Triangle> Faces;
    Array<uint32> Outer;
    // Linked lists of all panel copies of a body anchor, keyed by global posed vertex.
    Array<uint32> Panel;
    Array<uint32> Previous;
    bool HasOverlap = false;
};

void MeasureTriangle(const Triangle& triangle, const PosedOutfit& pose, HumanFitSample& inoutSample) noexcept
{
    Vector3d center;
    for (usize c = 0; c < CORNERS; ++c)
    {
        const Vector3d point = pose.Points[triangle[c]];
        const Vector3d next = pose.Points[triangle[(c + 1) % CORNERS]];
        center = center + point;
        inoutSample.BodyGap = Min(inoutSample.BodyGap, MeasureSkinDistance(pose.Surface, (point + next) * 0.5));
    }
    inoutSample.BodyGap =
        Min(inoutSample.BodyGap, MeasureSkinDistance(pose.Surface, center * (1.0 / static_cast<float64>(CORNERS))));
}

bool TryPoseLayer(const HumanSkinLevel& level,
                  const HumanFittedGarment& garment,
                  PosedOutfit& inoutPose,
                  HumanFitSample& inoutSample) noexcept
{
    const uint32 base = static_cast<uint32>(inoutPose.Points.GetSize());
    inoutPose.Panel.Clear();
    if (inoutPose.Panel.TryResize(level.Positions.GetSize(), NO_INDEX) == false)
    {
        return false;
    }
    for (usize v = 0; v < garment.Positions.GetSize(); ++v)
    {
        const uint32 anchor = garment.Anchors[v];
        const Vector3d point = ToDouble(SkinPosition(level.Vertices[anchor], garment.Positions[v], inoutPose.Palette));
        inoutSample.BodyGap = Min(inoutSample.BodyGap, MeasureSkinDistance(inoutPose.Surface, point));
        // Check every pair, including where three or more panels meet.
        for (uint32 seam = inoutPose.Panel[anchor]; seam != NO_INDEX; seam = inoutPose.Previous[seam])
        {
            inoutSample.Seam = Max(inoutSample.Seam, Distance(inoutPose.Points[seam], point));
        }
        for (uint32 inner = inoutPose.Outer[anchor]; inner != NO_INDEX; inner = inoutPose.Previous[inner])
        {
            const Vector3d direction = inoutPose.Points[inner] - inoutPose.Points[anchor];
            const float64 length = Length(direction);
            const float64 gap = length > 0 ? Dot(point - inoutPose.Points[inner], direction) / length : 0;
            if (inoutPose.HasOverlap == false || gap < inoutSample.LayerGap)
            {
                inoutSample.LayerGap = gap;
                inoutPose.HasOverlap = true;
            }
        }
        if (inoutPose.Previous.TryAdd(inoutPose.Panel[anchor]) == false)
        {
            return false;
        }
        inoutPose.Panel[anchor] = static_cast<uint32>(inoutPose.Points.GetSize());
        if (inoutPose.Points.TryAdd(point) == false)
        {
            return false;
        }
    }
    for (uint32 anchor : garment.Anchors)
    {
        inoutPose.Outer[anchor] = inoutPose.Panel[anchor];
    }
    for (usize i = 0; i < garment.Indices.GetSize(); i += CORNERS)
    {
        Triangle triangle{};
        for (usize c = 0; c < CORNERS; ++c)
        {
            triangle[c] = base + garment.Indices[i + c];
        }
        MeasureTriangle(triangle, inoutPose, inoutSample);
        // Coincident seam copies are connected for the intersection test.
        for (usize c = 0; c < CORNERS; ++c)
        {
            const uint32 first = inoutPose.Panel[garment.Anchors[garment.Indices[i + c]]];
            if (inoutPose.Points[first] == inoutPose.Points[triangle[c]])
            {
                triangle[c] = first;
            }
        }
        if (inoutPose.Faces.TryAdd(triangle) == false)
        {
            return false;
        }
    }
    return true;
}

void MeasureAccessory(const HumanSocket& socket,
                      const Affine3& joint,
                      const SocketFrame& local,
                      const PosedOutfit& pose,
                      HumanFitSample& inoutSample) noexcept
{
    Vector3d center;
    for (usize i = 0; i < socket.VertexCount; ++i)
    {
        center = center + pose.Points[socket.Vertices[i]];
    }
    center = center * (1 / static_cast<float64>(socket.VertexCount));
    inoutSample.AccessoryPosition = TransformPoint(joint, local.Translation);
    const Vector3 offset = TransformVector(joint, local.Translation - socket.Anchor);
    inoutSample.Drift = Distance(ToDouble(inoutSample.AccessoryPosition - offset), center);
}

struct FitMeasurement final
{
    float64 Value;
    float64 Limit;
};

GenerationStatus Reject(HumanFitIssue issue, FitMeasurement measurement, HumanFitReport& inoutReport) noexcept
{
    inoutReport.Issue = issue;
    inoutReport.Value = measurement.Value;
    inoutReport.Limit = measurement.Limit;
    return GenerationStatus::ConstraintFailed;
}

GenerationStatus TryMeasurePose(const HumanRig& rig,
                                const HumanWardrobeLibrary& library,
                                const BodyMesh& body,
                                const animation::ComponentPose& pose,
                                const HumanSocket& socket,
                                const HumanWardrobe& fit,
                                HumanFitReport& inoutReport) noexcept
{
    const HumanSkinLevel& level = rig.Levels[FULL_LEVEL_INDEX];
    PosedOutfit posed;
    if (posed.Palette.TryResize(level.Binding.GetPaletteSize()) == false ||
        posed.Skin.TryResize(level.Positions.GetSize()) == false ||
        posed.Outer.TryResize(level.Positions.GetSize(), NO_INDEX) == false ||
        posed.Previous.TryResize(level.Positions.GetSize(), NO_INDEX) == false ||
        posed.Faces.TryAddRange(body.Faces) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    if (animation::TryComputeSkinningPalette(level.Binding, pose, posed.Palette) != AnimationStatus::Success ||
        TrySkinHumanLevel(level, posed.Palette, posed.Skin) == false)
    {
        inoutReport.Issue = HumanFitIssue::StaleRig;
        return GenerationStatus::InvalidInput;
    }
    for (Vector3 point : posed.Skin)
    {
        if (posed.Points.TryAdd(ToDouble(point)) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    if (TryPrepareSkin({body.Faces, level.SourceVertices}, body.Neighbors, posed.Points, posed.Surface) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    HumanFitSample& sample = inoutReport.Sample;
    sample = {};
    sample.BodyGap = MAX_COORDINATE_METRES;
    if (posed.Surface.GetSize() == 0)
    {
        return Reject(HumanFitIssue::Clearance, { .Value = 0, .Limit = library.MinimumGap }, inoutReport);
    }
    MeasureAccessory(socket, pose.GetJoints()[fit.AccessoryJoint], fit.AccessoryLocal, posed, sample);
    if (sample.Drift > rig.Tolerances.SocketDrift)
    {
        inoutReport.Requested.SlotId = library.AccessorySlot;
        return Reject(HumanFitIssue::Drift,
                      {
                          .Value = sample.Drift,
                          .Limit = rig.Tolerances.SocketDrift,
                      },
                      inoutReport);
    }
    for (const HumanFittedGarment& garment : fit.Garments)
    {
        inoutReport.Requested = garment.Selection;
        if (TryPoseLayer(level, garment, posed, sample) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        sample.Penetration = Max(0.0, -sample.BodyGap);
        if (sample.Seam > library.MaximumSeam)
        {
            return Reject(HumanFitIssue::Seam, { .Value = sample.Seam, .Limit = library.MaximumSeam }, inoutReport);
        }
        const float64 gap = posed.HasOverlap == true ? Min(sample.BodyGap, sample.LayerGap) : sample.BodyGap;
        if (gap < library.MinimumGap)
        {
            return Reject(HumanFitIssue::Clearance, { .Value = gap, .Limit = library.MinimumGap }, inoutReport);
        }
    }
    // No mask is applied here. Crossings between samples also fail the fit.
    Array<uint64> pairs;
    if (TryFindIntersections(posed.Points, posed.Faces, pairs) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (uint64 pair : pairs)
    {
        const uint64 face = pair & PAIR_MASK;
        if (face >= body.Faces.GetSize())
        {
            usize end = body.Faces.GetSize();
            for (const HumanFittedGarment& garment : fit.Garments)
            {
                end += garment.Indices.GetSize() / CORNERS;
                if (face < end)
                {
                    inoutReport.Requested = garment.Selection;
                    break;
                }
            }
            return Reject(HumanFitIssue::Clearance, { .Value = 0, .Limit = library.MinimumGap }, inoutReport);
        }
    }
    return GenerationStatus::Success;
}
} // namespace

GenerationStatus TryBindAndMeasure(const HumanRig& rig,
                                   const HumanWardrobeLibrary& library,
                                   const HumanWardrobeRequest& request,
                                   const OutfitPlan& plan,
                                   HumanWardrobe& inoutFit,
                                   HumanFitReport& outReport) noexcept
{
    BodyMesh body;
    const HumanSkinLevel& level = rig.Levels[FULL_LEVEL_INDEX];
    if (TryPrepareBody(level, body) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    for (const SelectedGarment& layer : plan.Layers)
    {
        HumanFittedGarment garment;
        const GenerationStatus status = TryBindPanels(level, layer, body, garment);
        if (status != GenerationStatus::Success)
        {
            outReport.Issue = HumanFitIssue::InvalidPattern;
            outReport.Requested = layer.Selection;
            return status;
        }
        if (inoutFit.Garments.TryAdd(foundation::Move(garment)) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    LUDUS_ASSERT(plan.AccessoryOrNull != nullptr);
    for (usize i = 0; i < request.Poses.GetSize(); ++i)
    {
        outReport.Pose = i;
        const GenerationStatus status =
            TryMeasurePose(rig, library, body, request.Poses[i], *plan.AccessoryOrNull, inoutFit, outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        if (inoutFit.Samples.TryAdd(outReport.Sample) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    for (usize face = 0; face < body.Coverage.GetSize(); ++face)
    {
        if (body.Coverage[face] != 0 && inoutFit.HiddenFaces.TryAdd(static_cast<uint32>(face)) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    outReport.Requested = {};
    outReport.Pose = 0;
    outReport.Sample = {};
    return GenerationStatus::Success;
}
} // namespace ludus::content::procedural::human
