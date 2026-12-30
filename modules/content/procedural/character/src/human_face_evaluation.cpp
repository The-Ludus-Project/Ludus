// Evaluation, measurement and validation of an H2 facial identity and its expressions.
//
// Thanks to Tianye Li, Timo Bolkart, Michael J. Black, Hao Li and Javier Romero, "Learning a model of facial shape and
// expression from 4D scans", ACM Transactions on Graphics 36(6), SIGGRAPH Asia 2017, https://flame.is.tue.mpg.de/.
// Their separation of persistent identity shape from expression and articulated jaw motion informs the split below:
// identity targets alone produce the saved face, and expression targets with their correctives are added only for
// pose tests and transient poses. Ludus uses authored displacements and named features rather than a learned model.

#include "internal/human_face_model.h"

#include <ludus/foundation/math/scalar.hpp>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;

constexpr usize MAX_CHECK_VERTICES = 6;
constexpr usize EYE_COUNT = 2;
constexpr usize LID_COUNT = 4;

/// The features of one eye in HumanFaceFeature order.
struct EyeFeatures final
{
    usize Globe = 0;
    usize InnerCanthus = 0;
    usize OuterCanthus = 0;
    usize UpperLid = 0;
    usize LowerLid = 0;
};

constexpr usize Index(HumanFaceFeature feature) noexcept
{
    return static_cast<usize>(feature);
}

constexpr StaticArray<EyeFeatures, EYE_COUNT> EYES{{
    {Index(HumanFaceFeature::LeftGlobe),
     Index(HumanFaceFeature::LeftInnerCanthus),
     Index(HumanFaceFeature::LeftOuterCanthus),
     Index(HumanFaceFeature::LeftUpperLid),
     Index(HumanFaceFeature::LeftLowerLid)},
    {Index(HumanFaceFeature::RightGlobe),
     Index(HumanFaceFeature::RightInnerCanthus),
     Index(HumanFaceFeature::RightOuterCanthus),
     Index(HumanFaceFeature::RightUpperLid),
     Index(HumanFaceFeature::RightLowerLid)},
}};

const EyeFeatures& FindEye(usize feature) noexcept
{
    const EyeFeatures& right = EYES[1];
    return feature == right.Globe || feature == right.InnerCanthus || feature == right.OuterCanthus ||
                   feature == right.UpperLid || feature == right.LowerLid
               ? right
               : EYES[0];
}

float64 ComputeGlobeRadius(const Array<Vector3d>& features, const EyeFeatures& eye) noexcept
{
    const Vector3d& globe = features[eye.Globe];
    return (Distance(features[eye.InnerCanthus], globe) + Distance(features[eye.OuterCanthus], globe)) * 0.5;
}

Vector3d ComputeAttachment(const Array<Vector3d>& points, const FaceFeature& feature) noexcept
{
    Vector3d sum{};
    for (usize i = 0; i < feature.AttachmentCount; ++i)
    {
        sum = sum + points[feature.Attachment[i]];
    }
    return sum * (1.0 / static_cast<float64>(feature.AttachmentCount));
}

Vector3d ComputeNeckCentre(const Array<Vector3d>& points, const Array<uint32>& neck) noexcept
{
    Vector3d sum{};
    for (uint32 vertex : neck)
    {
        sum = sum + points[vertex];
    }
    return sum * (1.0 / static_cast<float64>(neck.GetSize()));
}

float64 MeasureHeadHeight(const Array<Vector3d>& points, const Array<uint32>& region, Vector3d neck) noexcept
{
    float64 height = 0;
    for (uint32 vertex : region)
    {
        height = Max(height, points[vertex].Y - neck.Y);
    }
    return height;
}

bool Contains(BorrowedView<const uint32> elements, uint32 index) noexcept
{
    for (uint32 element : elements)
    {
        if (element == index)
        {
            return true;
        }
    }
    return false;
}

float64
SumOffsets(const Array<ShapeOffset>& offsets, usize begin, usize end, BorrowedView<const uint32> elements) noexcept
{
    float64 sum = 0;
    for (usize i = begin; i < end; ++i)
    {
        if (Contains(elements, offsets[i].Index) == true)
        {
            sum += Length(offsets[i].Offset);
        }
    }
    return sum;
}

