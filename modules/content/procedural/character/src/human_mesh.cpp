#include "internal/human_mesh.h"

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <ludus/content/procedural/core/generation_bytes.h>

#include <bit>
#include <string_view>

namespace ludus::content::procedural::human
{
namespace
{
using foundation::Array;
using namespace foundation::math;
using namespace foundation::parsing;

constexpr usize MAX_JSON_WORKSPACE = usize{4} * 1024 * 1024;
constexpr usize VECTOR_COMPONENTS = 3;
constexpr usize MAX_DEPTH = 8;
constexpr usize MAX_FIELDS = 64;
constexpr usize MAX_VALUES = 32768;
constexpr float64 MIN_DOUBLE_AREA_METRES_SQUARED = 1e-12;

bool IsBounded(Vector3d point) noexcept
{
    return IsFinite(point) == true && Abs(point.X) <= MAX_COORDINATE_METRES && Abs(point.Y) <= MAX_COORDINATE_METRES &&
           Abs(point.Z) <= MAX_COORDINATE_METRES;
}

bool IsConnectedNeck(GenerationByteReader& inoutReader, const Array<Triangle>& triangles) noexcept
{
    const uint32 count = inoutReader.ReadUInt32();
    if (count < CORNERS || count > MAX_NECK_VERTICES)
    {
        return false;
    }
    StaticArray<uint32, MAX_NECK_VERTICES> loop{};
    for (uint32 i = 0; i < count; ++i)
    {
        loop[i] = inoutReader.ReadUInt32();
    }
    return inoutReader.HasFailed() == false && IsConnectedLoop(triangles, {loop.GetData(), count}) == true;
}

GenerationStatus CheckDigest(GenerationByteWriter& inoutWriter, GenerationDigest expected) noexcept
{
    if (inoutWriter.HasFailed() == true)
    {
        return GenerationStatus::OutOfMemory;
    }
    const GenerationDigest actual = inoutWriter.ComputeDigest();
    inoutWriter.Clear();
    return actual == expected ? GenerationStatus::Success : GenerationStatus::ConstraintFailed;
}

GenerationStatus ReadMesh(JsonValue root,
                          GenerationByteReader& inoutReader,
                          Array<Vector3d>& outPositions,
                          Array<Triangle>& outTriangles) noexcept
{
    const JsonValue positions = root.Get("positions");
    const JsonValue triangles = root.Get("triangles");
    const JsonValue uv = root.Get("uv");
    if (root.Fields({"positions", "triangles", "uv"}) == false || positions.Count() < CORNERS ||
        triangles.Count() == 0 || uv.Count() != positions.Count())
    {
        return GenerationStatus::InvalidInput;
    }
    if (positions.Count() > MAX_HUMAN_VERTICES || triangles.Count() > MAX_HUMAN_TRIANGLES)
    {
        return GenerationStatus::CapacityExceeded;
    }
    if (outPositions.TryResize(positions.Count()) == false || outTriangles.TryResize(triangles.Count()) == false)
    {
        return GenerationStatus::OutOfMemory;
    }

    GenerationByteWriter writer;
    JsonArrayReader points(positions);
    for (Vector3d& point : outPositions)
    {
        if (TryReadVector(points.ReadNext(), point) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        WriteVector(point, writer);
    }
    GenerationStatus status = CheckDigest(writer, inoutReader.ReadDigest());
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    JsonArrayReader faces(triangles);
    for (Triangle& triangle : outTriangles)
    {
        const JsonValue face = faces.ReadNext();
        if (face.Count() != CORNERS)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize i = 0; i < CORNERS; ++i)
        {
            uint64 index = 0;
            if (face.At(i).Integer(index) == false || index >= positions.Count())
            {
                return GenerationStatus::InvalidInput;
            }
            triangle[i] = static_cast<uint32>(index);
            writer.WriteUInt32(triangle[i]);
        }
        const Vector3d a = outPositions[triangle[0]];
        if (Length(Cross(outPositions[triangle[1]] - a, outPositions[triangle[2]] - a)) <=
            MIN_DOUBLE_AREA_METRES_SQUARED)
        {
            return GenerationStatus::InvalidInput;
        }
    }
    status = CheckDigest(writer, inoutReader.ReadDigest());
    if (status != GenerationStatus::Success)
    {
        return status;
    }

    JsonArrayReader coordinates(uv);
    for (usize i = 0; i < uv.Count(); ++i)
    {
        const JsonValue pair = coordinates.ReadNext();
        if (pair.Count() != 2)
        {
            return GenerationStatus::InvalidInput;
        }
        for (usize j = 0; j < pair.Count(); ++j)
        {
            float64 value = 0;
            if (pair.At(j).Number(value) == false || IsFinite(value) == false || value < 0 || value > 1)
            {
                return GenerationStatus::InvalidInput;
            }
            writer.WriteUInt64(std::bit_cast<uint64>(value));
        }
    }
    return CheckDigest(writer, inoutReader.ReadDigest());
}

} // namespace

GenerationStatus ReadDocument(Input input, usize byteLimit, JsonDocument& outDocument) noexcept
{
    if (input.IsValid() == false || input.IsEmpty() == true)
    {
        return GenerationStatus::InvalidInput;
    }
    const JsonLimits limits
    {
        .MaxInputBytes = byteLimit,
        .MaxWorkspaceBytes = MAX_JSON_WORKSPACE,
        .MaxDepth = MAX_DEPTH,
        .MaxObjectMembers = MAX_FIELDS,
        .MaxArrayElements = MAX_HUMAN_TRIANGLES,
        .MaxValues = MAX_VALUES,
        .MaxStringBytes = MAX_MESSAGE_BYTES,
    };
    ParseError error;
    const ParseStatus status =
        outDocument.Read({reinterpret_cast<const char*>(input.GetDataOrNull()), input.GetSize()}, error, limits);
    if (status == ParseStatus::LimitExceeded)
    {
        return GenerationStatus::CapacityExceeded;
    }
    if (status == ParseStatus::OutOfMemory)
    {
        return GenerationStatus::OutOfMemory;
    }
    return status == ParseStatus::Ok ? GenerationStatus::Success : GenerationStatus::InvalidInput;
}

bool TryReadVector(JsonValue value, Vector3d& outVector) noexcept
{
    return value.Count() == VECTOR_COMPONENTS && value.At(0).Number(outVector.X) == true &&
           value.At(1).Number(outVector.Y) == true && value.At(2).Number(outVector.Z) == true &&
           IsBounded(outVector) == true;
}

void WriteVector(Vector3d value, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value.X));
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value.Y));
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value.Z));
}

