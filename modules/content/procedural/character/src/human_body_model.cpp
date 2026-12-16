#include "internal/human_body_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 BODY_VERSION = 1;
constexpr uint64 RECIPE_VERSION = 1;
constexpr usize RESPONSE_KNOT_FIELDS = 2;
constexpr usize CORRECTIVE_TARGETS = 2;
constexpr usize EXCLUSION_CONTROLS = 2;
constexpr usize MIN_GIRTH_VERTICES = 3;
constexpr usize MAX_GIRTH_VERTICES = 64;
constexpr StaticArray<std::string_view, MEASUREMENT_COUNT> MEASUREMENT_NAMES{{"stature",
                                                                              "shoulder-breadth",
                                                                              "eye-separation",
                                                                              "left-arm-length",
                                                                              "right-arm-length",
                                                                              "left-leg-length",
                                                                              "right-leg-length",
                                                                              "chest-girth",
                                                                              "waist-girth",
                                                                              "hip-girth",
                                                                              "silhouette-width",
                                                                              "silhouette-depth",
                                                                              "silhouette-height"}};
constexpr StaticArray<std::string_view, GIRTH_COUNT> GIRTH_NAMES{{"chest", "waist", "hip"}};
constexpr StaticArray<std::string_view, LIMB_GUIDE_COUNT> LIMB_NAMES{{"left-shoulder",
                                                                      "left-elbow",
                                                                      "left-wrist",
                                                                      "right-shoulder",
                                                                      "right-elbow",
                                                                      "right-wrist",
                                                                      "left-hip",
                                                                      "left-knee",
                                                                      "left-ankle",
                                                                      "right-hip",
                                                                      "right-knee",
                                                                      "right-ankle"}};

GenerationStatus
Reject(HumanBodyDocument document, HumanBodyIssue issue, GenerationStatus status, HumanBodyReport& outReport) noexcept
{
    outReport.Document = document;
    outReport.Issue = issue;
    return status;
}

GenerationStatus
RejectDocument(HumanBodyDocument document, GenerationStatus status, HumanBodyReport& outReport) noexcept
{
    const HumanBodyIssue issue =
        status == GenerationStatus::OutOfMemory ? HumanBodyIssue::None : HumanBodyIssue::InvalidDocument;
    return Reject(document, issue, status, outReport);
}

bool TryReadId(JsonValue value, std::string_view& outId) noexcept
{
    std::string_view text;
    if (value.String(text) == false || ValidId(text) == false)
    {
        return false;
    }
    outId = text;
    return true;
}

bool TryReadFinite(JsonValue value, float64& outValue) noexcept
{
    float64 number = 0;
    if (value.Number(number) == false || IsFinite(number) == false)
    {
        return false;
    }
    outValue = number;
    return true;
}

bool IsReadableText(JsonValue value) noexcept
{
    std::string_view text;
    return value.String(text) == true && text.find_first_not_of(" \t\r\n") != std::string_view::npos &&
           text.find('\0') == std::string_view::npos;
}

template <typename Record>
uint32 FindId(const Array<Record>& records, std::string_view id) noexcept
{
    for (usize i = 0; i < records.GetSize(); ++i)
    {
        if (records[i].Id.View() == id)
        {
            return static_cast<uint32>(i);
        }
    }
    return NO_INDEX;
}