// Whether an opening state holds for a gap: Closed means touching within contact, Open means apart beyond it.
bool IsOpeningMet(FaceOpening opening, float64 gap, float64 contact) noexcept
{
    switch (opening)
    {
        case FaceOpening::Closed:
            return Abs(gap) <= contact;
        case FaceOpening::Open:
            return gap > contact;
        default:
            return true;
    }
}
} // namespace

GenerationStatus TryBindFace(BodySurface&& surface, FaceModel& inoutModel) noexcept
{
    if (surface.Points.GetSize() != inoutModel.Points.GetSize() || inoutModel.Neck.IsEmpty() == true)
    {
        return GenerationStatus::InvalidInput;
    }
    // Measure the head itself. Longer legs translate both ends, including the stature × leg corrective.
    const Vector3d neutralNeck = ComputeNeckCentre(inoutModel.Points, inoutModel.Neck);
    const Vector3d shapedNeck = ComputeNeckCentre(surface.Points, inoutModel.Neck);
    const float64 neutralHeight = MeasureHeadHeight(inoutModel.Points, inoutModel.Region, neutralNeck);
    const float64 shapedHeight = MeasureHeadHeight(surface.Points, inoutModel.Region, shapedNeck);
    if (neutralHeight <= 0 || shapedHeight <= 0)
    {
        return GenerationStatus::ConstraintFailed;
    }
    const float64 scale = shapedHeight / neutralHeight;
    // Keep the original bits on an unchanged body. Unattached features follow the head about the neck.
    for (FaceFeature& feature : inoutModel.Features)
    {
        const Vector3d neutral =
            feature.AttachmentCount == 0 ? neutralNeck : ComputeAttachment(inoutModel.Points, feature);
        const Vector3d shaped = feature.AttachmentCount == 0 ? shapedNeck : ComputeAttachment(surface.Points, feature);
        if (scale != 1 || neutral != shaped)
        {
            feature.Position = shaped + (feature.Position - neutral) * scale;
        }
    }
    for (Array<ShapeOffset>* offsets : {&inoutModel.VertexOffsets, &inoutModel.FeatureOffsets})
    {
        for (ShapeOffset& entry : *offsets)
        {
            entry.Offset = entry.Offset * scale;
        }
    }
    inoutModel.Points = foundation::Move(surface.Points);
    return GenerationStatus::Success;
}

