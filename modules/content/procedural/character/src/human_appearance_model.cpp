// Parsing and canonical encoding of the H3 surface manifest, its layout, texture maps and appearance recipes.
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

#include "internal/human_appearance_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using foundation::parsing::JsonArrayReader;

constexpr uint64 SURFACE_VERSION = 1;
constexpr uint64 APPEARANCE_VERSION = 1;
/// Fields before the anchors of a layout vertex: U, V and the offset.
constexpr usize VERTEX_PREFIX = 5;
constexpr usize OFFSET_X = 2;
constexpr usize OFFSET_Y = 3;
constexpr usize OFFSET_Z = 4;
/// Largest offset of a render vertex from its anchors, in metres.
constexpr float64 MAX_VERTEX_OFFSET = 0.05;
/// Skin scattering distances above 0.1 m are outside the Skin material model's range.
constexpr float64 MAX_SCATTERING_METRES = 0.1;
constexpr float64 MAX_CORNEA_INDEX = 2;
constexpr float64 MAX_SEAM_DEGREES = 180;
constexpr std::string_view SRGB_ENCODING = "srgb";
constexpr std::string_view LINEAR_ENCODING = "linear";
constexpr StaticArray<std::string_view, SURFACE_PART_COUNT> SURFACE_PART_NAMES{{"skin", "teeth", "gums"}};
constexpr uint32 DECIMAL = 10;

GenerationStatus Reject(HumanAppearanceDocument document,
                        HumanAppearanceIssue issue,
                        GenerationStatus status,
                        HumanAppearanceReport& outReport) noexcept
{
    outReport.Document = document;
    outReport.Issue = issue;
    return status;
}

GenerationStatus
RejectDocument(HumanAppearanceDocument document, GenerationStatus status, HumanAppearanceReport& outReport) noexcept
{
    const HumanAppearanceIssue issue =
        status == GenerationStatus::OutOfMemory ? HumanAppearanceIssue::None : HumanAppearanceIssue::InvalidDocument;
    return Reject(document, issue, status, outReport);
}

GenerationStatus Load(Input input,
                      usize limit,
                      HumanAppearanceDocument document,
                      JsonDocument& outJson,
                      HumanAppearanceReport& outReport) noexcept
{
    if (input.GetSize() > limit)
    {
        return Reject(document, HumanAppearanceIssue::None, GenerationStatus::CapacityExceeded, outReport);
    }
    const GenerationStatus status = ReadDocument(input, limit, outJson);
    return status == GenerationStatus::Success ? status : RejectDocument(document, status, outReport);
}

bool IsUnitRange(Vector3d value) noexcept
{
    return value.X >= 0 && value.Y >= 0 && value.Z >= 0 && value.X <= 1 && value.Y <= 1 && value.Z <= 1;
}

bool TryReadMapReference(JsonValue value, const Array<SurfaceMap>& maps, uint32& outMap) noexcept
{
    std::string_view name;
    if (TryReadId(value, name) == false)
    {
        return false;
    }
    outMap = FindId(maps, name);
    return outMap != NO_INDEX;
}

bool TryReadTones(JsonValue root, Array<SurfaceTone>& outTones) noexcept
{
    const JsonValue tones = root.Get("tones");
    if (TryReadOrder(root.Get("toneOrder"), tones, MAX_HUMAN_TONES, outTones) == false || outTones.IsEmpty() == true)
    {
        return false;
    }
    for (SurfaceTone& tone : outTones)
    {
        const JsonValue value = tones.Get(tone.Id.View());
        Vector3d& distance = tone.ScatteringDistance;
        if (value.Fields({"baseColor", "scatteringDistanceMetres"}) == false ||
            TryReadColor(value.Get("baseColor"), tone.BaseColor) == false ||
            TryReadVector(value.Get("scatteringDistanceMetres"), distance) == false || distance.X < 0 ||
            distance.Y < 0 || distance.Z < 0 || distance.X > MAX_SCATTERING_METRES ||
            distance.Y > MAX_SCATTERING_METRES || distance.Z > MAX_SCATTERING_METRES)
        {
            return false;
        }
    }
    return true;
}

