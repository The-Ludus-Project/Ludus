// Parsing and canonical encoding of the H2 face manifest, its targets, recipes and poses.
// Contract: docs/architecture/human-character-generation.md#h2-facial-identity.

#include "internal/human_face_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 FACE_VERSION = 1;
constexpr uint64 REQUEST_VERSION = 1;
constexpr usize CORRECTIVE_TARGETS = 2;
constexpr StaticArray<std::string_view, HUMAN_FACE_FEATURE_COUNT> FEATURE_NAMES{{"left-globe",
                                                                                 "right-globe",
                                                                                 "left-inner-canthus",
                                                                                 "left-outer-canthus",
                                                                                 "right-inner-canthus",
                                                                                 "right-outer-canthus",
                                                                                 "left-upper-lid",
                                                                                 "left-lower-lid",
                                                                                 "right-upper-lid",
                                                                                 "right-lower-lid",
                                                                                 "upper-lip",
                                                                                 "lower-lip",
                                                                                 "left-mouth-corner",
                                                                                 "right-mouth-corner",
                                                                                 "upper-teeth",
                                                                                 "lower-teeth"}};
constexpr StaticArray<std::string_view, FACE_MEASUREMENT_VERTEX_COUNT> MEASUREMENT_VERTEX_NAMES{
    {"nose-tip", "left-jaw", "right-jaw"}};

GenerationStatus
Reject(HumanFaceDocument document, HumanFaceIssue issue, GenerationStatus status, HumanFaceReport& outReport) noexcept
{
    outReport.Document = document;
    outReport.Issue = issue;
    return status;
}

GenerationStatus
RejectDocument(HumanFaceDocument document, GenerationStatus status, HumanFaceReport& outReport) noexcept
{
    const HumanFaceIssue issue =
        status == GenerationStatus::OutOfMemory ? HumanFaceIssue::None : HumanFaceIssue::InvalidDocument;
    return Reject(document, issue, status, outReport);
}

bool Contains(const Array<uint32>& sorted, uint32 index) noexcept
{
    usize low = 0;
    usize high = sorted.GetSize();
    while (low < high)
    {
        const usize middle = low + ((high - low) / 2);
        if (sorted[middle] == index)
        {
            return true;
        }
        if (sorted[middle] < index)
        {
            low = middle + 1;
        }
        else
        {
            high = middle;
        }
    }
    return false;
}

// A non-empty array of strictly increasing vertex indices below vertexLimit.
bool TryReadVertexSet(JsonValue list, usize vertexLimit, Array<uint32>& outVertices) noexcept
{
    if (list.Array() == false || list.Count() == 0 || list.Count() > vertexLimit ||
        outVertices.TryResize(list.Count()) == false)
    {
        return false;
    }
    JsonArrayReader reader(list);
    for (usize i = 0; i < list.Count(); ++i)
    {
        uint64 index = 0;
        if (reader.ReadNext().Integer(index) == false || index >= vertexLimit || (i > 0 && index <= outVertices[i - 1]))
        {
            return false;
        }
        outVertices[i] = static_cast<uint32>(index);
    }
    return true;
}

bool TryReadRanges(JsonValue order, JsonValue records, usize capacity, Array<BodyControl>& outControls) noexcept
{
    if (TryReadOrder(order, records, capacity, outControls) == false)
    {
        return false;
    }
    for (BodyControl& control : outControls)
    {
        const JsonValue record = records.Get(control.Id.View());
        if (record.Fields({"minimum", "maximum"}) == false ||
            TryReadFinite(record.Get("minimum"), control.Minimum) == false ||
            TryReadFinite(record.Get("maximum"), control.Maximum) == false || control.Minimum > 0 ||
            control.Maximum < 0 || control.Minimum >= control.Maximum)
        {
            return false;
        }
    }
    return true;
}