bool TryReadInspection(const GenerationStage& stage, Input product, HumanInspection& outInspection) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != ComputeGenerationDigest(stage.Parameters))
    {
        return false;
    }
    outInspection.Crown = ReadVector(reader);
    outInspection.Sole = ReadVector(reader);
    outInspection.LeftShoulder = ReadVector(reader);
    outInspection.RightShoulder = ReadVector(reader);
    outInspection.LeftEye = ReadVector(reader);
    outInspection.RightEye = ReadVector(reader);
    if (reader.IsAtEnd() == false || IsBounded(outInspection.Crown) == false ||
        IsBounded(outInspection.Sole) == false || IsBounded(outInspection.LeftShoulder) == false ||
        IsBounded(outInspection.RightShoulder) == false || IsBounded(outInspection.LeftEye) == false ||
        IsBounded(outInspection.RightEye) == false || AreLandmarksOrdered(outInspection) == false)
    {
        return false;
    }
    outInspection.Stature = outInspection.Crown.Y - outInspection.Sole.Y;
    outInspection.ShoulderBreadth = Distance(outInspection.LeftShoulder, outInspection.RightShoulder);
    outInspection.EyeSeparation = Distance(outInspection.LeftEye, outInspection.RightEye);
    return true;
}

Vector3d ReadVector(GenerationByteReader& inoutReader) noexcept
{
    return {std::bit_cast<float64>(inoutReader.ReadUInt64()),
            std::bit_cast<float64>(inoutReader.ReadUInt64()),
            std::bit_cast<float64>(inoutReader.ReadUInt64())};
}

float64 ReadFloat(GenerationByteReader& inoutReader) noexcept
{
    return std::bit_cast<float64>(inoutReader.ReadUInt64());
}

void WriteFloat(float64 value, GenerationByteWriter& inoutWriter) noexcept
{
    inoutWriter.WriteUInt64(std::bit_cast<uint64>(value));
}

bool IsConnectedLoop(const Array<Triangle>& triangles, BorrowedView<const uint32> loop) noexcept
{
    if (loop.GetSize() < CORNERS || loop.GetSize() > MAX_NECK_VERTICES)
    {
        return false;
    }
    for (usize i = 0; i < loop.GetSize(); ++i)
    {
        const uint32 previous = loop[i];
        const uint32 next = loop[(i + 1) % loop.GetSize()];
        bool hasEdge = false;
        for (const Triangle& triangle : triangles)
        {
            const auto contains = [&triangle](uint32 index) noexcept {
                return triangle[0] == index || triangle[1] == index || triangle[2] == index;
            };
            if (contains(previous) == true && contains(next) == true)
            {
                hasEdge = true;
                break;
            }
        }
        if (hasEdge == false)
        {
            return false;
        }
    }
    return true;
}