bool TryReadDetails(JsonValue root, const Array<SurfaceMap>& maps, Array<SurfaceDetail>& outDetails) noexcept
{
    const JsonValue details = root.Get("details");
    if (TryReadOrder(root.Get("detailOrder"), details, MAX_HUMAN_DETAILS, outDetails) == false)
    {
        return false;
    }
    for (SurfaceDetail& detail : outDetails)
    {
        const JsonValue value = details.Get(detail.Id.View());
        if (value.Fields({"map", "tint", "maximum"}) == false ||
            TryReadMapReference(value.Get("map"), maps, detail.Map) == false ||
            TryReadColor(value.Get("tint"), detail.Tint) == false ||
            TryReadInRange(value.Get("maximum"), 0, 1, detail.Maximum) == false || detail.Maximum == 0)
        {
            return false;
        }
    }
    return true;
}

bool TryReadIrises(JsonValue root, const Array<SurfaceMap>& maps, Array<SurfaceIris>& outIrises) noexcept
{
    const JsonValue irises = root.Get("irises");
    if (TryReadOrder(root.Get("irisOrder"), irises, MAX_HUMAN_IRISES, outIrises) == false ||
        outIrises.IsEmpty() == true)
    {
        return false;
    }
    for (SurfaceIris& iris : outIrises)
    {
        const JsonValue value = irises.Get(iris.Id.View());
        if (value.Fields({"map"}) == false || TryReadMapReference(value.Get("map"), maps, iris.Map) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadMouthColors(JsonValue order, JsonValue colors, Array<SurfaceMouthColor>& outColors) noexcept
{
    if (TryReadOrder(order, colors, MAX_HUMAN_MOUTH_COLORS, outColors) == false || outColors.IsEmpty() == true)
    {
        return false;
    }
    for (SurfaceMouthColor& color : outColors)
    {
        const JsonValue value = colors.Get(color.Id.View());
        if (value.Fields({"baseColor", "roughness"}) == false ||
            TryReadColor(value.Get("baseColor"), color.BaseColor) == false ||
            TryReadInRange(value.Get("roughness"), 0, 1, color.Roughness) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryReadEye(JsonValue value, SurfaceModel& outModel) noexcept
{
    HumanEyeOptics& eye = outModel.Eye;
    return value.Fields(
               {"uvRevision", "roughness", "corneaIndex", "irisRadius", "limbusRadius", "irisDepth", "wetness"}) ==
               true &&
           TryReadResourceId(value.Get("uvRevision"), outModel.EyeUvRevision) == true &&
           TryReadInRange(value.Get("roughness"), 0, 1, outModel.EyeRoughness) == true &&
           TryReadInRange(value.Get("corneaIndex"), 1, MAX_CORNEA_INDEX, eye.CorneaIndex) == true &&
           TryReadInRange(value.Get("irisRadius"), 0, 1, eye.IrisRadius) == true &&
           TryReadInRange(value.Get("limbusRadius"), 0, 1, eye.LimbusRadius) == true &&
           TryReadInRange(value.Get("irisDepth"), 0, 1, eye.IrisDepth) == true &&
           TryReadInRange(value.Get("wetness"), 0, 1, eye.Wetness) == true && eye.IrisRadius > 0 &&
           eye.LimbusRadius >= eye.IrisRadius;
}

bool TryReadTolerances(JsonValue value, SurfaceTolerances& outTolerances) noexcept
{
    return value.Fields({"minimumMetresPerUv",
                         "maximumMetresPerUv",
                         "maximumColorSeam",
                         "maximumRoughnessSeam",
                         "maximumNormalSeamDegrees",
                         "minimumNormalAlignment"}) == true &&
           TryReadInRange(value.Get("minimumMetresPerUv"),
                          0,
                          MAX_COORDINATE_METRES,
                          outTolerances.MinimumMetresPerUv) == true &&
           TryReadInRange(value.Get("maximumMetresPerUv"),
                          outTolerances.MinimumMetresPerUv,
                          MAX_COORDINATE_METRES,
                          outTolerances.MaximumMetresPerUv) == true &&
           TryReadInRange(value.Get("maximumColorSeam"), 0, 1, outTolerances.ColorSeam) == true &&
           TryReadInRange(value.Get("maximumRoughnessSeam"), 0, 1, outTolerances.RoughnessSeam) == true &&
           TryReadInRange(value.Get("maximumNormalSeamDegrees"),
                          0,
                          MAX_SEAM_DEGREES,
                          outTolerances.NormalSeamDegrees) == true &&
           TryReadInRange(value.Get("minimumNormalAlignment"), -1, 1, outTolerances.MinimumNormalAlignment) == true;
}

bool IsAffine(const SurfaceVertex& vertex) noexcept
{
    float64 sum = 0;
    for (uint32 i = 0; i < vertex.AnchorCount; ++i)
    {
        sum += vertex.Weights[i];
    }
    return Abs(sum - 1) <= HUMAN_WEIGHT_TOLERANCE;
}

bool IsUnitUv(TextureCoordinate uv) noexcept
{
    return uv.U >= 0 && uv.U <= 1 && uv.V >= 0 && uv.V <= 1;
}

bool TryReadVertex(JsonValue record, usize anchorLimit, SurfaceVertex& outVertex) noexcept
{
    const usize count = record.Count();
    if (count < VERTEX_PREFIX + 2 || count > VERTEX_PREFIX + (MAX_SURFACE_ANCHORS * 2) ||
        ((count - VERTEX_PREFIX) % 2) != 0 || TryReadFinite(record.At(0), outVertex.Uv.U) == false ||
        TryReadFinite(record.At(1), outVertex.Uv.V) == false || IsUnitUv(outVertex.Uv) == false)
    {
        return false;
    }
    Vector3d& offset = outVertex.Offset;
    if (TryReadInRange(record.At(OFFSET_X), -MAX_VERTEX_OFFSET, MAX_VERTEX_OFFSET, offset.X) == false ||
        TryReadInRange(record.At(OFFSET_Y), -MAX_VERTEX_OFFSET, MAX_VERTEX_OFFSET, offset.Y) == false ||
        TryReadInRange(record.At(OFFSET_Z), -MAX_VERTEX_OFFSET, MAX_VERTEX_OFFSET, offset.Z) == false)
    {
        return false;
    }
    outVertex.AnchorCount = static_cast<uint32>((count - VERTEX_PREFIX) / 2);
    for (uint32 i = 0; i < outVertex.AnchorCount; ++i)
    {
        uint64 anchor = 0;
        const usize field = VERTEX_PREFIX + (usize{i} * 2);
        if (record.At(field).Integer(anchor) == false || anchor >= anchorLimit ||
            TryReadInRange(record.At(field + 1), -1, 2, outVertex.Weights[i]) == false)
        {
            return false;
        }
        outVertex.Anchors[i] = static_cast<uint32>(anchor);
    }
    return IsAffine(outVertex);
}

bool AreCornersValid(const Triangle& triangle, usize vertexCount) noexcept
{
    return triangle[0] < vertexCount && triangle[1] < vertexCount && triangle[2] < vertexCount &&
           triangle[0] != triangle[1] && triangle[1] != triangle[2] && triangle[0] != triangle[2];
}

bool TryReadPart(JsonValue value, usize anchorLimit, SurfacePart& outPart) noexcept
{
    const JsonValue vertices = value.Get("vertices");
    const JsonValue triangles = value.Get("triangles");
    if (value.Fields({"vertices", "triangles"}) == false || vertices.Count() < CORNERS || triangles.Count() == 0 ||
        vertices.Count() > MAX_HUMAN_SURFACE_VERTICES || triangles.Count() > MAX_HUMAN_SURFACE_TRIANGLES ||
        outPart.Vertices.TryResize(vertices.Count()) == false ||
        outPart.Triangles.TryResize(triangles.Count()) == false)
    {
        return false;
    }
    JsonArrayReader records(vertices);
    for (SurfaceVertex& vertex : outPart.Vertices)
    {
        if (TryReadVertex(records.ReadNext(), anchorLimit, vertex) == false)
        {
            return false;
        }
    }
    JsonArrayReader faces(triangles);
    for (Triangle& triangle : outPart.Triangles)
    {
        const JsonValue face = faces.ReadNext();
        if (face.Count() != CORNERS)
        {
            return false;
        }
        for (usize corner = 0; corner < CORNERS; ++corner)
        {
            uint64 index = 0;
            if (face.At(corner).Integer(index) == false || index >= vertices.Count())
            {
                return false;
            }
            triangle[corner] = static_cast<uint32>(index);
        }
        if (AreCornersValid(triangle, vertices.Count()) == false)
        {
            return false;
        }
    }
    return true;
}

GenerationDigest DigestUvs(const SurfacePart& part) noexcept
{
    GenerationByteWriter writer;
    for (const SurfaceVertex& vertex : part.Vertices)
    {
        WriteFloat(vertex.Uv.U, writer);
        WriteFloat(vertex.Uv.V, writer);
    }
    return writer.HasFailed() == true ? GenerationDigest{} : writer.ComputeDigest();
}

GenerationStatus RejectChoice(std::string_view choice,
                              HumanSlot slot,
                              std::string_view repair,
                              HumanAppearanceReport& outReport) noexcept
{
    outReport.Slot = slot;
    SetReportId(choice, outReport.Choice);
    SetReportId(repair, outReport.RepairChoice);
    outReport.HasRepair = true;
    return Reject(HumanAppearanceDocument::Recipe,
                  HumanAppearanceIssue::UnknownChoice,
                  GenerationStatus::InvalidInput,
                  outReport);
}

template <typename Record>
GenerationStatus TryReadChoice(JsonValue value,
                               const Array<Record>& palette,
                               HumanSlot slot,
                               uint32& outChoice,
                               HumanAppearanceReport& outReport) noexcept
{
    std::string_view name;
    if (value.String(name) == false)
    {
        return RejectDocument(HumanAppearanceDocument::Recipe, GenerationStatus::InvalidInput, outReport);
    }
    outChoice = FindId(palette, name);
    if (outChoice == NO_INDEX)
    {
        // SetReportId keeps text that is not a valid ID out of the report.
        return RejectChoice(name, slot, palette[0].Id.View(), outReport);
    }
    return GenerationStatus::Success;
}

GenerationStatus TryReadStrengths(JsonValue details,
                                  const SurfaceModel& surface,
                                  AppearanceChoices& outChoices,
                                  HumanAppearanceReport& outReport) noexcept
{
    for (usize i = 0; i < details.MemberCount(); ++i)
    {
        std::string_view name;
        JsonValue value;
        float64 strength = 0;
        if (details.MemberAt(i, name, value) == false || TryReadFinite(value, strength) == false)
        {
            return RejectDocument(HumanAppearanceDocument::Recipe, GenerationStatus::InvalidInput, outReport);
        }
        const uint32 detail = FindId(surface.Details, name);
        if (detail == NO_INDEX)
        {
            return RejectChoice(name, HumanSlot::Skin, {}, outReport);
        }
        const float64 maximum = surface.Details[detail].Maximum;
        if (strength < 0 || strength > maximum)
        {
            SetReportId(name, outReport.Choice);
            SetReportId(name, outReport.RepairChoice);
            outReport.Value = strength;
            outReport.Limit = strength < 0 ? 0 : maximum;
            outReport.RepairValue = outReport.Limit;
            outReport.HasRepair = true;
            return Reject(HumanAppearanceDocument::Recipe,
                          HumanAppearanceIssue::StrengthOutOfRange,
                          GenerationStatus::InvalidInput,
                          outReport);
        }
        outChoices.Strengths[detail] = strength;
    }
    return GenerationStatus::Success;
}

bool TrySkipText(Input file, std::string_view text, usize& inoutOffset) noexcept
{
    if (file.GetSize() - inoutOffset < text.size())
    {
        return false;
    }
    for (char character : text)
    {
        if (file[inoutOffset] != static_cast<uint8>(character))
        {
            return false;
        }
        ++inoutOffset;
    }
    return true;
}

bool TrySkipNumber(Input file, uint32 expected, usize& inoutOffset) noexcept
{
    uint32 value = 0;
    bool hasDigit = false;
    while (inoutOffset < file.GetSize() && file[inoutOffset] >= '0' && file[inoutOffset] <= '9' &&
           value <= MAX_HUMAN_MAP_SIZE)
    {
        value = (value * DECIMAL) + (file[inoutOffset] - uint32{'0'});
        hasDigit = true;
        ++inoutOffset;
    }
    return hasDigit == true && value == expected;
}
} // namespace

bool TryReadResourceId(JsonValue value, ResourceId& outId) noexcept
{
    std::string_view text;
    return TryReadId(value, text) == true && outId.Set(text) == true;
}

bool TryReadInRange(JsonValue value, float64 minimum, float64 maximum, float64& outValue) noexcept
{
    return TryReadFinite(value, outValue) == true && outValue >= minimum && outValue <= maximum;
}

bool TryReadColor(JsonValue value, Vector3d& outColor) noexcept
{
    return TryReadVector(value, outColor) == true && IsUnitRange(outColor) == true;
}

bool TryReadMessage(JsonValue value, MessageText& outText) noexcept
{
    std::string_view text;
    return IsReadableText(value) == true && value.String(text) == true && outText.Set(text) == true;
}

bool IsPortableFile(std::string_view file) noexcept
{
    if (file.empty() == true || file.front() == '/' || file.find("..") != std::string_view::npos)
    {
        return false;
    }
    for (char character : file)
    {
        const bool isLetter = (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z');
        const bool isDigit = character >= '0' && character <= '9';
        if (isLetter == false && isDigit == false && character != '.' && character != '-' && character != '_' &&
            character != '/')
        {
            return false;
        }
    }
    return true;
}

bool TryReadMaps(JsonValue maps, Array<SurfaceMap>& outMaps) noexcept
{
    if (maps.Object() == false || maps.MemberCount() == 0 || maps.MemberCount() > MAX_HUMAN_MAPS ||
        outMaps.TryResize(maps.MemberCount()) == false)
    {
        return false;
    }
    for (usize i = 0; i < maps.MemberCount(); ++i)
    {
        SurfaceMap& map = outMaps[i];
        std::string_view name;
        std::string_view file;
        std::string_view encoding;
        JsonValue value;
        uint64 size = 0;
        uint64 channels = 0;
        if (maps.MemberAt(i, name, value) == false || ValidId(name) == false || map.Id.Set(name) == false ||
            value.Fields({"file", "uvRevision", "encoding", "size", "channels", "sha256"}) == false ||
            value.Get("file").String(file) == false || IsPortableFile(file) == false || map.File.Set(file) == false ||
            TryReadResourceId(value.Get("uvRevision"), map.UvRevision) == false ||
            value.Get("encoding").String(encoding) == false ||
            (encoding != SRGB_ENCODING && encoding != LINEAR_ENCODING) || value.Get("size").Integer(size) == false ||
            size == 0 || size > MAX_HUMAN_MAP_SIZE || value.Get("channels").Integer(channels) == false ||
            (channels != 1 && channels != COLOR_CHANNELS) || TryReadDigest(value.Get("sha256"), map.Content) == false)
        {
            return false;
        }
        map.IsSrgb = encoding == SRGB_ENCODING;
        map.Size = static_cast<uint32>(size);
        map.Channels = static_cast<uint32>(channels);
    }
    return true;
}

GenerationStatus ReadShapedFace(const HumanFaceInputs& inputs,
                                const HumanFace& face,
                                FaceInputs& outFace,
                                FaceSurface& outShaped,
                                HumanAppearanceReport& outReport) noexcept
{
    GenerationStatus status = TryReadFaceInputs(inputs, outFace, outReport.Face);
    if (status == GenerationStatus::Success)
    {
        if (TryEvaluateFace(outFace.Model, outFace.Identity, outShaped) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (DigestPositions(outShaped.Points) == face.Positions)
        {
            return GenerationStatus::Success;
        }
        outReport.Face.Document = HumanFaceDocument::Recipe;
        outReport.Face.Issue = HumanFaceIssue::IdentityMismatch;
        status = GenerationStatus::ConstraintFailed;
    }
    if (status != GenerationStatus::OutOfMemory)
    {
        outReport.Issue = HumanAppearanceIssue::InvalidFace;
        outReport.Document = HumanAppearanceDocument::Face;
    }
    return status;
}

GenerationStatus
TryReadSurfaceManifest(Input surface, SurfaceModel& outModel, HumanAppearanceReport& outReport) noexcept
{
    JsonDocument document;
    const GenerationStatus status =
        Load(surface, MAX_HUMAN_SURFACE_BYTES, HumanAppearanceDocument::Surface, document, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    const JsonValue skin = root.Get("skin");
    uint64 schema = 0;
    if (root.Fields({"schema",    "surface",      "revision",        "family",     "familyRevision",
                     "face",      "faceRevision", "trianglesSha256", "meshSha256", "uvRevision",
                     "uvSha256",  "attribution",  "license",         "maps",       "skin",
                     "toneOrder", "tones",        "detailOrder",     "details",    "eye",
                     "irisOrder", "irises",       "teethOrder",      "teeth",      "gumOrder",
                     "gums",      "tolerances"}) == false ||
        root.Get("schema").Integer(schema) == false || schema != SURFACE_VERSION ||
        TryReadResourceId(root.Get("surface"), outModel.Surface) == false ||
        root.Get("revision").Integer(outModel.Revision) == false || outModel.Revision == 0 ||
        TryReadResourceId(root.Get("family"), outModel.Family) == false ||
        root.Get("familyRevision").Integer(outModel.FamilyRevision) == false ||
        TryReadResourceId(root.Get("face"), outModel.Face) == false ||
        root.Get("faceRevision").Integer(outModel.FaceRevision) == false ||
        TryReadDigest(root.Get("trianglesSha256"), outModel.Topology) == false ||
        TryReadDigest(root.Get("meshSha256"), outModel.Layout) == false ||
        TryReadResourceId(root.Get("uvRevision"), outModel.UvRevision) == false ||
        TryReadDigest(root.Get("uvSha256"), outModel.UvContent) == false ||
        TryReadMessage(root.Get("attribution"), outModel.Attribution) == false ||
        TryReadMessage(root.Get("license"), outModel.License) == false ||
        TryReadMaps(root.Get("maps"), outModel.Maps) == false || skin.Fields({"roughnessMap", "normalMap"}) == false ||
        TryReadMapReference(skin.Get("roughnessMap"), outModel.Maps, outModel.RoughnessMap) == false ||
        TryReadMapReference(skin.Get("normalMap"), outModel.Maps, outModel.NormalMap) == false ||
        TryReadTones(root, outModel.Tones) == false || TryReadDetails(root, outModel.Maps, outModel.Details) == false ||
        TryReadIrises(root, outModel.Maps, outModel.Irises) == false ||
        TryReadMouthColors(root.Get("teethOrder"), root.Get("teeth"), outModel.Teeth) == false ||
        TryReadMouthColors(root.Get("gumOrder"), root.Get("gums"), outModel.Gums) == false ||
        TryReadEye(root.Get("eye"), outModel) == false ||
        TryReadTolerances(root.Get("tolerances"), outModel.Tolerances) == false)
    {
        return RejectDocument(HumanAppearanceDocument::Surface, GenerationStatus::InvalidInput, outReport);
    }
    return GenerationStatus::Success;
}

GenerationStatus TryReadSurface(Input surface,
                                const FaceInputs& face,
                                Input layout,
                                SurfaceModel& outModel,
                                HumanAppearanceReport& outReport) noexcept
{
    GenerationStatus status = TryReadSurfaceManifest(surface, outModel, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    if (outModel.Family.View() != face.Body.Family.Family || outModel.FamilyRevision != face.Body.Family.Revision ||
        outModel.Face.View() != face.Model.Face.View() || outModel.FaceRevision != face.Model.Revision ||
        outModel.Topology != face.Model.Topology)
    {
        return Reject(HumanAppearanceDocument::Surface,
                      HumanAppearanceIssue::StaleSurface,
                      GenerationStatus::ConstraintFailed,
                      outReport);
    }
    if (layout.GetSize() <= MAX_HUMAN_SURFACE_MESH_BYTES && outModel.Layout != ComputeGenerationDigest(layout))
    {
        return Reject(HumanAppearanceDocument::SurfaceMesh,
                      HumanAppearanceIssue::StaleSurface,
                      GenerationStatus::ConstraintFailed,
                      outReport);
    }
    JsonDocument document;
    status = Load(layout, MAX_HUMAN_SURFACE_MESH_BYTES, HumanAppearanceDocument::SurfaceMesh, document, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    uint64 schema = 0;
    bool isValid = root.Fields({"schema", "skin", "teeth", "gums"}) == true &&
                   root.Get("schema").Integer(schema) == true && schema == SURFACE_VERSION;
    const usize anchorLimit = face.Model.Points.GetSize() + HUMAN_FACE_FEATURE_COUNT;
    for (usize part = 0; part < SURFACE_PART_COUNT && isValid == true; ++part)
    {
        isValid = TryReadPart(root.Get(SURFACE_PART_NAMES[part]), anchorLimit, outModel.Parts[part]);
    }
    if (isValid == false)
    {
        return RejectDocument(HumanAppearanceDocument::SurfaceMesh, GenerationStatus::InvalidInput, outReport);
    }
    if (DigestUvs(outModel.Parts[SKIN_PART]) != outModel.UvContent)
    {
        return Reject(HumanAppearanceDocument::SurfaceMesh,
                      HumanAppearanceIssue::StaleSurface,
                      GenerationStatus::ConstraintFailed,
                      outReport);
    }
    return GenerationStatus::Success;
}

GenerationStatus TryReadAppearance(Input recipe,
                                   const SurfaceModel& surface,
                                   AppearanceChoices& outChoices,
                                   HumanAppearanceReport& outReport) noexcept
{
    JsonDocument document;
    GenerationStatus status =
        Load(recipe, MAX_HUMAN_APPEARANCE_BYTES, HumanAppearanceDocument::Recipe, document, outReport);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    const JsonValue root = document.Root();
    const JsonValue skin = root.Get("skin");
    const JsonValue eyes = root.Get("eyes");
    uint64 schema = 0;
    if (root.Fields({"schema", "skin", "eyes", "teeth", "gums"}) == false ||
        root.Get("schema").Integer(schema) == false || schema != APPEARANCE_VERSION ||
        skin.Fields({"tone", "details"}) == false || skin.Get("details").Object() == false ||
        eyes.Fields({"left", "right"}) == false)
    {
        return RejectDocument(HumanAppearanceDocument::Recipe, GenerationStatus::InvalidInput, outReport);
    }
    AppearanceChoices choices;
    status = TryReadChoice(skin.Get("tone"), surface.Tones, HumanSlot::Skin, choices.Tone, outReport);
    if (status == GenerationStatus::Success)
    {
        status = TryReadStrengths(skin.Get("details"), surface, choices, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadChoice(eyes.Get("left"), surface.Irises, HumanSlot::LeftEye, choices.LeftIris, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadChoice(eyes.Get("right"), surface.Irises, HumanSlot::RightEye, choices.RightIris, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadChoice(root.Get("teeth"), surface.Teeth, HumanSlot::Teeth, choices.Teeth, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadChoice(root.Get("gums"), surface.Gums, HumanSlot::Gums, choices.Gums, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        outChoices = choices;
    }
    return status;
}

// The header is the canonical form of the Netpbm binary formats: "P5" or "P6", width, height and 255, without
// comments. Reference: Jef Poskanzer and contributors, "PGM Format Specification" and "PPM Format Specification",
// https://netpbm.sourceforge.net/doc/pgm.html and https://netpbm.sourceforge.net/doc/ppm.html. Thanks to the authors.
bool TryReadMapTexels(Input file, uint32 size, uint32 channels, MapTexels& outTexels) noexcept
{
    usize offset = 0;
    if (file.IsValid() == false || TrySkipText(file, channels == 1 ? "P5\n" : "P6\n", offset) == false ||
        TrySkipNumber(file, size, offset) == false || TrySkipText(file, " ", offset) == false ||
        TrySkipNumber(file, size, offset) == false || TrySkipText(file, "\n255\n", offset) == false ||
        file.GetSize() - offset != usize{size} * size * channels)
    {
        return false;
    }
    outTexels = {{file.GetDataOrNull() + offset, file.GetSize() - offset}, size, channels};
    return true;
}

void WriteSurfacePart(const SurfacePart& part, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(part.Vertices.GetSize()));
    for (const SurfaceVertex& vertex : part.Vertices)
    {
        WriteFloat(vertex.Uv.U, inoutWriter);
        WriteFloat(vertex.Uv.V, inoutWriter);
        WriteVector(vertex.Offset, inoutWriter);
        inoutWriter.WriteUInt32(vertex.AnchorCount);
        for (uint32 i = 0; i < vertex.AnchorCount; ++i)
        {
            inoutWriter.WriteUInt32(vertex.Anchors[i]);
            WriteFloat(vertex.Weights[i], inoutWriter);
        }
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(part.Triangles.GetSize()));
    for (const Triangle& triangle : part.Triangles)
    {
        for (uint32 corner : triangle)
        {
            inoutWriter.WriteUInt32(corner);
        }
    }
}

bool TryReadSurfacePart(GenerationByteReader& inoutReader, usize anchorLimit, SurfacePart& outPart) noexcept
{
    const uint32 vertexCount = inoutReader.ReadUInt32();
    if (vertexCount < CORNERS || vertexCount > MAX_HUMAN_SURFACE_VERTICES ||
        outPart.Vertices.TryResize(vertexCount) == false)
    {
        return false;
    }
    for (SurfaceVertex& vertex : outPart.Vertices)
    {
        vertex.Uv.U = ReadFloat(inoutReader);
        vertex.Uv.V = ReadFloat(inoutReader);
        vertex.Offset = ReadVector(inoutReader);
        vertex.AnchorCount = inoutReader.ReadUInt32();
        if (vertex.AnchorCount == 0 || vertex.AnchorCount > MAX_SURFACE_ANCHORS)
        {
            return false;
        }
        for (uint32 i = 0; i < vertex.AnchorCount; ++i)
        {
            vertex.Anchors[i] = inoutReader.ReadUInt32();
            vertex.Weights[i] = ReadFloat(inoutReader);
            if (vertex.Anchors[i] >= anchorLimit)
            {
                return false;
            }
        }
        if (IsUnitUv(vertex.Uv) == false || IsAffine(vertex) == false)
        {
            return false;
        }
    }
    const uint32 triangleCount = inoutReader.ReadUInt32();
    if (triangleCount == 0 || triangleCount > MAX_HUMAN_SURFACE_TRIANGLES ||
        outPart.Triangles.TryResize(triangleCount) == false)
    {
        return false;
    }
    for (Triangle& triangle : outPart.Triangles)
    {
        for (uint32& corner : triangle)
        {
            corner = inoutReader.ReadUInt32();
        }
        if (AreCornersValid(triangle, vertexCount) == false)
        {
            return false;
        }
    }
    return inoutReader.HasFailed() == false;
}

void WritePoints(const Array<Vector3d>& points, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(points.GetSize()));
    for (const Vector3d& point : points)
    {
        WriteVector(point, inoutWriter);
    }
}

bool TryReadPoints(GenerationByteReader& inoutReader, usize countLimit, Array<Vector3d>& outPoints) noexcept
{
    const uint32 count = inoutReader.ReadUInt32();
    if (count > countLimit || outPoints.TryResize(count) == false)
    {
        return false;
    }
    for (Vector3d& point : outPoints)
    {
        point = ReadVector(inoutReader);
        if (IsFinite(point.X) == false || IsFinite(point.Y) == false || IsFinite(point.Z) == false)
        {
            return false;
        }
    }
    return inoutReader.HasFailed() == false;
}
} // namespace ludus::content::procedural::human