GenerationStatus
TryReadFaceInputs(const HumanFaceInputs& inputs, FaceInputs& outInputs, HumanFaceReport& outReport) noexcept
{
    GenerationStatus status = TryReadFacePlan(inputs, outInputs, outReport);
    if (status != GenerationStatus::Success || outInputs.HasBody == false)
    {
        return status;
    }
    BodySurface surface;
    if (TryEvaluateBody(outInputs.Body.Model, outInputs.Body.Values, surface) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    status = TryBindFace(foundation::Move(surface), outInputs.Model);
    if (status == GenerationStatus::ConstraintFailed)
    {
        outReport.Document = HumanFaceDocument::Face;
        outReport.Issue = HumanFaceIssue::InvalidHeadHeight;
    }
    return status;
}

bool TryEvaluateFace(const FaceModel& model, const FaceValues& values, FaceSurface& outSurface) noexcept
{
    outSurface.Points.Clear();
    outSurface.Features.Clear();
    if (outSurface.Points.TryAddRange({model.Points.GetData(), model.Points.GetSize()}) == false ||
        outSurface.Features.TryResize(HUMAN_FACE_FEATURE_COUNT) == false)
    {
        return false;
    }
    for (usize f = 0; f < HUMAN_FACE_FEATURE_COUNT; ++f)
    {
        outSurface.Features[f] = model.Features[f].Position;
    }
    outSurface.TargetWeights = {};
    outSurface.CorrectiveWeights = {};
    for (usize t = 0; t < model.Targets.GetSize(); ++t)
    {
        const BodyShape& target = model.Targets[t];
        const float64 weight = EvaluateResponse(target, values[target.Control]);
        outSurface.TargetWeights[t] = weight;
        if (weight != 0)
        {
            ApplyOffsets(model.VertexOffsets, target.VertexBegin, target.VertexEnd, weight, outSurface.Points);
            ApplyOffsets(model.FeatureOffsets, target.GuideBegin, target.GuideEnd, weight, outSurface.Features);
        }
    }
    for (usize c = 0; c < model.Correctives.GetSize(); ++c)
    {
        const BodyShape& corrective = model.Correctives[c];
        const float64 weight =
            outSurface.TargetWeights[corrective.FirstTarget] * outSurface.TargetWeights[corrective.SecondTarget];
        outSurface.CorrectiveWeights[c] = weight;
        if (weight != 0)
        {
            ApplyOffsets(model.VertexOffsets, corrective.VertexBegin, corrective.VertexEnd, weight, outSurface.Points);
            ApplyOffsets(model.FeatureOffsets, corrective.GuideBegin, corrective.GuideEnd, weight, outSurface.Features);
        }
    }
    return true;
}

HumanFaceMeasurements MeasureFace(const FaceModel& model, const FaceSurface& surface) noexcept
{
    const Array<Vector3d>& features = surface.Features;
    const auto at = [&features](HumanFaceFeature feature) noexcept -> const Vector3d& {
        return features[Index(feature)];
    };
    HumanFaceMeasurements measurements;
    measurements.EyeSeparation = Distance(at(HumanFaceFeature::LeftGlobe), at(HumanFaceFeature::RightGlobe));
    measurements.LeftGlobeRadius = ComputeGlobeRadius(features, EYES[0]);
    measurements.RightGlobeRadius = ComputeGlobeRadius(features, EYES[1]);
    measurements.LeftLidGap = at(HumanFaceFeature::LeftUpperLid).Y - at(HumanFaceFeature::LeftLowerLid).Y;
    measurements.RightLidGap = at(HumanFaceFeature::RightUpperLid).Y - at(HumanFaceFeature::RightLowerLid).Y;
    measurements.LipGap = at(HumanFaceFeature::UpperLip).Y - at(HumanFaceFeature::LowerLip).Y;
    measurements.MouthWidth = Distance(at(HumanFaceFeature::LeftMouthCorner), at(HumanFaceFeature::RightMouthCorner));
    const float64 globeDepth = (at(HumanFaceFeature::LeftGlobe).Z + at(HumanFaceFeature::RightGlobe).Z) * 0.5;
    measurements.NoseProjection = surface.Points[model.MeasurementVertices[NOSE_TIP_VERTEX]].Z - globeDepth;
    measurements.JawWidth = Distance(surface.Points[model.MeasurementVertices[LEFT_JAW_VERTEX]],
                                     surface.Points[model.MeasurementVertices[RIGHT_JAW_VERTEX]]);
    for (usize c = 0; c < HUMAN_FACE_CAMERA_COUNT; ++c)
    {
        const HumanFaceCamera camera = static_cast<HumanFaceCamera>(c);
        Vector3d minimum = ProjectHumanFacePoint(surface.Points[model.Neck[0]], camera);
        Vector3d maximum = minimum;
        for (const Array<uint32>* list : {&model.Neck, &model.Region})
        {
            for (uint32 vertex : *list)
            {
                const Vector3d image = ProjectHumanFacePoint(surface.Points[vertex], camera);
                minimum = {Min(minimum.X, image.X), Min(minimum.Y, image.Y), 0};
                maximum = {Max(maximum.X, image.X), Max(maximum.Y, image.Y), 0};
            }
        }
        measurements.Views[c].Width = maximum.X - minimum.X;
        measurements.Views[c].Height = maximum.Y - minimum.Y;
    }
    return measurements;
}

bool TryCheckFace(const FaceModel& model,
                  const FaceSurface& surface,
                  const Array<uint64>& neutralPairs,
                  FaceOpening lids,
                  FaceOpening lips,
                  HumanFaceQuality& outQuality,
                  FaceFailure& outFailure,
                  const foundation::Array<Vector3d>* turnedPointsOrNull) noexcept
{
    // Anchors and their attachment offsets are head-local. Test topology on the final skin.
    const Array<Vector3d>& points = turnedPointsOrNull == nullptr ? surface.Points : *turnedPointsOrNull;
    const FaceTolerances& tolerances = model.Tolerances;
    const Array<Vector3d>& features = surface.Features;
    HumanFaceQuality quality;
    FaceFailure failure;
    const auto reject = [&failure](HumanFaceIssue issue, usize element, usize other, float64 value, float64 limit) {
        if (failure.Issue == HumanFaceIssue::None)
        {
            failure = {issue, static_cast<uint32>(element), static_cast<uint32>(other), value, limit};
        }
    };
    for (usize f = 0; f < model.Faces.GetSize(); ++f)
    {
        const Vector3d neutral = ComputeNormal(model.Points, model.Faces[f]);
        const Vector3d shaped = ComputeNormal(points, model.Faces[f]);
        const float64 neutralArea = Length(neutral);
        const float64 shapedArea = Length(shaped);
        const float64 ratio = shapedArea / neutralArea;
        const float64 alignment = shapedArea > 0 ? Dot(neutral, shaped) / (neutralArea * shapedArea) : -1;
        quality.MinimumAreaRatio = Min(quality.MinimumAreaRatio, ratio);
        quality.MaximumAreaRatio = Max(quality.MaximumAreaRatio, ratio);
        quality.MinimumNormalAlignment = Min(quality.MinimumNormalAlignment, alignment);
        if (alignment < tolerances.MinimumNormalAlignment)
        {
            reject(HumanFaceIssue::InvertedTriangle, f, f, alignment, tolerances.MinimumNormalAlignment);
        }
        if (ratio < tolerances.MinimumAreaRatio)
        {
            reject(HumanFaceIssue::CollapsedTriangle, f, f, ratio, tolerances.MinimumAreaRatio);
        }
        if (ratio > tolerances.MaximumAreaRatio)
        {
            reject(HumanFaceIssue::StretchedTriangle, f, f, ratio, tolerances.MaximumAreaRatio);
        }
    }
    const BorrowedView<const uint32> band{model.Transition.GetData(), model.Transition.GetSize()};
    for (const Triangle& face : model.Faces)
    {
        for (usize i = 0; i < CORNERS; ++i)
        {
            const uint32 a = face[i];
            const uint32 b = face[(i + 1) % CORNERS];
            if (Contains(band, a) == false && Contains(band, b) == false)
            {
                continue;
            }
            const float64 stretch =
                Abs((Distance(points[a], points[b]) / Distance(model.Points[a], model.Points[b])) - 1);
            quality.MaximumTransitionStretch = Max(quality.MaximumTransitionStretch, stretch);
            if (stretch > tolerances.MaximumTransitionStretch)
            {
                reject(HumanFaceIssue::StretchedTransition, a, b, stretch, tolerances.MaximumTransitionStretch);
            }
        }
    }
    for (uint32 vertex : model.Neck)
    {
        quality.MaximumSeamDisplacement =
            Max(quality.MaximumSeamDisplacement, Distance(points[vertex], model.Points[vertex]));
    }
    for (const EyeFeatures& eye : EYES)
    {
        const float64 gap = features[eye.UpperLid].Y - features[eye.LowerLid].Y;
        if (gap < -tolerances.LidContact)
        {
            reject(HumanFaceIssue::CrossedEyelid, eye.UpperLid, eye.LowerLid, gap, -tolerances.LidContact);
        }
        else if (IsOpeningMet(lids, gap, tolerances.LidContact) == false)
        {
            reject(HumanFaceIssue::UnexpectedLidState, eye.UpperLid, eye.LowerLid, gap, tolerances.LidContact);
        }
    }
    StaticArray<float64, EYE_COUNT> radii{};
    for (usize e = 0; e < EYE_COUNT; ++e)
    {
        radii[e] = ComputeGlobeRadius(features, EYES[e]);
    }
    for (usize l = 0; l < LID_COUNT; ++l)
    {
        const usize eyeIndex = l / 2;
        const EyeFeatures& eye = EYES[eyeIndex];
        const usize lid = l % 2 == 0 ? eye.UpperLid : eye.LowerLid;
        const float64 clearance = Distance(features[lid], features[eye.Globe]) - radii[eyeIndex];
        quality.MinimumLidClearance = l == 0 ? clearance : Min(quality.MinimumLidClearance, clearance);
        quality.MaximumLidClearance = l == 0 ? clearance : Max(quality.MaximumLidClearance, clearance);
        if (clearance < tolerances.MinimumLidClearance)
        {
            reject(HumanFaceIssue::GlobePenetration, lid, eye.Globe, clearance, tolerances.MinimumLidClearance);
        }
        if (clearance > tolerances.MaximumLidClearance)
        {
            reject(HumanFaceIssue::DetachedEyelid, lid, eye.Globe, clearance, tolerances.MaximumLidClearance);
        }
    }
    const usize upperLip = Index(HumanFaceFeature::UpperLip);
    const usize lowerLip = Index(HumanFaceFeature::LowerLip);
    const float64 lipGap = features[upperLip].Y - features[lowerLip].Y;
    if (lipGap < -tolerances.LipContact)
    {
        reject(HumanFaceIssue::CrossedLips, upperLip, lowerLip, lipGap, -tolerances.LipContact);
    }
    else if (IsOpeningMet(lips, lipGap, tolerances.LipContact) == false)
    {
        reject(HumanFaceIssue::UnexpectedLipState, upperLip, lowerLip, lipGap, tolerances.LipContact);
    }
    const usize upperTeeth = Index(HumanFaceFeature::UpperTeeth);
    const usize lowerTeeth = Index(HumanFaceFeature::LowerTeeth);
    const float64 upperClearance = features[upperLip].Z - features[upperTeeth].Z;
    const float64 lowerClearance = features[lowerLip].Z - features[lowerTeeth].Z;
    quality.MinimumTeethClearance = Min(upperClearance, lowerClearance);
    if (upperClearance < tolerances.MinimumTeethClearance)
    {
        reject(HumanFaceIssue::TeethThroughLips,
               upperTeeth,
               upperLip,
               upperClearance,
               tolerances.MinimumTeethClearance);
    }
    if (lowerClearance < tolerances.MinimumTeethClearance)
    {
        reject(HumanFaceIssue::TeethThroughLips,
               lowerTeeth,
               lowerLip,
               lowerClearance,
               tolerances.MinimumTeethClearance);
    }
    for (usize f = 0; f < HUMAN_FACE_FEATURE_COUNT; ++f)
    {
        const FaceFeature& feature = model.Features[f];
        if (feature.AttachmentCount == 0)
        {
            continue;
        }
        const Vector3d neutral = feature.Position - ComputeAttachment(model.Points, feature);
        const Vector3d shaped = features[f] - ComputeAttachment(surface.Points, feature);
        const float64 drift = Distance(neutral, shaped);
        quality.MaximumAnchorDrift = Max(quality.MaximumAnchorDrift, drift);
        if (drift > tolerances.MaximumAnchorDrift)
        {
            reject(HumanFaceIssue::MisplacedAnchor, f, f, drift, tolerances.MaximumAnchorDrift);
        }
    }
    Array<uint64> shapedPairs;
    if (TryFindIntersections(points, model.Faces, shapedPairs) == false)
    {
        return false;
    }
    uint64 firstNew = 0;
    for (uint64 pair : shapedPairs)
    {
        bool isNeutral = false;
        for (uint64 neutralPair : neutralPairs)
        {
            isNeutral = isNeutral == true || neutralPair == pair;
        }
        if (isNeutral == true)
        {
            continue;
        }
        firstNew = quality.NewIntersections == 0 ? pair : Min(firstNew, pair);
        ++quality.NewIntersections;
    }
    if (quality.NewIntersections > 0)
    {
        reject(HumanFaceIssue::SelfIntersection, firstNew >> PAIR_SHIFT, firstNew & PAIR_MASK, 1, 0);
    }
    outQuality = quality;
    outFailure = failure;
    return true;
}

void RankFaceContributions(const FaceModel& model,
                           const FaceSurface& surface,
                           const FaceFailure& failure,
                           uint32& outFirst,
                           uint32& outSecond) noexcept
{
    StaticArray<uint32, MAX_CHECK_VERTICES> vertices{};
    usize vertexCount = 0;
    StaticArray<uint32, MAX_CHECK_FEATURES> features{};
    usize featureCount = 0;
    const auto addFace = [&](uint32 face) noexcept {
        for (uint32 corner : model.Faces[face])
        {
            vertices[vertexCount++] = corner;
        }
    };
    switch (failure.Issue)
    {
        case HumanFaceIssue::InvertedTriangle:
        case HumanFaceIssue::CollapsedTriangle:
        case HumanFaceIssue::StretchedTriangle:
            addFace(failure.Element);
            break;
        case HumanFaceIssue::SelfIntersection:
            addFace(failure.Element);
            addFace(failure.OtherElement);
            break;
        case HumanFaceIssue::StretchedTransition:
            vertices[vertexCount++] = failure.Element;
            vertices[vertexCount++] = failure.OtherElement;
            break;
        case HumanFaceIssue::CrossedEyelid:
        case HumanFaceIssue::UnexpectedLidState:
        case HumanFaceIssue::CrossedLips:
        case HumanFaceIssue::UnexpectedLipState:
        case HumanFaceIssue::TeethThroughLips:
            features[featureCount++] = failure.Element;
            features[featureCount++] = failure.OtherElement;
            break;
        case HumanFaceIssue::GlobePenetration:
        case HumanFaceIssue::DetachedEyelid: {
            const EyeFeatures& eye = FindEye(failure.Element);
            features[featureCount++] = failure.Element;
            features[featureCount++] = static_cast<uint32>(eye.Globe);
            features[featureCount++] = static_cast<uint32>(eye.InnerCanthus);
            features[featureCount++] = static_cast<uint32>(eye.OuterCanthus);
            break;
        }
        case HumanFaceIssue::MisplacedAnchor: {
            const FaceFeature& feature = model.Features[failure.Element];
            features[featureCount++] = failure.Element;
            for (usize i = 0; i < feature.AttachmentCount; ++i)
            {
                vertices[vertexCount++] = feature.Attachment[i];
            }
            break;
        }
        default:
            break;
    }
    const BorrowedView<const uint32> vertexSet{vertices.GetData(), vertexCount};
    const BorrowedView<const uint32> featureSet{features.GetData(), featureCount};
    const auto measure = [&](const BodyShape& shape, float64 weight) noexcept {
        return Abs(weight) * (SumOffsets(model.VertexOffsets, shape.VertexBegin, shape.VertexEnd, vertexSet) +
                              SumOffsets(model.FeatureOffsets, shape.GuideBegin, shape.GuideEnd, featureSet));
    };
    StaticArray<float64, MAX_FACE_CONTROLS> contributions{};
    for (usize t = 0; t < model.Targets.GetSize(); ++t)
    {
        contributions[model.Targets[t].Control] += measure(model.Targets[t], surface.TargetWeights[t]);
    }
    for (usize c = 0; c < model.Correctives.GetSize(); ++c)
    {
        const BodyShape& corrective = model.Correctives[c];
        const float64 amount = measure(corrective, surface.CorrectiveWeights[c]);
        contributions[model.Targets[corrective.FirstTarget].Control] += amount;
        contributions[model.Targets[corrective.SecondTarget].Control] += amount;
    }
    outFirst = NO_INDEX;
    outSecond = NO_INDEX;
    for (usize i = 0; i < model.Controls.GetSize(); ++i)
    {
        if (contributions[i] <= 0)
        {
            continue;
        }
        if (outFirst == NO_INDEX || contributions[i] > contributions[outFirst])
        {
            outSecond = outFirst;
            outFirst = static_cast<uint32>(i);
        }
        else if (outSecond == NO_INDEX || contributions[i] > contributions[outSecond])
        {
            outSecond = static_cast<uint32>(i);
        }
    }
}
} // namespace ludus::content::procedural::human