Vector3d EvaluateLandmark(const FamilyLandmark& landmark,
                          const Array<Vector3d>& positions,
                          const Array<Triangle>& triangles) noexcept
{
    const Triangle& face = triangles[landmark.Face];
    return positions[face[0]] * landmark.Weights.X + positions[face[1]] * landmark.Weights.Y +
           positions[face[2]] * landmark.Weights.Z;
}

HumanInspection EvaluateInspection(const StaticArray<FamilyLandmark, LANDMARK_COUNT>& landmarks,
                                   const Array<Vector3d>& positions,
                                   const Array<Triangle>& triangles) noexcept
{
    HumanInspection inspection;
    inspection.Crown = EvaluateLandmark(landmarks[CROWN_LANDMARK], positions, triangles);
    inspection.Sole = EvaluateLandmark(landmarks[SOLE_LANDMARK], positions, triangles);
    inspection.LeftShoulder = EvaluateLandmark(landmarks[LEFT_SHOULDER_LANDMARK], positions, triangles);
    inspection.RightShoulder = EvaluateLandmark(landmarks[RIGHT_SHOULDER_LANDMARK], positions, triangles);
    inspection.LeftEye = EvaluateLandmark(landmarks[LEFT_EYE_LANDMARK], positions, triangles);
    inspection.RightEye = EvaluateLandmark(landmarks[RIGHT_EYE_LANDMARK], positions, triangles);
    inspection.Stature = inspection.Crown.Y - inspection.Sole.Y;
    inspection.ShoulderBreadth = Distance(inspection.LeftShoulder, inspection.RightShoulder);
    inspection.EyeSeparation = Distance(inspection.LeftEye, inspection.RightEye);
    return inspection;
}

bool AreLandmarksOrdered(const HumanInspection& inspection) noexcept
{
    return inspection.Crown.Y > inspection.Sole.Y && inspection.LeftShoulder.X > 0 && inspection.RightShoulder.X < 0 &&
           inspection.LeftEye.X > 0 && inspection.RightEye.X < 0;
}

namespace
{
std::string_view ReadText(GenerationByteReader& inoutReader, Input bytes) noexcept
{
    const uint32 length = inoutReader.ReadUInt32();
    const usize offset = bytes.GetSize() - inoutReader.GetRemainingSize();
    for (uint32 i = 0; i < length; ++i)
    {
        (void)inoutReader.ReadUInt8();
    }
    if (inoutReader.HasFailed() == true)
    {
        return {};
    }
    return {reinterpret_cast<const char*>(bytes.GetDataOrNull()) + offset, length};
}

// Decode the H0 canonical manifest parameters written by TryWriteManifest, in its field order.
bool TryDecodeFamily(FamilyModel& inoutFamily, GenerationByteReader& outMeshDigests) noexcept
{
    const Input parameters{inoutFamily.Parameters.GetData(), inoutFamily.Parameters.GetSize()};
    GenerationByteReader reader(parameters);
    (void)reader.ReadDigest();
    outMeshDigests = reader;
    inoutFamily.Positions = reader.ReadDigest();
    inoutFamily.Triangles = reader.ReadDigest();
    (void)reader.ReadDigest();
    for (FamilyLandmark& landmark : inoutFamily.Landmarks)
    {
        landmark.Face = reader.ReadUInt32();
        landmark.Weights = ReadVector(reader);
    }
    const uint32 neckCount = reader.ReadUInt32();
    if (neckCount > MAX_NECK_VERTICES || inoutFamily.Neck.TryResize(neckCount) == false)
    {
        return false;
    }
    for (uint32& vertex : inoutFamily.Neck)
    {
        vertex = reader.ReadUInt32();
    }
    inoutFamily.Revision = reader.ReadUInt64();
    inoutFamily.SourceRevision = reader.ReadUInt64();
    inoutFamily.Family = ReadText(reader, parameters);
    inoutFamily.Source = ReadText(reader, parameters);
    inoutFamily.Material = ReadText(reader, parameters);
    inoutFamily.Attribution = ReadText(reader, parameters);
    inoutFamily.License = ReadText(reader, parameters);
    const uint32 guideCount = reader.ReadUInt32();
    if (guideCount > MAX_HUMAN_GUIDES || inoutFamily.Guides.TryResize(guideCount) == false)
    {
        return false;
    }
    for (usize i = 0; i < inoutFamily.Guides.GetSize(); ++i)
    {
        FamilyGuide& guide = inoutFamily.Guides[i];
        guide.Name = ReadText(reader, parameters);
        const std::string_view parent = ReadText(reader, parameters);
        guide.Position = ReadVector(reader);
        guide.Parent = NO_PARENT;
        for (usize j = 0; j < i; ++j)
        {
            if (inoutFamily.Guides[j].Name == parent)
            {
                guide.Parent = static_cast<uint32>(j);
            }
        }
        if ((i == 0) != (guide.Parent == NO_PARENT))
        {
            return false;
        }
    }
    return reader.IsAtEnd() == true;
}
} // namespace

