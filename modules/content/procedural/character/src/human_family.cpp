#include <ludus/content/procedural/character/human_family.h>

#include "internal/human_mesh.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/core/generation_bytes.h>
#include <ludus/foundation/math/scalar.hpp>

#include <string_view>

namespace ludus::content::procedural
{
namespace
{
using namespace human;

constexpr uint32 FAMILY_VERSION = 1;
constexpr uint32 INSPECTION_OPERATOR = 0x48554D4E; // HUMN
constexpr uint32 MESH_ASSET = 1;
constexpr usize HEX_BITS = 4;
constexpr std::string_view HEX = "0123456789abcdef";
constexpr StaticArray<std::string_view, LANDMARK_COUNT> LANDMARKS{
    {"crown", "sole", "left-shoulder", "right-shoulder", "left-eye", "right-eye"}};

bool TryWriteDigest(JsonValue value, GenerationByteWriter& inoutWriter) noexcept
{
    GenerationDigest digest;
    if (TryReadDigest(value, digest) == false)
    {
        return false;
    }
    inoutWriter.WriteDigest(digest);
    return true;
}

bool TryWriteGuides(JsonValue order, JsonValue guides, GenerationByteWriter& inoutWriter) noexcept
{
    if (order.Count() == 0 || order.Count() > MAX_HUMAN_GUIDES || guides.MemberCount() != order.Count())
    {
        return false;
    }
    StaticArray<std::string_view, MAX_HUMAN_GUIDES> names{};
    inoutWriter.WriteUInt32(static_cast<uint32>(order.Count()));
    for (usize i = 0; i < order.Count(); ++i)
    {
        if (order.At(i).String(names[i]) == false || ValidId(names[i]) == false)
        {
            return false;
        }
        const JsonValue guide = guides.Get(names[i]);
        std::string_view parent;
        Vector3d position;
        if (guide.Fields({"parent", "position"}) == false || guide.Get("parent").String(parent) == false ||
            TryReadVector(guide.Get("position"), position) == false)
        {
            return false;
        }
        bool hasParent = i == 0 && parent.empty() == true;
        for (usize j = 0; j < i; ++j)
        {
            if (names[i] == names[j])
            {
                return false;
            }
            hasParent = hasParent == true || names[j] == parent;
        }
        if (hasParent == false)
        {
            return false;
        }
        WriteText(names[i], inoutWriter);
        WriteText(parent, inoutWriter);
        WriteVector(position, inoutWriter);
    }
    return true;
}

bool TryWriteSurface(JsonValue root, GenerationByteWriter& inoutWriter) noexcept
{
    const JsonValue landmarks = root.Get("landmarks");
    if (landmarks.MemberCount() != LANDMARK_COUNT)
    {
        return false;
    }
    for (std::string_view name : LANDMARKS)
    {
        const JsonValue point = landmarks.Get(name);
        uint64 triangle = 0;
        Vector3d weights;
        if (point.Fields({"triangle", "weights"}) == false || point.Get("triangle").Integer(triangle) == false ||
            triangle >= MAX_HUMAN_TRIANGLES || TryReadVector(point.Get("weights"), weights) == false || weights.X < 0 ||
            weights.Y < 0 || weights.Z < 0 ||
            foundation::math::Abs(weights.X + weights.Y + weights.Z - 1) > HUMAN_WEIGHT_TOLERANCE)
        {
            return false;
        }
        inoutWriter.WriteUInt32(static_cast<uint32>(triangle));
        WriteVector(weights, inoutWriter);
    }
    const JsonValue seams = root.Get("seams");
    const JsonValue neck = seams.Get("neck");
    if (seams.Fields({"neck"}) == false || neck.Count() < CORNERS || neck.Count() > MAX_NECK_VERTICES)
    {
        return false;
    }
    inoutWriter.WriteUInt32(static_cast<uint32>(neck.Count()));
    StaticArray<uint64, MAX_NECK_VERTICES> vertices{};
    for (usize i = 0; i < neck.Count(); ++i)
    {
        if (neck.At(i).Integer(vertices[i]) == false || vertices[i] >= MAX_HUMAN_VERTICES)
        {
            return false;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (vertices[j] == vertices[i])
            {
                return false;
            }
        }
        inoutWriter.WriteUInt32(static_cast<uint32>(vertices[i]));
    }
    return true;
}

} // namespace

namespace human
{
void WriteText(std::string_view value, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt32(static_cast<uint32>(value.size()));
    for (char character : value)
    {
        inoutWriter.WriteUInt8(static_cast<uint8>(character));
    }
}

bool TryReadDigest(JsonValue value, GenerationDigest& outDigest) noexcept
{
    std::string_view text;
    if (value.String(text) == false || text.size() != GENERATION_DIGEST_BYTES * 2)
    {
        return false;
    }
    GenerationDigest digest;
    for (usize i = 0; i < GENERATION_DIGEST_BYTES; ++i)
    {
        const usize high = HEX.find(text[i * 2]);
        const usize low = HEX.find(text[(i * 2) + 1]);
        if (high == std::string_view::npos || low == std::string_view::npos)
        {
            return false;
        }
        digest.Data[i] = static_cast<uint8>((high << HEX_BITS) | low);
    }
    outDigest = digest;
    return true;
}

bool TryWriteManifest(JsonValue root, GenerationByteWriter& outWriter) noexcept
{
    if (root.Fields({"schema",      "family",       "revision",        "source",          "sourceRevision",
                     "attribution", "license",      "space",           "units",           "rest",
                     "material",    "sourceSha256", "positionsSha256", "trianglesSha256", "uvSha256",
                     "jointOrder",  "guides",       "landmarks",       "seams",           "anchors"}) == false)
    {
        return false;
    }
    uint64 schema = 0;
    uint64 revision = 0;
    uint64 sourceRevision = 0;
    if (root.Get("schema").Integer(schema) == false || schema != FAMILY_VERSION ||
        root.Get("revision").Integer(revision) == false || revision == 0 ||
        root.Get("sourceRevision").Integer(sourceRevision) == false || sourceRevision == 0)
    {
        return false;
    }
    for (const char* field : {"sourceSha256", "positionsSha256", "trianglesSha256", "uvSha256"})
    {
        if (TryWriteDigest(root.Get(field), outWriter) == false)
        {
            return false;
        }
    }
    if (TryWriteSurface(root, outWriter) == false)
    {
        return false;
    }
    outWriter.WriteUInt64(revision);
    outWriter.WriteUInt64(sourceRevision);
    for (std::string_view field : {"family", "source", "material", "attribution", "license"})
    {
        std::string_view text;
        if (root.Get(field).String(text) == false || text.find_first_not_of(" \t\r\n") == std::string_view::npos ||
            text.find('\0') != std::string_view::npos ||
            ((field == "family" || field == "source" || field == "material") && ValidId(text) == false))
        {
            return false;
        }
        WriteText(text, outWriter);
    }
    // Fixed version-one conventions and attachment semantics need no author-controlled defaults.
    const JsonValue anchors = root.Get("anchors");
    const auto matches = [](JsonValue value, std::string_view expected) noexcept {
        std::string_view text;
        return value.String(text) == true && text == expected;
    };
    return matches(root.Get("units"), "m") == true &&
           matches(root.Get("space"), "right-handed +Y up +Z forward +X person-left") == true &&
           matches(root.Get("rest"),
                   "A-pose, mesh to family identity, joint translations in family space, identity rotations") == true &&
           anchors.Fields({"scalp", "left-eye", "right-eye"}) == true &&
           matches(anchors.Get("scalp"), "crown") == true && matches(anchors.Get("left-eye"), "left-eye") == true &&
           matches(anchors.Get("right-eye"), "right-eye") == true &&
           TryWriteGuides(root.Get("jointOrder"), root.Get("guides"), outWriter) == true;
}
} // namespace human

GenerationStatus TryCookHumanFamily(Input manifest,
                                    Input mesh,
                                    GenerationCoordinator& inoutCoordinator,
                                    GenerationTrace& inoutTrace,
                                    HumanInspection& outInspection) noexcept
{
    if (mesh.GetSize() > MAX_HUMAN_MESH_BYTES || manifest.GetSize() > MAX_HUMAN_MANIFEST_BYTES)
    {
        return GenerationStatus::CapacityExceeded;
    }
    if (mesh.IsValid() == false || mesh.IsEmpty() == true)
    {
        return GenerationStatus::InvalidInput;
    }
    JsonDocument document;
    GenerationStatus status = ReadDocument(manifest, MAX_HUMAN_MANIFEST_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    GenerationByteWriter parameters;
    if (TryWriteManifest(document.Root(), parameters) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    document.Release();
    InspectionKernel kernel;
    GenerationStage stage;
    stage.Scope = 1;
    stage.Stage = 1;
    stage.Operator = INSPECTION_OPERATOR;
    stage.OperatorVersion = FAMILY_VERSION;
    stage.Schema = FAMILY_VERSION;
    stage.KernelOrNull = &kernel;
    if (parameters.HasFailed() == true || stage.Parameters.TryAddRange(parameters.GetBytes()) == false ||
        stage.Assets.TryAdd({MESH_ASSET, mesh}) == false)
    {
        return GenerationStatus::OutOfMemory;
    }
    const foundation::BorrowedView<const GenerationStage> plan{&stage, 1};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(plan, candidate);
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(plan, inoutTrace, candidate);
    }
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    HumanInspection inspection;
    if (TryReadInspection(stage, candidate.Products[0].Bytes, inspection) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    status = inoutCoordinator.TryPublish(candidate);
    if (status == GenerationStatus::Success)
    {
        outInspection = inspection;
    }
    return status;
}
} // namespace ludus::content::procedural