bool TryReadControls(JsonValue root, FaceModel& inoutModel) noexcept
{
    Array<BodyControl> expressions;
    if (root.Get("controlOrder").Count() == 0 ||
        TryReadRanges(root.Get("controlOrder"), root.Get("controls"), MAX_HUMAN_FACE_CONTROLS, inoutModel.Controls) ==
            false ||
        TryReadRanges(root.Get("expressionOrder"), root.Get("expressions"), MAX_HUMAN_FACE_EXPRESSIONS, expressions) ==
            false)
    {
        return false;
    }
    inoutModel.IdentityCount = inoutModel.Controls.GetSize();
    for (const BodyControl& expression : expressions)
    {
        if (FindId(inoutModel.Controls, expression.Id.View()) != NO_INDEX ||
            inoutModel.Controls.TryAdd(expression) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadTargets(JsonValue root, FaceModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("targets");
    if (root.Get("targetOrder").Count() == 0 ||
        TryReadOrder(root.Get("targetOrder"), records, MAX_HUMAN_FACE_TARGETS, inoutModel.Targets) == false)
    {
        return false;
    }
    for (BodyShape& target : inoutModel.Targets)
    {
        const JsonValue record = records.Get(target.Id.View());
        std::string_view control;
        if (record.Fields({"control", "response"}) == false || TryReadId(record.Get("control"), control) == false)
        {
            return false;
        }
        target.Control = FindId(inoutModel.Controls, control);
        if (target.Control == NO_INDEX ||
            TryReadResponse(record.Get("response"), inoutModel.Controls[target.Control], target) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadCorrectives(JsonValue root, FaceModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("correctives");
    if (TryReadOrder(root.Get("correctiveOrder"), records, MAX_HUMAN_FACE_CORRECTIVES, inoutModel.Correctives) == false)
    {
        return false;
    }
    for (usize i = 0; i < inoutModel.Correctives.GetSize(); ++i)
    {
        BodyShape& corrective = inoutModel.Correctives[i];
        const JsonValue record = records.Get(corrective.Id.View());
        const JsonValue pair = record.Get("targets");
        std::string_view first;
        std::string_view second;
        if (record.Fields({"targets"}) == false || pair.Count() != CORRECTIVE_TARGETS ||
            TryReadId(pair.At(0), first) == false || TryReadId(pair.At(1), second) == false ||
            FindId(inoutModel.Targets, corrective.Id.View()) != NO_INDEX)
        {
            return false;
        }
        corrective.FirstTarget = FindId(inoutModel.Targets, first);
        corrective.SecondTarget = FindId(inoutModel.Targets, second);
        if (corrective.FirstTarget == NO_INDEX || corrective.SecondTarget == NO_INDEX ||
            corrective.FirstTarget == corrective.SecondTarget)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            const BodyShape& other = inoutModel.Correctives[j];
            if ((other.FirstTarget == corrective.FirstTarget && other.SecondTarget == corrective.SecondTarget) ||
                (other.FirstTarget == corrective.SecondTarget && other.SecondTarget == corrective.FirstTarget))
            {
                return false;
            }
        }
    }
    return true;
}

bool TryReadFeatures(JsonValue features, FaceModel& inoutModel) noexcept
{
    if (features.Object() == false || features.MemberCount() != HUMAN_FACE_FEATURE_COUNT)
    {
        return false;
    }
    const usize vertexCount = inoutModel.Points.GetSize();
    for (usize f = 0; f < HUMAN_FACE_FEATURE_COUNT; ++f)
    {
        const JsonValue record = features.Get(FEATURE_NAMES[f]);
        const JsonValue attachment = record.Get("attachment");
        FaceFeature& feature = inoutModel.Features[f];
        if (record.Fields({"position", "attachment"}) == false ||
            TryReadVector(record.Get("position"), feature.Position) == false ||
            Abs(feature.Position.X) > MAX_COORDINATE_METRES || Abs(feature.Position.Y) > MAX_COORDINATE_METRES ||
            Abs(feature.Position.Z) > MAX_COORDINATE_METRES || attachment.Array() == false ||
            attachment.Count() > MAX_HUMAN_FACE_ATTACHMENT_VERTICES)
        {
            return false;
        }
        feature.AttachmentCount = attachment.Count();
        for (usize i = 0; i < feature.AttachmentCount; ++i)
        {
            uint64 index = 0;
            if (attachment.At(i).Integer(index) == false || index >= vertexCount)
            {
                return false;
            }
            feature.Attachment[i] = static_cast<uint32>(index);
            for (usize j = 0; j < i; ++j)
            {
                if (feature.Attachment[j] == feature.Attachment[i])
                {
                    return false;
                }
            }
        }
    }
    return true;
}

bool TryReadMeasurementVertices(JsonValue record, FaceModel& inoutModel) noexcept
{
    if (record.Fields({"nose-tip", "left-jaw", "right-jaw"}) == false)
    {
        return false;
    }
    for (usize i = 0; i < FACE_MEASUREMENT_VERTEX_COUNT; ++i)
    {
        uint64 index = 0;
        if (record.Get(MEASUREMENT_VERTEX_NAMES[i]).Integer(index) == false || index >= inoutModel.Points.GetSize())
        {
            return false;
        }
        inoutModel.MeasurementVertices[i] = static_cast<uint32>(index);
    }
    return true;
}

bool TryReadOpening(JsonValue value, std::string_view closed, FaceOpening& outOpening) noexcept
{
    std::string_view text;
    if (value.String(text) == false || (text != closed && text != "open"))
    {
        return false;
    }
    outOpening = text == "open" ? FaceOpening::Open : FaceOpening::Closed;
    return true;
}

bool TryReadPoseTests(JsonValue root, FaceModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("poseTests");
    if (TryReadOrder(root.Get("poseTestOrder"), records, MAX_HUMAN_FACE_POSE_TESTS, inoutModel.PoseTests) == false)
    {
        return false;
    }
    for (FacePoseTest& test : inoutModel.PoseTests)
    {
        const JsonValue record = records.Get(test.Id.View());
        const JsonValue weights = record.Get("expressions");
        if (record.Fields({"expressions", "lids", "lips"}) == false || weights.Object() == false ||
            weights.MemberCount() == 0 || TryReadOpening(record.Get("lids"), "closed", test.Lids) == false ||
            TryReadOpening(record.Get("lips"), "sealed", test.Lips) == false)
        {
            return false;
        }
        for (usize i = 0; i < weights.MemberCount(); ++i)
        {
            std::string_view name;
            JsonValue value;
            if (weights.MemberAt(i, name, value) == false)
            {
                return false;
            }
            const uint32 expression = FindId(inoutModel.Controls, name);
            if (expression == NO_INDEX || IsExpression(inoutModel, expression) == false ||
                TryReadFinite(value, test.Weights[expression]) == false ||
                test.Weights[expression] < inoutModel.Controls[expression].Minimum ||
                test.Weights[expression] > inoutModel.Controls[expression].Maximum)
            {
                return false;
            }
        }
    }
    return true;
}

bool TryReadTolerances(JsonValue record, FaceTolerances& outTolerances) noexcept
{
    FaceTolerances tolerances;
    if (record.Fields({"maximumOffsetMetres",
                       "maximumTransitionOffsetMetres",
                       "minimumAreaRatio",
                       "maximumAreaRatio",
                       "minimumNormalAlignment",
                       "maximumTransitionStretch",
                       "lidContactMetres",
                       "lipContactMetres",
                       "minimumLidClearanceMetres",
                       "maximumLidClearanceMetres",
                       "minimumTeethClearanceMetres",
                       "maximumAnchorDriftMetres"}) == false ||
        TryReadFinite(record.Get("maximumOffsetMetres"), tolerances.MaximumOffset) == false ||
        TryReadFinite(record.Get("maximumTransitionOffsetMetres"), tolerances.MaximumTransitionOffset) == false ||
        TryReadFinite(record.Get("minimumAreaRatio"), tolerances.MinimumAreaRatio) == false ||
        TryReadFinite(record.Get("maximumAreaRatio"), tolerances.MaximumAreaRatio) == false ||
        TryReadFinite(record.Get("minimumNormalAlignment"), tolerances.MinimumNormalAlignment) == false ||
        TryReadFinite(record.Get("maximumTransitionStretch"), tolerances.MaximumTransitionStretch) == false ||
        TryReadFinite(record.Get("lidContactMetres"), tolerances.LidContact) == false ||
        TryReadFinite(record.Get("lipContactMetres"), tolerances.LipContact) == false ||
        TryReadFinite(record.Get("minimumLidClearanceMetres"), tolerances.MinimumLidClearance) == false ||
        TryReadFinite(record.Get("maximumLidClearanceMetres"), tolerances.MaximumLidClearance) == false ||
        TryReadFinite(record.Get("minimumTeethClearanceMetres"), tolerances.MinimumTeethClearance) == false ||
        TryReadFinite(record.Get("maximumAnchorDriftMetres"), tolerances.MaximumAnchorDrift) == false)
    {
        return false;
    }
    if (tolerances.MaximumOffset <= 0 || tolerances.MaximumOffset > MAX_COORDINATE_METRES ||
        tolerances.MaximumTransitionOffset < 0 || tolerances.MaximumTransitionOffset > tolerances.MaximumOffset ||
        tolerances.MinimumAreaRatio <= 0 || tolerances.MinimumAreaRatio > 1 || tolerances.MaximumAreaRatio < 1 ||
        tolerances.MinimumNormalAlignment <= -1 || tolerances.MinimumNormalAlignment > 1 ||
        tolerances.MaximumTransitionStretch <= 0 || tolerances.LidContact < 0 || tolerances.LipContact < 0 ||
        tolerances.MinimumLidClearance > tolerances.MaximumLidClearance || tolerances.MaximumLidClearance <= 0 ||
        tolerances.MinimumTeethClearance < 0 || tolerances.MaximumAnchorDrift <= 0)
    {
        return false;
    }
    outTolerances = tolerances;
    return true;
}

bool IsIdentityShape(const FaceModel& model, const BodyShape& shape) noexcept
{
    if (shape.Control != NO_INDEX)
    {
        return IsExpression(model, shape.Control) == false;
    }
    return IsExpression(model, model.Targets[shape.FirstTarget].Control) == false &&
           IsExpression(model, model.Targets[shape.SecondTarget].Control) == false;
}

bool TryReadShape(JsonValue record, BodyShape& inoutShape, FaceModel& inoutModel) noexcept
{
    const JsonValue vertices = record.Get("vertices");
    const JsonValue offsets = record.Get("offsets");
    const JsonValue features = record.Get("features");
    if (record.Fields({"vertices", "offsets", "features"}) == false || vertices.Array() == false ||
        vertices.Count() != offsets.Count() || vertices.Count() > inoutModel.Region.GetSize() ||
        features.Object() == false)
    {
        return false;
    }
    const FaceTolerances& tolerances = inoutModel.Tolerances;
    // The neck transition band limits only persistent identity; expressions are checked by the stretch they cause.
    const bool isIdentity = IsIdentityShape(inoutModel, inoutShape);
    inoutShape.VertexBegin = inoutModel.VertexOffsets.GetSize();
    JsonArrayReader indices(vertices);
    JsonArrayReader values(offsets);
    for (usize i = 0; i < vertices.Count(); ++i)
    {
        uint64 index = 0;
        ShapeOffset entry;
        if (indices.ReadNext().Integer(index) == false || index >= inoutModel.Points.GetSize() ||
            Contains(inoutModel.Region, static_cast<uint32>(index)) == false ||
            TryReadVector(values.ReadNext(), entry.Offset) == false ||
            Length(entry.Offset) > tolerances.MaximumOffset ||
            (i > 0 && index <= inoutModel.VertexOffsets[inoutModel.VertexOffsets.GetSize() - 1].Index))
        {
            return false;
        }
        entry.Index = static_cast<uint32>(index);
        if ((isIdentity == true && Contains(inoutModel.Transition, entry.Index) == true &&
             Length(entry.Offset) > tolerances.MaximumTransitionOffset) ||
            inoutModel.VertexOffsets.TryAdd(entry) == false)
        {
            return false;
        }
    }
    inoutShape.VertexEnd = inoutModel.VertexOffsets.GetSize();
    inoutShape.GuideBegin = inoutModel.FeatureOffsets.GetSize();
    for (usize f = 0; f < HUMAN_FACE_FEATURE_COUNT; ++f)
    {
        const JsonValue value = features.Get(FEATURE_NAMES[f]);
        if (value.Valid() == false)
        {
            continue;
        }
        ShapeOffset entry;
        entry.Index = static_cast<uint32>(f);
        if (TryReadVector(value, entry.Offset) == false || Length(entry.Offset) > tolerances.MaximumOffset ||
            inoutModel.FeatureOffsets.TryAdd(entry) == false)
        {
            return false;
        }
    }
    inoutShape.GuideEnd = inoutModel.FeatureOffsets.GetSize();
    return inoutShape.GuideEnd - inoutShape.GuideBegin == features.MemberCount();
}

GenerationStatus TryReadShapes(Input targets, FaceModel& inoutModel, HumanFaceReport& outReport) noexcept
{
    JsonDocument document;
    const GenerationStatus status = ReadDocument(targets, MAX_HUMAN_FACE_TARGETS_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return RejectDocument(HumanFaceDocument::Targets, status, outReport);
    }
    const JsonValue root = document.Root();
    const JsonValue shapes = root.Get("shapes");
    uint64 schema = 0;
    if (root.Fields({"schema", "shapes"}) == false || root.Get("schema").Integer(schema) == false ||
        schema != FACE_VERSION || shapes.Object() == false ||
        shapes.MemberCount() != inoutModel.Targets.GetSize() + inoutModel.Correctives.GetSize())
    {
        return RejectDocument(HumanFaceDocument::Targets, GenerationStatus::InvalidInput, outReport);
    }
    for (Array<BodyShape>* list : {&inoutModel.Targets, &inoutModel.Correctives})
    {
        for (BodyShape& shape : *list)
        {
            const JsonValue record = shapes.Get(shape.Id.View());
            if (record.Valid() == false || TryReadShape(record, shape, inoutModel) == false)
            {
                return RejectDocument(HumanFaceDocument::Targets, GenerationStatus::InvalidInput, outReport);
            }
        }
    }
    return GenerationStatus::Success;
}

bool TryCopyGeometry(const FaceModel& source, FaceModel& inoutModel) noexcept
{
    if (inoutModel.Points.TryAddRange({source.Points.GetData(), source.Points.GetSize()}) == false ||
        inoutModel.Faces.TryAddRange({source.Faces.GetData(), source.Faces.GetSize()}) == false ||
        inoutModel.Neck.TryAddRange({source.Neck.GetData(), source.Neck.GetSize()}) == false ||
        inoutModel.Region.TryAddRange({source.Region.GetData(), source.Region.GetSize()}) == false ||
        inoutModel.Transition.TryAddRange({source.Transition.GetData(), source.Transition.GetSize()}) == false)
    {
        return false;
    }
    inoutModel.Features = source.Features;
    inoutModel.MeasurementVertices = source.MeasurementVertices;
    inoutModel.Topology = source.Topology;
    inoutModel.Positions = source.Positions;
    inoutModel.Tolerances = source.Tolerances;
    inoutModel.Face = source.Face;
    inoutModel.Revision = source.Revision;
    return true;
}

bool TryCopyShape(const FaceModel& source, const BodyShape& shape, BodyShape& inoutCopy, FaceModel& inoutModel) noexcept
{
    inoutCopy.VertexBegin = inoutModel.VertexOffsets.GetSize();
    inoutCopy.GuideBegin = inoutModel.FeatureOffsets.GetSize();
    if (inoutModel.VertexOffsets.TryAddRange(
            {source.VertexOffsets.GetData() + shape.VertexBegin, shape.VertexEnd - shape.VertexBegin}) == false ||
        inoutModel.FeatureOffsets.TryAddRange(
            {source.FeatureOffsets.GetData() + shape.GuideBegin, shape.GuideEnd - shape.GuideBegin}) == false)
    {
        return false;
    }
    inoutCopy.VertexEnd = inoutModel.VertexOffsets.GetSize();
    inoutCopy.GuideEnd = inoutModel.FeatureOffsets.GetSize();
    return true;
}

void WriteOpening(FaceOpening opening, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(opening));
}

bool TryReadOpeningCode(GenerationByteReader& inoutReader, FaceOpening& outOpening) noexcept
{
    const uint32 code = inoutReader.ReadUInt32();
    if (code > static_cast<uint32>(FaceOpening::Open))
    {
        return false;
    }
    outOpening = static_cast<FaceOpening>(code);
    return true;
}

bool TryDecodeShape(GenerationByteReader& inoutReader, BodyShape& inoutShape, FaceModel& inoutModel) noexcept
{
    return TryReadOffsetRange(inoutReader,
                              inoutModel.Points.GetSize(),
                              inoutModel.VertexOffsets,
                              inoutShape.VertexBegin,
                              inoutShape.VertexEnd) == true &&
           TryReadOffsetRange(inoutReader,
                              HUMAN_FACE_FEATURE_COUNT,
                              inoutModel.FeatureOffsets,
                              inoutShape.GuideBegin,
                              inoutShape.GuideEnd) == true;
}
} // namespace

std::string_view GetFeatureName(usize feature) noexcept
{
    return feature < HUMAN_FACE_FEATURE_COUNT ? FEATURE_NAMES[feature] : std::string_view{};
}

GenerationStatus TryReadFace(Input face,
                             Input targets,
                             const FamilyModel& family,
                             FaceModel& outModel,
                             HumanFaceReport& outReport) noexcept
{
    if (face.GetSize() > MAX_HUMAN_FACE_BYTES)
    {
        return Reject(HumanFaceDocument::Face, HumanFaceIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    if (targets.GetSize() > MAX_HUMAN_FACE_TARGETS_BYTES)
    {
        return Reject(HumanFaceDocument::Targets, HumanFaceIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    if (outModel.Points.TryAddRange({family.Points.GetData(), family.Points.GetSize()}) == false ||
        outModel.Faces.TryAddRange({family.Faces.GetData(), family.Faces.GetSize()}) == false ||
        outModel.Neck.TryAddRange({family.Neck.GetData(), family.Neck.GetSize()}) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    outModel.Topology = family.Triangles;
    outModel.Positions = family.Positions;
    {
        JsonDocument document;
        const GenerationStatus status = ReadDocument(face, MAX_HUMAN_FACE_BYTES, document);
        if (status != GenerationStatus::Success)
        {
            return RejectDocument(HumanFaceDocument::Face, status, outReport);
        }
        const JsonValue root = document.Root();
        uint64 schema = 0;
        uint64 familyRevision = 0;
        std::string_view faceId;
        std::string_view familyId;
        GenerationDigest triangles;
        GenerationDigest targetsDigest;
        const usize vertexCount = outModel.Points.GetSize();
        if (root.Fields({"schema",
                         "face",
                         "revision",
                         "family",
                         "familyRevision",
                         "trianglesSha256",
                         "targetsSha256",
                         "attribution",
                         "license",
                         "region",
                         "transition",
                         "controlOrder",
                         "controls",
                         "expressionOrder",
                         "expressions",
                         "targetOrder",
                         "targets",
                         "correctiveOrder",
                         "correctives",
                         "features",
                         "measurementVertices",
                         "poseTestOrder",
                         "poseTests",
                         "tolerances"}) == false ||
            root.Get("schema").Integer(schema) == false || schema != FACE_VERSION ||
            TryReadId(root.Get("face"), faceId) == false || outModel.Face.Set(faceId) == false ||
            root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
            TryReadId(root.Get("family"), familyId) == false ||
            root.Get("familyRevision").Integer(familyRevision) == false || familyRevision == 0 ||
            TryReadDigest(root.Get("trianglesSha256"), triangles) == false ||
            TryReadDigest(root.Get("targetsSha256"), targetsDigest) == false ||
            IsReadableText(root.Get("attribution")) == false || IsReadableText(root.Get("license")) == false ||
            TryReadVertexSet(root.Get("region"), vertexCount, outModel.Region) == false ||
            TryReadVertexSet(root.Get("transition"), vertexCount, outModel.Transition) == false ||
            TryReadControls(root, outModel) == false || TryReadTargets(root, outModel) == false ||
            TryReadCorrectives(root, outModel) == false || TryReadFeatures(root.Get("features"), outModel) == false ||
            TryReadMeasurementVertices(root.Get("measurementVertices"), outModel) == false ||
            TryReadPoseTests(root, outModel) == false ||
            TryReadTolerances(root.Get("tolerances"), outModel.Tolerances) == false)
        {
            return RejectDocument(HumanFaceDocument::Face, GenerationStatus::InvalidInput, outReport);
        }
        // The seam stays shared with the body: no face shape may move it, and the band lies inside the region.
        for (uint32 vertex : outModel.Neck)
        {
            if (Contains(outModel.Region, vertex) == true)
            {
                return RejectDocument(HumanFaceDocument::Face, GenerationStatus::InvalidInput, outReport);
            }
        }
        for (uint32 vertex : outModel.Transition)
        {
            if (Contains(outModel.Region, vertex) == false)
            {
                return RejectDocument(HumanFaceDocument::Face, GenerationStatus::InvalidInput, outReport);
            }
        }
        if (familyId != family.Family || familyRevision != family.Revision || triangles != family.Triangles)
        {
            return Reject(HumanFaceDocument::Face,
                          HumanFaceIssue::StaleTargets,
                          GenerationStatus::ConstraintFailed,
                          outReport);
        }
        if (targetsDigest != ComputeGenerationDigest(targets))
        {
            return Reject(HumanFaceDocument::Targets,
                          HumanFaceIssue::StaleTargets,
                          GenerationStatus::ConstraintFailed,
                          outReport);
        }
    }
    return TryReadShapes(targets, outModel, outReport);
}

GenerationStatus TryReadFaceRequest(Input request,
                                    HumanFaceDocument document,
                                    const FaceModel& model,
                                    FaceRequest& outRequest,
                                    HumanFaceReport& outReport) noexcept
{
    const bool isPose = document == HumanFaceDocument::Pose;
    const usize limit = isPose == true ? MAX_HUMAN_FACE_POSE_BYTES : MAX_HUMAN_FACE_RECIPE_BYTES;
    const char* const key = isPose == true ? "expressions" : "controls";
    if (request.GetSize() > limit)
    {
        return Reject(document, HumanFaceIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    JsonDocument json;
    const GenerationStatus status = ReadDocument(request, limit, json);
    if (status != GenerationStatus::Success)
    {
        return RejectDocument(document, status, outReport);
    }
    const JsonValue root = json.Root();
    const JsonValue entries = root.Get(key);
    uint64 schema = 0;
    if (root.Fields({"schema", key}) == false || root.Get("schema").Integer(schema) == false ||
        schema != REQUEST_VERSION || entries.Object() == false || entries.MemberCount() > model.Controls.GetSize())
    {
        return RejectDocument(document, GenerationStatus::InvalidInput, outReport);
    }
    FaceRequest parsed;
    for (usize i = 0; i < entries.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue value;
        if (entries.MemberAt(i, name, value) == false)
        {
            return RejectDocument(document, GenerationStatus::InvalidInput, outReport);
        }
        const uint32 control = FindId(model.Controls, name);
        if (control == NO_INDEX)
        {
            SetReportId(name, outReport.FirstControl);
            const HumanFaceIssue issue =
                isPose == true ? HumanFaceIssue::UnknownExpression : HumanFaceIssue::UnknownControl;
            return Reject(document, issue, GenerationStatus::InvalidInput, outReport);
        }
        if (IsExpression(model, control) != isPose)
        {
            SetReportId(name, outReport.FirstControl);
            const HumanFaceIssue issue =
                isPose == true ? HumanFaceIssue::ControlInPose : HumanFaceIssue::ExpressionInRecipe;
            return Reject(document, issue, GenerationStatus::InvalidInput, outReport);
        }
        if (parsed.IsExplicit[control] == true || TryReadFinite(value, parsed.Values[control]) == false)
        {
            return RejectDocument(document, GenerationStatus::InvalidInput, outReport);
        }
        parsed.IsExplicit[control] = true;
        const BodyControl& range = model.Controls[control];
        const float64 requested = parsed.Values[control];
        if (requested < range.Minimum || requested > range.Maximum)
        {
            SetReportId(name, outReport.FirstControl);
            SetReportId(name, outReport.RepairControl);
            outReport.Value = requested;
            outReport.SupportedMinimum = range.Minimum;
            outReport.SupportedMaximum = range.Maximum;
            outReport.HasRepair = true;
            outReport.RepairValue = Clamp(requested, range.Minimum, range.Maximum);
            const HumanFaceIssue issue =
                isPose == true ? HumanFaceIssue::ExpressionOutOfRange : HumanFaceIssue::ControlOutOfRange;
            return Reject(document, issue, GenerationStatus::InvalidInput, outReport);
        }
    }
    outRequest = parsed;
    return GenerationStatus::Success;
}

bool TryCopyIdentity(const FaceModel& model, FaceModel& outIdentity) noexcept
{
    if (TryCopyGeometry(model, outIdentity) == false ||
        outIdentity.Controls.TryAddRange({model.Controls.GetData(), model.IdentityCount}) == false)
    {
        return false;
    }
    outIdentity.IdentityCount = model.IdentityCount;
    StaticArray<uint32, MAX_HUMAN_FACE_TARGETS> remap{};
    for (usize t = 0; t < model.Targets.GetSize(); ++t)
    {
        const BodyShape& target = model.Targets[t];
        remap[t] = NO_INDEX;
        if (IsExpression(model, target.Control) == true)
        {
            continue;
        }
        remap[t] = static_cast<uint32>(outIdentity.Targets.GetSize());
        BodyShape copy = target;
        if (TryCopyShape(model, target, copy, outIdentity) == false || outIdentity.Targets.TryAdd(copy) == false)
        {
            return false;
        }
    }
    for (const BodyShape& corrective : model.Correctives)
    {
        if (remap[corrective.FirstTarget] == NO_INDEX || remap[corrective.SecondTarget] == NO_INDEX)
        {
            continue;
        }
        BodyShape copy = corrective;
        copy.FirstTarget = remap[corrective.FirstTarget];
        copy.SecondTarget = remap[corrective.SecondTarget];
        if (TryCopyShape(model, corrective, copy, outIdentity) == false ||
            outIdentity.Correctives.TryAdd(copy) == false)
        {
            return false;
        }
    }
    return true;
}

void WriteFaceParameters(const FaceModel& model, const FaceValues& values, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteDigest(model.Topology);
    outWriter.WriteDigest(model.Positions);
    outWriter.WriteUInt32(static_cast<uint32>(model.Points.GetSize()));
    for (const Vector3d& point : model.Points)
    {
        WriteVector(point, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Faces.GetSize()));
    for (const Triangle& face : model.Faces)
    {
        for (uint32 corner : face)
        {
            outWriter.WriteUInt32(corner);
        }
    }
    for (const Array<uint32>* list : {&model.Neck, &model.Region, &model.Transition})
    {
        outWriter.WriteUInt32(static_cast<uint32>(list->GetSize()));
        for (uint32 vertex : *list)
        {
            outWriter.WriteUInt32(vertex);
        }
    }
    for (const FaceFeature& feature : model.Features)
    {
        WriteVector(feature.Position, outWriter);
        outWriter.WriteUInt32(static_cast<uint32>(feature.AttachmentCount));
        for (usize i = 0; i < feature.AttachmentCount; ++i)
        {
            outWriter.WriteUInt32(feature.Attachment[i]);
        }
    }
    for (uint32 vertex : model.MeasurementVertices)
    {
        outWriter.WriteUInt32(vertex);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.IdentityCount));
    outWriter.WriteUInt32(static_cast<uint32>(model.Controls.GetSize()));
    for (usize i = 0; i < model.Controls.GetSize(); ++i)
    {
        WriteFloat(model.Controls[i].Minimum, outWriter);
        WriteFloat(model.Controls[i].Maximum, outWriter);
        WriteFloat(values[i], outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Targets.GetSize()));
    for (const BodyShape& target : model.Targets)
    {
        outWriter.WriteUInt32(target.Control);
        outWriter.WriteUInt32(static_cast<uint32>(target.KnotCount));
        for (usize i = 0; i < target.KnotCount; ++i)
        {
            WriteFloat(target.Knots[i].Control, outWriter);
            WriteFloat(target.Knots[i].Weight, outWriter);
        }
        WriteOffsets(model.VertexOffsets, target.VertexBegin, target.VertexEnd, outWriter);
        WriteOffsets(model.FeatureOffsets, target.GuideBegin, target.GuideEnd, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Correctives.GetSize()));
    for (const BodyShape& corrective : model.Correctives)
    {
        outWriter.WriteUInt32(corrective.FirstTarget);
        outWriter.WriteUInt32(corrective.SecondTarget);
        WriteOffsets(model.VertexOffsets, corrective.VertexBegin, corrective.VertexEnd, outWriter);
        WriteOffsets(model.FeatureOffsets, corrective.GuideBegin, corrective.GuideEnd, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.PoseTests.GetSize()));
    for (const FacePoseTest& test : model.PoseTests)
    {
        for (usize i = 0; i < model.Controls.GetSize(); ++i)
        {
            WriteFloat(test.Weights[i], outWriter);
        }
        WriteOpening(test.Lids, outWriter);
        WriteOpening(test.Lips, outWriter);
    }
    const FaceTolerances& tolerances = model.Tolerances;
    for (float64 value : {tolerances.MaximumOffset,
                          tolerances.MaximumTransitionOffset,
                          tolerances.MinimumAreaRatio,
                          tolerances.MaximumAreaRatio,
                          tolerances.MinimumNormalAlignment,
                          tolerances.MaximumTransitionStretch,
                          tolerances.LidContact,
                          tolerances.LipContact,
                          tolerances.MinimumLidClearance,
                          tolerances.MaximumLidClearance,
                          tolerances.MinimumTeethClearance,
                          tolerances.MaximumAnchorDrift})
    {
        WriteFloat(value, outWriter);
    }
}

bool TryDecodeFaceParameters(Input parameters, FaceModel& outModel, FaceValues& outValues) noexcept
{
    GenerationByteReader reader(parameters);
    outModel.Topology = reader.ReadDigest();
    outModel.Positions = reader.ReadDigest();
    const uint32 vertexCount = reader.ReadUInt32();
    if (vertexCount < CORNERS || vertexCount > MAX_HUMAN_VERTICES || outModel.Points.TryResize(vertexCount) == false)
    {
        return false;
    }
    for (Vector3d& point : outModel.Points)
    {
        point = ReadVector(reader);
    }
    const uint32 faceCount = reader.ReadUInt32();
    if (faceCount == 0 || faceCount > MAX_HUMAN_TRIANGLES || outModel.Faces.TryResize(faceCount) == false)
    {
        return false;
    }
    for (Triangle& face : outModel.Faces)
    {
        for (uint32& corner : face)
        {
            corner = reader.ReadUInt32();
            if (corner >= vertexCount)
            {
                return false;
            }
        }
    }
    if (TryReadIndices(reader, MAX_NECK_VERTICES, vertexCount, outModel.Neck) == false ||
        TryReadIndices(reader, vertexCount, vertexCount, outModel.Region) == false ||
        TryReadIndices(reader, vertexCount, vertexCount, outModel.Transition) == false)
    {
        return false;
    }
    for (FaceFeature& feature : outModel.Features)
    {
        feature.Position = ReadVector(reader);
        feature.AttachmentCount = reader.ReadUInt32();
        if (feature.AttachmentCount > MAX_HUMAN_FACE_ATTACHMENT_VERTICES)
        {
            return false;
        }
        for (usize i = 0; i < feature.AttachmentCount; ++i)
        {
            feature.Attachment[i] = reader.ReadUInt32();
            if (feature.Attachment[i] >= vertexCount)
            {
                return false;
            }
        }
    }
    for (uint32& vertex : outModel.MeasurementVertices)
    {
        vertex = reader.ReadUInt32();
        if (vertex >= vertexCount)
        {
            return false;
        }
    }
    outModel.IdentityCount = reader.ReadUInt32();
    const uint32 controlCount = reader.ReadUInt32();
    if (outModel.IdentityCount == 0 || outModel.IdentityCount > MAX_HUMAN_FACE_CONTROLS ||
        controlCount < outModel.IdentityCount || controlCount - outModel.IdentityCount > MAX_HUMAN_FACE_EXPRESSIONS ||
        outModel.Controls.TryResize(controlCount) == false)
    {
        return false;
    }
    outValues = {};
    for (usize i = 0; i < controlCount; ++i)
    {
        outModel.Controls[i].Minimum = ReadFloat(reader);
        outModel.Controls[i].Maximum = ReadFloat(reader);
        outValues[i] = ReadFloat(reader);
    }
    const uint32 targetCount = reader.ReadUInt32();
    if (targetCount == 0 || targetCount > MAX_HUMAN_FACE_TARGETS || outModel.Targets.TryResize(targetCount) == false)
    {
        return false;
    }
    for (BodyShape& target : outModel.Targets)
    {
        target.Control = reader.ReadUInt32();
        target.KnotCount = reader.ReadUInt32();
        if (target.Control >= controlCount || target.KnotCount < 2 || target.KnotCount > MAX_HUMAN_RESPONSE_KNOTS)
        {
            return false;
        }
        for (usize i = 0; i < target.KnotCount; ++i)
        {
            target.Knots[i].Control = ReadFloat(reader);
            target.Knots[i].Weight = ReadFloat(reader);
        }
        if (TryDecodeShape(reader, target, outModel) == false)
        {
            return false;
        }
    }
    const uint32 correctiveCount = reader.ReadUInt32();
    if (correctiveCount > MAX_HUMAN_FACE_CORRECTIVES || outModel.Correctives.TryResize(correctiveCount) == false)
    {
        return false;
    }
    for (BodyShape& corrective : outModel.Correctives)
    {
        corrective.FirstTarget = reader.ReadUInt32();
        corrective.SecondTarget = reader.ReadUInt32();
        if (corrective.FirstTarget >= targetCount || corrective.SecondTarget >= targetCount ||
            TryDecodeShape(reader, corrective, outModel) == false)
        {
            return false;
        }
    }
    const uint32 testCount = reader.ReadUInt32();
    if (testCount > MAX_HUMAN_FACE_POSE_TESTS || outModel.PoseTests.TryResize(testCount) == false)
    {
        return false;
    }
    for (FacePoseTest& test : outModel.PoseTests)
    {
        for (usize i = 0; i < controlCount; ++i)
        {
            test.Weights[i] = ReadFloat(reader);
        }
        if (TryReadOpeningCode(reader, test.Lids) == false || TryReadOpeningCode(reader, test.Lips) == false)
        {
            return false;
        }
    }
    FaceTolerances& tolerances = outModel.Tolerances;
    for (float64* field : {&tolerances.MaximumOffset,
                           &tolerances.MaximumTransitionOffset,
                           &tolerances.MinimumAreaRatio,
                           &tolerances.MaximumAreaRatio,
                           &tolerances.MinimumNormalAlignment,
                           &tolerances.MaximumTransitionStretch,
                           &tolerances.LidContact,
                           &tolerances.LipContact,
                           &tolerances.MinimumLidClearance,
                           &tolerances.MaximumLidClearance,
                           &tolerances.MinimumTeethClearance,
                           &tolerances.MaximumAnchorDrift})
    {
        *field = ReadFloat(reader);
    }
    return reader.IsAtEnd() == true;
}

GenerationDigest DigestPositions(const Array<Vector3d>& points) noexcept
{
    GenerationByteWriter positions;
    for (const Vector3d& point : points)
    {
        WriteVector(point, positions);
    }
    return positions.HasFailed() == true ? GenerationDigest{} : positions.ComputeDigest();
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the identity comes first, as in every face control array.
FaceValues WithExpressions(const FaceModel& model, const FaceValues& identity, const FaceValues& expressions) noexcept
{
    FaceValues values = identity;
    for (usize i = model.IdentityCount; i < model.Controls.GetSize(); ++i)
    {
        values[i] = expressions[i];
    }
    return values;
}

GenerationStatus
TryReadFacePlan(const HumanFaceInputs& inputs, FaceInputs& outInputs, HumanFaceReport& outReport) noexcept
{
    outInputs.HasBody =
        inputs.Body.IsEmpty() == false || inputs.BodyTargets.IsEmpty() == false || inputs.BodyRecipe.IsEmpty() == false;
    GenerationStatus status = GenerationStatus::Success;
    if (outInputs.HasBody == true)
    {
        const HumanBodyInputs body{inputs.Family, inputs.Mesh, inputs.Body, inputs.BodyTargets, inputs.BodyRecipe};
        status = TryReadBodyRequest(body, outInputs.Body, outReport.Body);
        if (status != GenerationStatus::Success)
        {
            return Reject(HumanFaceDocument::Body, HumanFaceIssue::RejectedBody, status, outReport);
        }
    }
    else
    {
        status = TryReadFamily(inputs.Family, inputs.Mesh, outInputs.Body.Family);
        if (status != GenerationStatus::Success)
        {
            return RejectDocument(HumanFaceDocument::Family, status, outReport);
        }
    }
    status = TryReadFace(inputs.Face, inputs.Targets, outInputs.Body.Family, outInputs.Model, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    FaceRequest recipe;
    status = TryReadFaceRequest(inputs.Recipe, HumanFaceDocument::Recipe, outInputs.Model, recipe, outReport);
    if (status == GenerationStatus::Success)
    {
        outInputs.Identity = recipe.Values;
    }
    return status;
}
} // namespace ludus::content::procedural::human