GenerationStatus TryReadFamily(Input manifest, Input mesh, FamilyModel& outFamily) noexcept
{
    if (mesh.GetSize() > MAX_HUMAN_MESH_BYTES || manifest.GetSize() > MAX_HUMAN_MANIFEST_BYTES)
    {
        return GenerationStatus::CapacityExceeded;
    }
    if (mesh.IsValid() == false || mesh.IsEmpty() == true)
    {
        return GenerationStatus::InvalidInput;
    }
    {
        JsonDocument document;
        const GenerationStatus status = ReadDocument(manifest, MAX_HUMAN_MANIFEST_BYTES, document);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        GenerationByteWriter writer;
        if (TryWriteManifest(document.Root(), writer) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        outFamily.Parameters.Clear();
        if (writer.HasFailed() == true || outFamily.Parameters.TryAddRange(writer.GetBytes()) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
    }
    GenerationByteReader meshDigests(Input{});
    if (TryDecodeFamily(outFamily, meshDigests) == false)
    {
        return GenerationStatus::InvalidInput;
    }
    GenerationByteReader source({outFamily.Parameters.GetData(), outFamily.Parameters.GetSize()});
    if (source.ReadDigest() != ComputeGenerationDigest(mesh))
    {
        return GenerationStatus::ConstraintFailed;
    }
    JsonDocument document;
    GenerationStatus status = ReadDocument(mesh, MAX_HUMAN_MESH_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    status = ReadMesh(document.Root(), meshDigests, outFamily.Points, outFamily.Faces);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    for (const FamilyLandmark& landmark : outFamily.Landmarks)
    {
        if (landmark.Face >= outFamily.Faces.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
    }
    const HumanInspection inspection = EvaluateInspection(outFamily.Landmarks, outFamily.Points, outFamily.Faces);
    if (IsConnectedLoop(outFamily.Faces, {outFamily.Neck.GetData(), outFamily.Neck.GetSize()}) == false ||
        AreLandmarksOrdered(inspection) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    return GenerationStatus::Success;
}

GenerationStatus InspectionKernel::TryExecute(const GenerationStage& stage,
                                              GenerationInputProducts,
                                              GenerationByteWriter& outProduct) noexcept
{
    GenerationByteReader reader(stage.Parameters);
    const Input mesh = stage.Assets[0].Bytes;
    if (reader.ReadDigest() != ComputeGenerationDigest(mesh))
    {
        return GenerationStatus::ConstraintFailed;
    }
    JsonDocument document;
    GenerationStatus status = ReadDocument(mesh, MAX_HUMAN_MESH_BYTES, document);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    Array<Vector3d> positions;
    Array<Triangle> triangles;
    status = ReadMesh(document.Root(), reader, positions, triangles);
    if (status != GenerationStatus::Success)
    {
        return status;
    }
    outProduct.WriteDigest(ComputeGenerationDigest(stage.Parameters));
    for (usize i = 0; i < LANDMARK_COUNT; ++i)
    {
        const uint32 index = reader.ReadUInt32();
        const Vector3d weights = ReadVector(reader);
        if (index >= triangles.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        const Triangle& face = triangles[index];
        const Vector3d point =
            positions[face[0]] * weights.X + positions[face[1]] * weights.Y + positions[face[2]] * weights.Z;
        WriteVector(point, outProduct);
    }
    if (outProduct.HasFailed() == true)
    {
        return GenerationStatus::OutOfMemory;
    }
    HumanInspection inspection;
    if (IsConnectedNeck(reader, triangles) == false ||
        TryReadInspection(stage, outProduct.GetBytes(), inspection) == false)
    {
        return GenerationStatus::ConstraintFailed;
    }
    return GenerationStatus::Success;
}

bool InspectionKernel::IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept
{
    HumanInspection inspection;
    return TryReadInspection(stage, product, inspection);
}
} // namespace ludus::content::procedural::human