// Read an order array and its keyed object: every ID valid, unique and present exactly once.
template <typename Record>
bool TryReadOrder(JsonValue order, JsonValue records, usize capacity, Array<Record>& outRecords) noexcept
{
    if (order.Count() > capacity || records.Object() == false || records.MemberCount() != order.Count() ||
        outRecords.TryResize(order.Count()) == false)
    {
        return false;
    }
    for (usize i = 0; i < order.Count(); ++i)
    {
        std::string_view id;
        if (TryReadId(order.At(i), id) == false || FindId(outRecords, id) != NO_INDEX ||
            records.Get(id).Valid() == false || outRecords[i].Id.Set(id) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadControls(JsonValue root, BodyModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("controls");
    if (root.Get("controlOrder").Count() == 0 ||
        TryReadOrder(root.Get("controlOrder"), records, MAX_HUMAN_CONTROLS, inoutModel.Controls) == false)
    {
        return false;
    }
    for (BodyControl& control : inoutModel.Controls)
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

bool TryReadResponse(JsonValue knots, const BodyControl& control, BodyShape& inoutTarget) noexcept
{
    if (knots.Count() < 2 || knots.Count() > MAX_HUMAN_RESPONSE_KNOTS)
    {
        return false;
    }
    bool hasNeutral = false;
    inoutTarget.KnotCount = knots.Count();
    for (usize i = 0; i < knots.Count(); ++i)
    {
        const JsonValue knot = knots.At(i);
        ResponseKnot& entry = inoutTarget.Knots[i];
        if (knot.Count() != RESPONSE_KNOT_FIELDS || TryReadFinite(knot.At(0), entry.Control) == false ||
            TryReadFinite(knot.At(1), entry.Weight) == false || Abs(entry.Weight) > 1 ||
            (i > 0 && entry.Control <= inoutTarget.Knots[i - 1].Control))
        {
            return false;
        }
        hasNeutral = hasNeutral == true || (entry.Control == 0 && entry.Weight == 0);
    }
    // Zero controls must reproduce the neutral mesh exactly, so the curve passes through (0, 0) at a knot.
    return hasNeutral == true && inoutTarget.Knots[0].Control == control.Minimum &&
           inoutTarget.Knots[inoutTarget.KnotCount - 1].Control == control.Maximum;
}

bool TryReadTargets(JsonValue root, BodyModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("targets");
    if (root.Get("targetOrder").Count() == 0 ||
        TryReadOrder(root.Get("targetOrder"), records, MAX_HUMAN_SHAPE_TARGETS, inoutModel.Targets) == false)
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

bool TryReadCorrectives(JsonValue root, BodyModel& inoutModel) noexcept
{
    const JsonValue records = root.Get("correctives");
    if (TryReadOrder(root.Get("correctiveOrder"), records, MAX_HUMAN_CORRECTIVES, inoutModel.Correctives) == false)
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

bool TryReadExclusions(JsonValue rules, BodyModel& inoutModel) noexcept
{
    if (rules.Array() == false || rules.Count() > MAX_HUMAN_EXCLUSIONS ||
        inoutModel.Exclusions.TryResize(rules.Count()) == false)
    {
        return false;
    }
    for (usize i = 0; i < rules.Count(); ++i)
    {
        const JsonValue rule = rules.At(i);
        const JsonValue controls = rule.Get("controls");
        BodyExclusion& exclusion = inoutModel.Exclusions[i];
        std::string_view first;
        std::string_view second;
        if (rule.Fields({"controls", "maximumSum"}) == false || controls.Count() != EXCLUSION_CONTROLS ||
            TryReadId(controls.At(0), first) == false || TryReadId(controls.At(1), second) == false ||
            TryReadFinite(rule.Get("maximumSum"), exclusion.MaximumSum) == false || exclusion.MaximumSum < 0)
        {
            return false;
        }
        exclusion.First = FindId(inoutModel.Controls, first);
        exclusion.Second = FindId(inoutModel.Controls, second);
        if (exclusion.First == NO_INDEX || exclusion.Second == NO_INDEX || exclusion.First == exclusion.Second)
        {
            return false;
        }
    }
    return true;
}

bool TryReadCalibration(JsonValue calibration, BodyModel& inoutModel) noexcept
{
    for (uint32& control : inoutModel.Calibration)
    {
        control = NO_INDEX;
    }
    if (calibration.Object() == false || calibration.MemberCount() > MEASUREMENT_COUNT)
    {
        return false;
    }
    for (usize i = 0; i < calibration.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue value;
        std::string_view control;
        if (calibration.MemberAt(i, name, value) == false || TryReadId(value, control) == false)
        {
            return false;
        }
        usize measurement = MEASUREMENT_COUNT;
        for (usize j = 0; j < MEASUREMENT_COUNT; ++j)
        {
            if (MEASUREMENT_NAMES[j] == name)
            {
                measurement = j;
            }
        }
        if (measurement == MEASUREMENT_COUNT || inoutModel.Calibration[measurement] != NO_INDEX)
        {
            return false;
        }
        inoutModel.Calibration[measurement] = FindId(inoutModel.Controls, control);
        if (inoutModel.Calibration[measurement] == NO_INDEX)
        {
            return false;
        }
    }
    return true;
}

bool TryReadGirths(JsonValue girths, BodyModel& inoutModel) noexcept
{
    if (girths.Fields({"chest", "waist", "hip"}) == false)
    {
        return false;
    }
    for (usize g = 0; g < GIRTH_COUNT; ++g)
    {
        const JsonValue loop = girths.Get(GIRTH_NAMES[g]);
        Array<uint32>& vertices = inoutModel.Girths[g];
        if (loop.Count() < MIN_GIRTH_VERTICES || loop.Count() > MAX_GIRTH_VERTICES ||
            vertices.TryResize(loop.Count()) == false)
        {
            return false;
        }
        for (usize i = 0; i < loop.Count(); ++i)
        {
            uint64 index = 0;
            if (loop.At(i).Integer(index) == false || index >= inoutModel.Points.GetSize())
            {
                return false;
            }
            vertices[i] = static_cast<uint32>(index);
            for (usize j = 0; j < i; ++j)
            {
                if (vertices[j] == vertices[i])
                {
                    return false;
                }
            }
        }
        if (IsConnectedLoop(inoutModel.Faces, {vertices.GetData(), vertices.GetSize()}) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadTolerances(JsonValue record, BodyTolerances& outTolerances) noexcept
{
    BodyTolerances tolerances;
    if (record.Fields({"maximumOffsetMetres",
                       "minimumAreaRatio",
                       "maximumAreaRatio",
                       "minimumNormalAlignment",
                       "maximumSeamStretch",
                       "maximumGuideDriftMetres",
                       "minimumBoneMetres",
                       "measurementMetres"}) == false ||
        TryReadFinite(record.Get("maximumOffsetMetres"), tolerances.MaximumOffset) == false ||
        TryReadFinite(record.Get("minimumAreaRatio"), tolerances.MinimumAreaRatio) == false ||
        TryReadFinite(record.Get("maximumAreaRatio"), tolerances.MaximumAreaRatio) == false ||
        TryReadFinite(record.Get("minimumNormalAlignment"), tolerances.MinimumNormalAlignment) == false ||
        TryReadFinite(record.Get("maximumSeamStretch"), tolerances.MaximumSeamStretch) == false ||
        TryReadFinite(record.Get("maximumGuideDriftMetres"), tolerances.MaximumGuideDrift) == false ||
        TryReadFinite(record.Get("minimumBoneMetres"), tolerances.MinimumBone) == false ||
        TryReadFinite(record.Get("measurementMetres"), tolerances.Measurement) == false)
    {
        return false;
    }
    if (tolerances.MaximumOffset <= 0 || tolerances.MaximumOffset > MAX_COORDINATE_METRES ||
        tolerances.MinimumAreaRatio <= 0 || tolerances.MinimumAreaRatio > 1 || tolerances.MaximumAreaRatio < 1 ||
        tolerances.MinimumNormalAlignment <= -1 || tolerances.MinimumNormalAlignment > 1 ||
        tolerances.MaximumSeamStretch <= 0 || tolerances.MaximumGuideDrift <= 0 || tolerances.MinimumBone < 0 ||
        tolerances.Measurement <= 0)
    {
        return false;
    }
    outTolerances = tolerances;
    return true;
}

bool TryReadOffsets(JsonValue record,
                    const FamilyModel& family,
                    float64 maximumOffset,
                    BodyShape& inoutShape,
                    BodyModel& inoutModel) noexcept
{
    const JsonValue vertices = record.Get("vertices");
    const JsonValue offsets = record.Get("offsets");
    const JsonValue guides = record.Get("guides");
    if (record.Fields({"vertices", "offsets", "guides"}) == false || vertices.Array() == false ||
        vertices.Count() != offsets.Count() || vertices.Count() > family.Points.GetSize() || guides.Object() == false)
    {
        return false;
    }
    const auto isBounded = [maximumOffset](Vector3d offset) noexcept { return Length(offset) <= maximumOffset; };
    inoutShape.VertexBegin = inoutModel.VertexOffsets.GetSize();
    JsonArrayReader indices(vertices);
    JsonArrayReader values(offsets);
    for (usize i = 0; i < vertices.Count(); ++i)
    {
        uint64 index = 0;
        ShapeOffset entry;
        if (indices.ReadNext().Integer(index) == false || index >= family.Points.GetSize() ||
            TryReadVector(values.ReadNext(), entry.Offset) == false || isBounded(entry.Offset) == false ||
            (i > 0 && index <= inoutModel.VertexOffsets[inoutModel.VertexOffsets.GetSize() - 1].Index))
        {
            return false;
        }
        entry.Index = static_cast<uint32>(index);
        if (inoutModel.VertexOffsets.TryAdd(entry) == false)
        {
            return false;
        }
    }
    inoutShape.VertexEnd = inoutModel.VertexOffsets.GetSize();
    inoutShape.GuideBegin = inoutModel.GuideOffsets.GetSize();
    for (usize i = 0; i < family.Guides.GetSize(); ++i)
    {
        const JsonValue value = guides.Get(family.Guides[i].Name);
        if (value.Valid() == false)
        {
            continue;
        }
        ShapeOffset entry;
        entry.Index = static_cast<uint32>(i);
        if (TryReadVector(value, entry.Offset) == false || isBounded(entry.Offset) == false ||
            inoutModel.GuideOffsets.TryAdd(entry) == false)
        {
            return false;
        }
    }
    inoutShape.GuideEnd = inoutModel.GuideOffsets.GetSize();
    return inoutShape.GuideEnd - inoutShape.GuideBegin == guides.MemberCount();
}

GenerationStatus TryReadDisplacements(Input targets,
                                      const FamilyModel& family,
                                      BodyModel& inoutModel,
                                      HumanBodyReport& outReport) noexcept
{
    JsonDocument document;
    const GenerationStatus status = ReadDocument(targets, MAX_HUMAN_TARGETS_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return RejectDocument(HumanBodyDocument::Targets, status, outReport);
    }
    const JsonValue root = document.Root();
    const JsonValue shapes = root.Get("shapes");
    uint64 schema = 0;
    if (root.Fields({"schema", "shapes"}) == false || root.Get("schema").Integer(schema) == false ||
        schema != BODY_VERSION || shapes.Object() == false ||
        shapes.MemberCount() != inoutModel.Targets.GetSize() + inoutModel.Correctives.GetSize())
    {
        return RejectDocument(HumanBodyDocument::Targets, GenerationStatus::InvalidInput, outReport);
    }
    for (Array<BodyShape>* list : {&inoutModel.Targets, &inoutModel.Correctives})
    {
        for (BodyShape& shape : *list)
        {
            const JsonValue record = shapes.Get(shape.Id.View());
            if (record.Valid() == false ||
                TryReadOffsets(record, family, inoutModel.Tolerances.MaximumOffset, shape, inoutModel) == false)
            {
                return RejectDocument(HumanBodyDocument::Targets, GenerationStatus::InvalidInput, outReport);
            }
        }
    }
    return GenerationStatus::Success;
}

bool TryCopyFamily(const FamilyModel& family, BodyModel& inoutModel) noexcept
{
    if (inoutModel.Points.TryAddRange({family.Points.GetData(), family.Points.GetSize()}) == false ||
        inoutModel.Faces.TryAddRange({family.Faces.GetData(), family.Faces.GetSize()}) == false ||
        inoutModel.Neck.TryAddRange({family.Neck.GetData(), family.Neck.GetSize()}) == false ||
        inoutModel.GuideParents.TryResize(family.Guides.GetSize()) == false ||
        inoutModel.Guides.TryResize(family.Guides.GetSize()) == false)
    {
        return false;
    }
    inoutModel.Landmarks = family.Landmarks;
    inoutModel.Topology = family.Triangles;
    inoutModel.Positions = family.Positions;
    for (usize i = 0; i < family.Guides.GetSize(); ++i)
    {
        inoutModel.GuideParents[i] = family.Guides[i].Parent;
        inoutModel.Guides[i] = family.Guides[i].Position;
    }
    return true;
}

bool TryFindLimbGuides(const FamilyModel& family, BodyModel& inoutModel) noexcept
{
    for (usize i = 0; i < LIMB_GUIDE_COUNT; ++i)
    {
        inoutModel.LimbGuides[i] = NO_INDEX;
        for (usize j = 0; j < family.Guides.GetSize(); ++j)
        {
            if (family.Guides[j].Name == LIMB_NAMES[i])
            {
                inoutModel.LimbGuides[i] = static_cast<uint32>(j);
            }
        }
        if (inoutModel.LimbGuides[i] == NO_INDEX)
        {
            return false;
        }
    }
    return true;
}

void WriteOffsets(const Array<ShapeOffset>& offsets, usize begin, usize end, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(end - begin));
    for (usize i = begin; i < end; ++i)
    {
        inoutWriter.WriteUInt32(offsets[i].Index);
        WriteVector(offsets[i].Offset, inoutWriter);
    }
}

// Begin precedes end, as in the half-open range it reads.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool TryReadOffsetRange(GenerationByteReader& inoutReader,
                        usize indexLimit,
                        Array<ShapeOffset>& inoutOffsets,
                        usize& outBegin,
                        usize& outEnd) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const uint32 count = inoutReader.ReadUInt32();
    if (count > indexLimit)
    {
        return false;
    }
    outBegin = inoutOffsets.GetSize();
    for (uint32 i = 0; i < count; ++i)
    {
        ShapeOffset entry;
        entry.Index = inoutReader.ReadUInt32();
        entry.Offset = ReadVector(inoutReader);
        if (entry.Index >= indexLimit || inoutOffsets.TryAdd(entry) == false)
        {
            return false;
        }
    }
    outEnd = inoutOffsets.GetSize();
    return inoutReader.HasFailed() == false;
}

// The count bound precedes the index bound, as encoded.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
bool TryReadIndices(GenerationByteReader& inoutReader,
                    usize countLimit,
                    usize indexLimit,
                    Array<uint32>& outIndices) noexcept
// NOLINTEND(bugprone-easily-swappable-parameters)
{
    const uint32 count = inoutReader.ReadUInt32();
    if (count > countLimit || outIndices.TryResize(count) == false)
    {
        return false;
    }
    for (uint32& index : outIndices)
    {
        index = inoutReader.ReadUInt32();
        if (index >= indexLimit)
        {
            return false;
        }
    }
    return inoutReader.HasFailed() == false;
}
} // namespace

std::string_view GetMeasurementName(usize measurement) noexcept
{
    return measurement < MEASUREMENT_COUNT ? MEASUREMENT_NAMES[measurement] : std::string_view{};
}

float64 GetMeasurement(const HumanBodyMeasurements& measurements, usize measurement) noexcept
{
    const StaticArray<float64, MEASUREMENT_COUNT> values{{measurements.Stature,
                                                          measurements.ShoulderBreadth,
                                                          measurements.EyeSeparation,
                                                          measurements.LeftArmLength,
                                                          measurements.RightArmLength,
                                                          measurements.LeftLegLength,
                                                          measurements.RightLegLength,
                                                          measurements.ChestGirth,
                                                          measurements.WaistGirth,
                                                          measurements.HipGirth,
                                                          measurements.SilhouetteWidth,
                                                          measurements.SilhouetteDepth,
                                                          measurements.SilhouetteHeight}};
    return measurement < MEASUREMENT_COUNT ? values[measurement] : 0;
}

void SetReportId(std::string_view id, ResourceId& outField) noexcept
{
    if (ValidId(id) == false || outField.Set(id) == false)
    {
        (void)outField.Set({});
    }
}

GenerationStatus TryReadBody(Input body,
                             Input targets,
                             const FamilyModel& family,
                             BodyModel& outModel,
                             HumanBodyReport& outReport) noexcept
{
    if (body.GetSize() > MAX_HUMAN_BODY_BYTES)
    {
        return Reject(HumanBodyDocument::Body, HumanBodyIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    if (targets.GetSize() > MAX_HUMAN_TARGETS_BYTES)
    {
        return Reject(HumanBodyDocument::Targets, HumanBodyIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    if (TryCopyFamily(family, outModel) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    {
        JsonDocument document;
        const GenerationStatus status = ReadDocument(body, MAX_HUMAN_BODY_BYTES, document);
        if (status != GenerationStatus::Success)
        {
            return RejectDocument(HumanBodyDocument::Body, status, outReport);
        }
        const JsonValue root = document.Root();
        uint64 schema = 0;
        uint64 familyRevision = 0;
        std::string_view bodyId;
        std::string_view familyId;
        GenerationDigest triangles;
        GenerationDigest targetsDigest;
        if (root.Fields({"schema",
                         "body",
                         "revision",
                         "family",
                         "familyRevision",
                         "trianglesSha256",
                         "targetsSha256",
                         "attribution",
                         "license",
                         "controlOrder",
                         "controls",
                         "targetOrder",
                         "targets",
                         "correctiveOrder",
                         "correctives",
                         "exclusions",
                         "calibration",
                         "girths",
                         "tolerances"}) == false ||
            root.Get("schema").Integer(schema) == false || schema != BODY_VERSION ||
            TryReadId(root.Get("body"), bodyId) == false || outModel.Body.Set(bodyId) == false ||
            root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
            TryReadId(root.Get("family"), familyId) == false ||
            root.Get("familyRevision").Integer(familyRevision) == false || familyRevision == 0 ||
            TryReadDigest(root.Get("trianglesSha256"), triangles) == false ||
            TryReadDigest(root.Get("targetsSha256"), targetsDigest) == false ||
            IsReadableText(root.Get("attribution")) == false || IsReadableText(root.Get("license")) == false ||
            TryReadControls(root, outModel) == false || TryReadTargets(root, outModel) == false ||
            TryReadCorrectives(root, outModel) == false ||
            TryReadExclusions(root.Get("exclusions"), outModel) == false ||
            TryReadCalibration(root.Get("calibration"), outModel) == false ||
            TryReadGirths(root.Get("girths"), outModel) == false ||
            TryReadTolerances(root.Get("tolerances"), outModel.Tolerances) == false ||
            TryFindLimbGuides(family, outModel) == false)
        {
            return RejectDocument(HumanBodyDocument::Body, GenerationStatus::InvalidInput, outReport);
        }
        if (familyId != family.Family || familyRevision != family.Revision || triangles != family.Triangles)
        {
            return Reject(HumanBodyDocument::Body,
                          HumanBodyIssue::StaleTargets,
                          GenerationStatus::ConstraintFailed,
                          outReport);
        }
        if (targetsDigest != ComputeGenerationDigest(targets))
        {
            return Reject(HumanBodyDocument::Targets,
                          HumanBodyIssue::StaleTargets,
                          GenerationStatus::ConstraintFailed,
                          outReport);
        }
    }
    return TryReadDisplacements(targets, family, outModel, outReport);
}

GenerationStatus
TryReadRecipe(Input recipe, const BodyModel& model, BodyRecipe& outRecipe, HumanBodyReport& outReport) noexcept
{
    if (recipe.GetSize() > MAX_HUMAN_RECIPE_BYTES)
    {
        return Reject(HumanBodyDocument::Recipe, HumanBodyIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    JsonDocument document;
    const GenerationStatus status = ReadDocument(recipe, MAX_HUMAN_RECIPE_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return RejectDocument(HumanBodyDocument::Recipe, status, outReport);
    }
    const JsonValue root = document.Root();
    const JsonValue controls = root.Get("controls");
    const JsonValue measurements = root.Get("measurements");
    uint64 schema = 0;
    if (root.Fields({"schema", "controls", "measurements"}) == false || root.Get("schema").Integer(schema) == false ||
        schema != RECIPE_VERSION || controls.Object() == false || measurements.Object() == false ||
        controls.MemberCount() > model.Controls.GetSize() || measurements.MemberCount() > MEASUREMENT_COUNT)
    {
        return RejectDocument(HumanBodyDocument::Recipe, GenerationStatus::InvalidInput, outReport);
    }
    BodyRecipe parsed;
    for (usize i = 0; i < controls.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue value;
        if (controls.MemberAt(i, name, value) == false)
        {
            return RejectDocument(HumanBodyDocument::Recipe, GenerationStatus::InvalidInput, outReport);
        }
        const uint32 control = FindId(model.Controls, name);
        if (control == NO_INDEX)
        {
            SetReportId(name, outReport.FirstControl);
            return Reject(HumanBodyDocument::Recipe,
                          HumanBodyIssue::UnknownControl,
                          GenerationStatus::InvalidInput,
                          outReport);
        }
        if (parsed.IsExplicit[control] == true || TryReadFinite(value, parsed.Values[control]) == false)
        {
            return RejectDocument(HumanBodyDocument::Recipe, GenerationStatus::InvalidInput, outReport);
        }
        parsed.IsExplicit[control] = true;
    }
    // Requests resolve in measurement order, independent of the recipe's member order.
    for (usize m = 0; m < MEASUREMENT_COUNT; ++m)
    {
        const JsonValue value = measurements.Get(MEASUREMENT_NAMES[m]);
        if (value.Valid() == false)
        {
            continue;
        }
        MeasurementRequest& request = parsed.Requests[parsed.RequestCount];
        request.Measurement = static_cast<uint32>(m);
        if (TryReadFinite(value, request.Value) == false || request.Value <= 0)
        {
            return RejectDocument(HumanBodyDocument::Recipe, GenerationStatus::InvalidInput, outReport);
        }
        if (model.Calibration[m] == NO_INDEX)
        {
            SetReportId(MEASUREMENT_NAMES[m], outReport.Measurement);
            return Reject(HumanBodyDocument::Recipe,
                          HumanBodyIssue::UnknownMeasurement,
                          GenerationStatus::InvalidInput,
                          outReport);
        }
        ++parsed.RequestCount;
    }
    if (parsed.RequestCount != measurements.MemberCount())
    {
        // A member outside the measurement names; a repeated known name leaves Measurement empty.
        for (usize i = 0; i < measurements.MemberCount(); ++i)
        {
            std::string_view name;
            JsonValue value;
            bool isKnown = false;
            if (measurements.MemberAt(i, name, value) == true)
            {
                for (std::string_view known : MEASUREMENT_NAMES)
                {
                    isKnown = isKnown == true || known == name;
                }
            }
            if (isKnown == false)
            {
                SetReportId(name, outReport.Measurement);
                break;
            }
        }
        return Reject(HumanBodyDocument::Recipe,
                      HumanBodyIssue::UnknownMeasurement,
                      GenerationStatus::InvalidInput,
                      outReport);
    }
    outRecipe = parsed;
    return GenerationStatus::Success;
}

void WriteBodyParameters(const BodyModel& model, const ControlValues& values, GenerationByteWriter& outWriter) noexcept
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
    for (const FamilyLandmark& landmark : model.Landmarks)
    {
        outWriter.WriteUInt32(landmark.Face);
        WriteVector(landmark.Weights, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Neck.GetSize()));
    for (uint32 vertex : model.Neck)
    {
        outWriter.WriteUInt32(vertex);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Guides.GetSize()));
    for (usize i = 0; i < model.Guides.GetSize(); ++i)
    {
        outWriter.WriteUInt32(model.GuideParents[i]);
        WriteVector(model.Guides[i], outWriter);
    }
    for (uint32 guide : model.LimbGuides)
    {
        outWriter.WriteUInt32(guide);
    }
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
        WriteOffsets(model.GuideOffsets, target.GuideBegin, target.GuideEnd, outWriter);
    }
    outWriter.WriteUInt32(static_cast<uint32>(model.Correctives.GetSize()));
    for (const BodyShape& corrective : model.Correctives)
    {
        outWriter.WriteUInt32(corrective.FirstTarget);
        outWriter.WriteUInt32(corrective.SecondTarget);
        WriteOffsets(model.VertexOffsets, corrective.VertexBegin, corrective.VertexEnd, outWriter);
        WriteOffsets(model.GuideOffsets, corrective.GuideBegin, corrective.GuideEnd, outWriter);
    }
    for (const Array<uint32>& girth : model.Girths)
    {
        outWriter.WriteUInt32(static_cast<uint32>(girth.GetSize()));
        for (uint32 vertex : girth)
        {
            outWriter.WriteUInt32(vertex);
        }
    }
    const BodyTolerances& tolerances = model.Tolerances;
    for (float64 value : {tolerances.MinimumAreaRatio,
                          tolerances.MaximumAreaRatio,
                          tolerances.MinimumNormalAlignment,
                          tolerances.MaximumSeamStretch,
                          tolerances.MaximumGuideDrift,
                          tolerances.MinimumBone})
    {
        WriteFloat(value, outWriter);
    }
}

bool TryDecodeBodyParameters(Input parameters, BodyModel& outModel, ControlValues& outValues) noexcept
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
    for (FamilyLandmark& landmark : outModel.Landmarks)
    {
        landmark.Face = reader.ReadUInt32();
        landmark.Weights = ReadVector(reader);
        if (landmark.Face >= faceCount)
        {
            return false;
        }
    }
    if (TryReadIndices(reader, MAX_NECK_VERTICES, vertexCount, outModel.Neck) == false)
    {
        return false;
    }
    const uint32 guideCount = reader.ReadUInt32();
    if (guideCount == 0 || guideCount > MAX_HUMAN_GUIDES || outModel.Guides.TryResize(guideCount) == false ||
        outModel.GuideParents.TryResize(guideCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < guideCount; ++i)
    {
        outModel.GuideParents[i] = reader.ReadUInt32();
        outModel.Guides[i] = ReadVector(reader);
        if ((i == 0) != (outModel.GuideParents[i] == NO_PARENT) || (i > 0 && outModel.GuideParents[i] >= i))
        {
            return false;
        }
    }
    for (uint32& guide : outModel.LimbGuides)
    {
        guide = reader.ReadUInt32();
        if (guide >= guideCount)
        {
            return false;
        }
    }
    const uint32 controlCount = reader.ReadUInt32();
    if (controlCount == 0 || controlCount > MAX_HUMAN_CONTROLS || outModel.Controls.TryResize(controlCount) == false)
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
    if (targetCount == 0 || targetCount > MAX_HUMAN_SHAPE_TARGETS || outModel.Targets.TryResize(targetCount) == false)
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
        if (TryReadOffsetRange(reader, vertexCount, outModel.VertexOffsets, target.VertexBegin, target.VertexEnd) ==
                false ||
            TryReadOffsetRange(reader, guideCount, outModel.GuideOffsets, target.GuideBegin, target.GuideEnd) == false)
        {
            return false;
        }
    }
    const uint32 correctiveCount = reader.ReadUInt32();
    if (correctiveCount > MAX_HUMAN_CORRECTIVES || outModel.Correctives.TryResize(correctiveCount) == false)
    {
        return false;
    }
    for (BodyShape& corrective : outModel.Correctives)
    {
        corrective.FirstTarget = reader.ReadUInt32();
        corrective.SecondTarget = reader.ReadUInt32();
        if (corrective.FirstTarget >= targetCount || corrective.SecondTarget >= targetCount ||
            TryReadOffsetRange(reader,
                               vertexCount,
                               outModel.VertexOffsets,
                               corrective.VertexBegin,
                               corrective.VertexEnd) == false ||
            TryReadOffsetRange(reader, guideCount, outModel.GuideOffsets, corrective.GuideBegin, corrective.GuideEnd) ==
                false)
        {
            return false;
        }
    }
    for (Array<uint32>& girth : outModel.Girths)
    {
        if (TryReadIndices(reader, MAX_GIRTH_VERTICES, vertexCount, girth) == false || girth.GetSize() < CORNERS)
        {
            return false;
        }
    }
    BodyTolerances& tolerances = outModel.Tolerances;
    tolerances.MinimumAreaRatio = ReadFloat(reader);
    tolerances.MaximumAreaRatio = ReadFloat(reader);
    tolerances.MinimumNormalAlignment = ReadFloat(reader);
    tolerances.MaximumSeamStretch = ReadFloat(reader);
    tolerances.MaximumGuideDrift = ReadFloat(reader);
    tolerances.MinimumBone = ReadFloat(reader);
    return reader.IsAtEnd() == true;
}
} // namespace ludus::content::procedural::human
