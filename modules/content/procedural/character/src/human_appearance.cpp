// The H3 appearance cook: its stages, map binding, failure reports and product readers.
// Contract: docs/architecture/human-character-generation.md#h3-surfaces.

#include <ludus/content/procedural/character/human_appearance.h>

#include "internal/human_appearance_model.h"

#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::content::procedural
{
namespace
{
using namespace human;
using foundation::Array;
using foundation::float32;
using namespace foundation::math;

constexpr uint32 APPEARANCE_VERSION = 1;
constexpr uint32 LAYOUT_OPERATOR = 0x48415556;     // HAUV
constexpr uint32 GEOMETRY_OPERATOR = 0x48414745;   // HAGE
constexpr uint32 COLOR_OPERATOR = 0x4841434F;      // HACO
constexpr uint32 TEXTURE_OPERATOR = 0x48415458;    // HATX
constexpr uint32 DEFINITION_OPERATOR = 0x48414446; // HADF
constexpr uint32 APPEARANCE_SCOPE = 1;

/// Plan indices; the persistent stage ID is the index plus one.
constexpr usize LAYOUT_INDEX = 0;
constexpr usize GEOMETRY_INDEX = 1;
constexpr usize COLOR_INDEX = 2;
constexpr usize ROUGHNESS_INDEX = 3;
constexpr usize NORMAL_INDEX = 4;
constexpr usize LEFT_IRIS_INDEX = 5;
constexpr usize RIGHT_IRIS_INDEX = 6;
constexpr usize DEFINITION_INDEX = 7;
constexpr usize PLAN_STAGES = 8;
/// Texture stages follow each other in HumanTexture order.
constexpr usize FIRST_TEXTURE_INDEX = COLOR_INDEX;

/// Occlusion channel of a packed roughness texture; the Ludus material reads green and blue.
constexpr uint8 UNOCCLUDED = 255;
constexpr usize FLOATS_PER_POSITION = 3;
constexpr usize FLOATS_PER_UV = 2;
/// Bytes of one mesh vertex: position, normal and UV.
constexpr usize MESH_VERTEX_BYTES = ((FLOATS_PER_POSITION * 2) + FLOATS_PER_UV) * sizeof(float32);
constexpr usize MESH_TRIANGLE_BYTES = CORNERS * sizeof(uint32);
constexpr StaticArray<std::string_view, HUMAN_SLOT_COUNT> SLOT_NAMES{
    {"Skin", "Eye left", "Eye right", "Teeth", "Gums"}};

Input View(const Array<uint8>& bytes) noexcept
{
    return {bytes.GetData(), bytes.GetSize()};
}

GenerationStatus GetWriterStatus(const GenerationByteWriter& writer) noexcept
{
    return writer.HasFailed() == true ? GenerationStatus::OutOfMemory : GenerationStatus::Success;
}

void WriteUv(TextureCoordinate uv, GenerationByteWriter& inoutWriter) noexcept
{
    WriteFloat(uv.U, inoutWriter);
    WriteFloat(uv.V, inoutWriter);
}

TextureCoordinate ReadUv(GenerationByteReader& inoutReader) noexcept
{
    TextureCoordinate uv;
    uv.U = ReadFloat(inoutReader);
    uv.V = ReadFloat(inoutReader);
    return uv;
}

void WriteFrame(const SurfaceFrame& frame, GenerationByteWriter& inoutWriter) noexcept
{
    WriteVector(frame.Tangent, inoutWriter);
    WriteVector(frame.Bitangent, inoutWriter);
    WriteVector(frame.Normal, inoutWriter);
}

SurfaceFrame ReadFrame(GenerationByteReader& inoutReader) noexcept
{
    SurfaceFrame frame;
    frame.Tangent = ReadVector(inoutReader);
    frame.Bitangent = ReadVector(inoutReader);
    frame.Normal = ReadVector(inoutReader);
    return frame;
}

// Layout product: parameter digest, texture scale range, then every seam sample. The face recipe is not an input, so
// one layout serves every face.
bool TryReadLayout(const GenerationDigest& parameters, Input product, SurfaceLayout& outLayout) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters)
    {
        return false;
    }
    outLayout.MinimumMetresPerUv = ReadFloat(reader);
    outLayout.MaximumMetresPerUv = ReadFloat(reader);
    const uint32 count = reader.ReadUInt32();
    if (reader.HasFailed() == true || count > MAX_HUMAN_SURFACE_TRIANGLES * CORNERS * SEAM_SAMPLES ||
        outLayout.Seams.TryResize(count) == false)
    {
        return false;
    }
    for (SeamSample& seam : outLayout.Seams)
    {
        seam.First = ReadUv(reader);
        seam.Second = ReadUv(reader);
        seam.FirstFrame = ReadFrame(reader);
        seam.SecondFrame = ReadFrame(reader);
        seam.FirstVertex = reader.ReadUInt32();
        seam.SecondVertex = reader.ReadUInt32();
    }
    return reader.IsAtEnd();
}

// The layout for a stage that reads it as its first input; the coordinator already validated the product.
bool TryReadLayoutInput(GenerationInputProducts inputs, SurfaceLayout& outLayout) noexcept
{
    if (inputs.IsEmpty() == true)
    {
        return false;
    }
    GenerationByteReader reader(inputs[0]);
    return TryReadLayout(reader.ReadDigest(), inputs[0], outLayout);
}

/// A stage kernel that keeps the first failed check for the cook's report.
class AppearanceKernel : public GenerationStageKernel
{
public:
    /// The check that failed in the last execution.
    [[nodiscard]] LUDUS_INLINE const AppearanceFailure& GetFailure() const noexcept
    {
        return mFailure;
    }

protected:
    void setFailure(const AppearanceFailure& failure) noexcept
    {
        mFailure = failure;
    }

private:
    AppearanceFailure mFailure;
};

// Checks the skin's UVs on the neutral family and measures the frames on both sides of every seam.
class LayoutKernel final : public AppearanceKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        Array<Vector3d> anchors;
        SurfacePart skin;
        SurfaceTolerances tolerances;
        tolerances.MinimumMetresPerUv = ReadFloat(reader);
        tolerances.MaximumMetresPerUv = ReadFloat(reader);
        if (TryReadPoints(reader, MAX_HUMAN_VERTICES + HUMAN_FACE_FEATURE_COUNT, anchors) == false ||
            TryReadSurfacePart(reader, anchors.GetSize(), skin) == false || reader.IsAtEnd() == false)
        {
            return GenerationStatus::InvalidInput;
        }
        SurfaceLayout layout;
        AppearanceFailure failure;
        if (TryBuildLayout(skin, anchors, tolerances, layout, failure) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanAppearanceIssue::None)
        {
            setFailure(failure);
            return GenerationStatus::ConstraintFailed;
        }
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        WriteFloat(layout.MinimumMetresPerUv, outProduct);
        WriteFloat(layout.MaximumMetresPerUv, outProduct);
        outProduct.WriteUInt32(static_cast<uint32>(layout.Seams.GetSize()));
        for (const SeamSample& seam : layout.Seams)
        {
            WriteUv(seam.First, outProduct);
            WriteUv(seam.Second, outProduct);
            WriteFrame(seam.FirstFrame, outProduct);
            WriteFrame(seam.SecondFrame, outProduct);
            outProduct.WriteUInt32(seam.FirstVertex);
            outProduct.WriteUInt32(seam.SecondVertex);
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        SurfaceLayout layout;
        return TryReadLayout(ComputeGenerationDigest(View(stage.Parameters)), product, layout);
    }
};

/// Header of the geometry product.
struct GeometryHeader final
{
    GenerationDigest FacePositions;
    GenerationDigest Rig;
    float64 MinimumNormalAlignment = 0;
};

/// A slot mesh inside the geometry product.
struct MeshSpan final
{
    Vector3d Origin;
    uint32 VertexCount = 0;
    uint32 TriangleCount = 0;
    /// Vertices, then triangles.
    Input Bytes;
};

void WriteFloats(const Array<float32>& values, usize begin, usize count, GenerationByteWriter& inoutWriter) noexcept
{
    for (usize i = begin; i < begin + count; ++i)
    {
        inoutWriter.WriteUInt32(std::bit_cast<uint32>(values[i]));
    }
}

void WriteMesh(const HumanSlotMesh& mesh, GenerationByteWriter& inoutWriter) noexcept
{
    const usize vertexCount = mesh.Positions.GetSize() / FLOATS_PER_POSITION;
    WriteVector(mesh.Origin, inoutWriter);
    inoutWriter.WriteUInt32(static_cast<uint32>(vertexCount));
    inoutWriter.WriteUInt32(static_cast<uint32>(mesh.Indices.GetSize() / CORNERS));
    for (usize i = 0; i < vertexCount; ++i)
    {
        WriteFloats(mesh.Positions, i * FLOATS_PER_POSITION, FLOATS_PER_POSITION, inoutWriter);
        WriteFloats(mesh.Normals, i * FLOATS_PER_POSITION, FLOATS_PER_POSITION, inoutWriter);
        WriteFloats(mesh.TextureCoordinates, i * FLOATS_PER_UV, FLOATS_PER_UV, inoutWriter);
    }
    for (uint32 index : mesh.Indices)
    {
        inoutWriter.WriteUInt32(index);
    }
}

// Geometry product: parameter digest, face positions, rig digest, normal alignment, then the slot meshes in order.
bool TryReadGeometry(const GenerationDigest& parameters,
                     Input product,
                     GeometryHeader& outHeader,
                     StaticArray<MeshSpan, HUMAN_SLOT_COUNT>& outMeshes) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters)
    {
        return false;
    }
    outHeader.FacePositions = reader.ReadDigest();
    outHeader.Rig = reader.ReadDigest();
    outHeader.MinimumNormalAlignment = ReadFloat(reader);
    for (MeshSpan& mesh : outMeshes)
    {
        mesh.Origin = ReadVector(reader);
        mesh.VertexCount = reader.ReadUInt32();
        mesh.TriangleCount = reader.ReadUInt32();
        if (reader.HasFailed() == true || mesh.VertexCount == 0 || mesh.VertexCount > MAX_HUMAN_SURFACE_VERTICES ||
            mesh.TriangleCount == 0 || mesh.TriangleCount > MAX_HUMAN_SURFACE_TRIANGLES)
        {
            return false;
        }
        const usize byteCount =
            (usize{mesh.VertexCount} * MESH_VERTEX_BYTES) + (usize{mesh.TriangleCount} * MESH_TRIANGLE_BYTES);
        if (reader.GetRemainingSize() < byteCount)
        {
            return false;
        }
        mesh.Bytes = {product.GetDataOrNull() + (product.GetSize() - reader.GetRemainingSize()), byteCount};
        for (usize word = 0; word < byteCount / sizeof(uint32); ++word)
        {
            const uint32 value = reader.ReadUInt32();
            const bool isIndex = word * sizeof(uint32) >= usize{mesh.VertexCount} * MESH_VERTEX_BYTES;
            if (isIndex == true ? value >= mesh.VertexCount : IsFinite(std::bit_cast<float32>(value)) == false)
            {
                return false;
            }
        }
    }
    return reader.IsAtEnd();
}

// Evaluates the slot meshes from the shaped face. No appearance choice is an input.
class GeometryKernel final : public AppearanceKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        const GenerationDigest rig = reader.ReadDigest();
        const float64 limit = ReadFloat(reader);
        Array<Vector3d> neutral;
        Array<Vector3d> points;
        Array<Vector3d> features;
        StaticArray<SurfacePart, SURFACE_PART_COUNT> parts;
        if (TryReadPoints(reader, MAX_HUMAN_VERTICES + HUMAN_FACE_FEATURE_COUNT, neutral) == false ||
            TryReadPoints(reader, MAX_HUMAN_VERTICES, points) == false ||
            TryReadPoints(reader, HUMAN_FACE_FEATURE_COUNT, features) == false ||
            features.GetSize() != HUMAN_FACE_FEATURE_COUNT ||
            neutral.GetSize() != points.GetSize() + features.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        for (SurfacePart& part : parts)
        {
            if (TryReadSurfacePart(reader, neutral.GetSize(), part) == false)
            {
                return GenerationStatus::InvalidInput;
            }
        }
        Array<Vector3d> shaped;
        float64 alignment = 0;
        AppearanceFailure failure;
        StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> meshes;
        if (TryJoinAnchors(points, features, shaped) == false ||
            TryCheckOrientation(parts[SKIN_PART], neutral, shaped, limit, alignment, failure) == false ||
            TryBuildSlotMeshes(parts, points, features, meshes) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (failure.Issue != HumanAppearanceIssue::None)
        {
            setFailure(failure);
            return GenerationStatus::ConstraintFailed;
        }
        const GenerationDigest parameters = ComputeGenerationDigest(View(stage.Parameters));
        outProduct.WriteDigest(parameters);
        outProduct.WriteDigest(DigestPositions(points));
        outProduct.WriteDigest(rig);
        WriteFloat(alignment, outProduct);
        for (const HumanSlotMesh& mesh : meshes)
        {
            WriteMesh(mesh, outProduct);
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        GeometryHeader header;
        StaticArray<MeshSpan, HUMAN_SLOT_COUNT> meshes;
        return TryReadGeometry(ComputeGenerationDigest(View(stage.Parameters)), product, header, meshes);
    }
};

/// A cooked texture: its size, encoding, measured seam and texels.
struct TextureSpan final
{
    uint32 Size = 0;
    bool IsSrgb = false;
    float64 Seam = 0;
    Input Texels;
};

// Texture product: parameter digest, size, encoding, seam and RGB texels.
bool TryReadTexture(const GenerationDigest& parameters, Input product, TextureSpan& outTexture) noexcept
{
    GenerationByteReader reader(product);
    if (reader.ReadDigest() != parameters)
    {
        return false;
    }
    outTexture.Size = reader.ReadUInt32();
    const uint8 encoding = reader.ReadUInt8();
    outTexture.Seam = ReadFloat(reader);
    const usize byteCount = usize{outTexture.Size} * outTexture.Size * COLOR_CHANNELS;
    if (reader.HasFailed() == true || outTexture.Size == 0 || outTexture.Size > MAX_HUMAN_MAP_SIZE || encoding > 1 ||
        reader.GetRemainingSize() != byteCount)
    {
        return false;
    }
    outTexture.IsSrgb = encoding == 1;
    outTexture.Texels = {product.GetDataOrNull() + (product.GetSize() - byteCount), byteCount};
    return true;
}

void WriteTexture(const GenerationStage& stage, const TextureSpan& texture, GenerationByteWriter& outProduct) noexcept
{
    outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
    outProduct.WriteUInt32(texture.Size);
    outProduct.WriteUInt8(texture.IsSrgb == true ? 1 : 0);
    WriteFloat(texture.Seam, outProduct);
    for (usize i = 0; i < texture.Texels.GetSize(); ++i)
    {
        outProduct.WriteUInt8(texture.Texels[i]);
    }
}

AppearanceFailure MakeSeamFailure(const SeamSample& seam, float64 value, float64 limit) noexcept
{
    return {HumanAppearanceIssue::UvSeam, seam.FirstVertex, seam.SecondVertex, value, limit};
}

/// Pigmentation of the colour stage: linear base colour and the tint of each used detail, scaled by its strength.
struct Pigmentation final
{
    Vector3d BaseColor;
    StaticArray<Vector3d, MAX_HUMAN_DETAILS> Tints{};
    usize DetailCount = 0;
};

// Multiply the tone by lerp(1, tint, strength * mask) for every detail and encode as sRGB.
bool TryComposeColor(const Pigmentation& pigmentation,
                     const StaticArray<MapTexels, MAX_HUMAN_DETAILS>& masks,
                     uint32 size,
                     Array<uint8>& outTexels) noexcept
{
    const usize texelCount = usize{size} * size;
    if (outTexels.TryResize(texelCount * COLOR_CHANNELS) == false)
    {
        return false;
    }
    const StaticArray<float64, COLOR_CHANNELS> base{
        {pigmentation.BaseColor.X, pigmentation.BaseColor.Y, pigmentation.BaseColor.Z}};
    for (usize texel = 0; texel < texelCount; ++texel)
    {
        // Most of the atlas repeats its left neighbour's masks, so its colour, without another sRGB encoding.
        bool isRepeated = texel > 0;
        for (usize i = 0; i < pigmentation.DetailCount && isRepeated == true; ++i)
        {
            isRepeated = masks[i].Texels[texel] == masks[i].Texels[texel - 1];
        }
        if (isRepeated == true)
        {
            for (usize channel = texel * COLOR_CHANNELS; channel < (texel + 1) * COLOR_CHANNELS; ++channel)
            {
                outTexels[channel] = outTexels[channel - COLOR_CHANNELS];
            }
            continue;
        }
        StaticArray<float64, COLOR_CHANNELS> color = base;
        for (usize i = 0; i < pigmentation.DetailCount; ++i)
        {
            const float64 mask = masks[i].Texels[texel] / TEXEL_RANGE;
            const Vector3d tint = pigmentation.Tints[i];
            color[0] *= 1 - (mask * (1 - tint.X));
            color[1] *= 1 - (mask * (1 - tint.Y));
            color[2] *= 1 - (mask * (1 - tint.Z));
        }
        for (usize channel = 0; channel < COLOR_CHANNELS; ++channel)
        {
            const float32 encoded = EncodeSrgb(static_cast<float32>(color[channel]));
            // Adding half a step before the truncating cast rounds to the nearest code value.
            constexpr float64 HALF_STEP = 0.5;
            const float64 value = static_cast<float64>(encoded) * TEXEL_RANGE;
            outTexels[(texel * COLOR_CHANNELS) + channel] = static_cast<uint8>(value + HALF_STEP);
        }
    }
    return true;
}

// Colour stage parameters: size, seam limit, tone colour, then one effective tint per connected mask.
void WriteColorParameters(uint32 size,
                          const Pigmentation& pigmentation,
                          float64 limit,
                          GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt32(size);
    WriteFloat(limit, outWriter);
    WriteVector(pigmentation.BaseColor, outWriter);
    outWriter.WriteUInt32(static_cast<uint32>(pigmentation.DetailCount));
    for (usize i = 0; i < pigmentation.DetailCount; ++i)
    {
        WriteVector(pigmentation.Tints[i], outWriter);
    }
}

// Composes the skin colour from the tone and the connected detail masks and checks it across the UV seams.
class ColorKernel final : public AppearanceKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        const uint32 size = reader.ReadUInt32();
        const float64 limit = ReadFloat(reader);
        Pigmentation pigmentation;
        pigmentation.BaseColor = ReadVector(reader);
        pigmentation.DetailCount = reader.ReadUInt32();
        if (reader.HasFailed() == true || size == 0 || size > MAX_HUMAN_MAP_SIZE ||
            pigmentation.DetailCount > MAX_HUMAN_DETAILS || pigmentation.DetailCount != stage.Assets.GetSize())
        {
            return GenerationStatus::InvalidInput;
        }
        StaticArray<MapTexels, MAX_HUMAN_DETAILS> masks{};
        for (usize i = 0; i < pigmentation.DetailCount; ++i)
        {
            pigmentation.Tints[i] = ReadVector(reader);
            if (TryReadMapTexels(stage.Assets[i].Bytes, size, 1, masks[i]) == false)
            {
                return GenerationStatus::InvalidInput;
            }
        }
        SurfaceLayout layout;
        if (reader.IsAtEnd() == false || TryReadLayoutInput(inputs, layout) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        Array<uint8> texels;
        if (TryComposeColor(pigmentation, masks, size, texels) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        SeamSample worst;
        TextureSpan texture{size, true, 0, View(texels)};
        texture.Seam = MeasureColorSeam(layout.Seams, {texture.Texels, size, COLOR_CHANNELS}, worst);
        if (texture.Seam > limit)
        {
            setFailure(MakeSeamFailure(worst, texture.Seam, limit));
            return GenerationStatus::ConstraintFailed;
        }
        WriteTexture(stage, texture, outProduct);
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        TextureSpan texture;
        return TryReadTexture(ComputeGenerationDigest(View(stage.Parameters)), product, texture) == true &&
               texture.IsSrgb == true;
    }
};

// Texture stage parameters: the HumanTexture, size and seam limit.
void WriteTextureParameters(uint32 size, HumanTexture texture, float64 limit, GenerationByteWriter& outWriter) noexcept
{
    outWriter.WriteUInt8(static_cast<uint8>(texture));
    outWriter.WriteUInt32(size);
    WriteFloat(limit, outWriter);
}

// Copies one connected map into the layout the glTF materials read. Skin maps also check their UV seams.
class TextureKernel final : public AppearanceKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        GenerationByteReader reader(View(stage.Parameters));
        const uint8 kind = reader.ReadUInt8();
        const uint32 size = reader.ReadUInt32();
        const float64 limit = ReadFloat(reader);
        const bool isRoughness = kind == static_cast<uint8>(HumanTexture::SkinRoughness);
        const bool isNormal = kind == static_cast<uint8>(HumanTexture::SkinNormal);
        MapTexels map;
        if (reader.IsAtEnd() == false || stage.Assets.GetSize() != 1 ||
            TryReadMapTexels(stage.Assets[0].Bytes, size, isRoughness == true ? 1 : COLOR_CHANNELS, map) == false)
        {
            return GenerationStatus::InvalidInput;
        }
        TextureSpan texture{size, isRoughness == false && isNormal == false, 0, map.Texels};
        Array<uint8> packed;
        if (isRoughness == true && tryPackRoughness(map, packed) == false)
        {
            return GenerationStatus::OutOfMemory;
        }
        if (isRoughness == true)
        {
            texture.Texels = View(packed);
        }
        if (isRoughness == true || isNormal == true)
        {
            SurfaceLayout layout;
            if (TryReadLayoutInput(inputs, layout) == false)
            {
                return GenerationStatus::InvalidInput;
            }
            SeamSample worst;
            texture.Seam = isNormal == true ? MeasureNormalSeam(layout.Seams, map, worst)
                                            : MeasureColorSeam(layout.Seams, map, worst);
            if (texture.Seam > limit)
            {
                setFailure(MakeSeamFailure(worst, texture.Seam, limit));
                return GenerationStatus::ConstraintFailed;
            }
        }
        WriteTexture(stage, texture, outProduct);
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts, Input product) noexcept override
    {
        TextureSpan texture;
        return TryReadTexture(ComputeGenerationDigest(View(stage.Parameters)), product, texture);
    }

private:
    // glTF packs roughness in green and metalness in blue; skin is not metallic.
    static bool tryPackRoughness(const MapTexels& map, Array<uint8>& outTexels) noexcept
    {
        if (outTexels.TryEnsureCapacity(map.Texels.GetSize() * COLOR_CHANNELS) == false)
        {
            return false;
        }
        for (usize i = 0; i < map.Texels.GetSize(); ++i)
        {
            if (outTexels.TryAdd(UNOCCLUDED) == false || outTexels.TryAdd(map.Texels[i]) == false ||
                outTexels.TryAdd(0) == false)
            {
                return false;
            }
        }
        return true;
    }
};

// Binds the geometry and every texture to the recipe's choices, factors and the surface's attribution.
class DefinitionKernel final : public GenerationStageKernel
{
public:
    GenerationStatus TryExecute(const GenerationStage& stage,
                                GenerationInputProducts inputs,
                                GenerationByteWriter& outProduct) noexcept override
    {
        outProduct.WriteDigest(ComputeGenerationDigest(View(stage.Parameters)));
        for (usize i = 0; i < inputs.GetSize(); ++i)
        {
            outProduct.WriteDigest(ComputeGenerationDigest(inputs[i]));
        }
        return GetWriterStatus(outProduct);
    }

    bool IsValidProduct(const GenerationStage& stage, GenerationInputProducts inputs, Input product) noexcept override
    {
        GenerationByteReader reader(product);
        bool isValid = reader.ReadDigest() == ComputeGenerationDigest(View(stage.Parameters));
        for (usize i = 0; i < inputs.GetSize(); ++i)
        {
            isValid = reader.ReadDigest() == ComputeGenerationDigest(inputs[i]) && isValid == true;
        }
        return isValid == true && reader.IsAtEnd() == true;
    }
};

/// How a slot uses a map: the UV layout, encoding and channel count it needs.
struct MapUse final
{
    uint32 Map = NO_INDEX;
    HumanSlot Slot = HumanSlot::Skin;
    const ResourceId& UvRevision;
    bool IsSrgb = false;
    uint32 Channels = 0;
    /// The optional detail that uses the map; NO_INDEX when the slot cannot do without it.
    uint32 Detail = NO_INDEX;
};

/// Parsed inputs, the evaluated face and the connected maps of one cook.
struct AppearanceInputs final
{
    FaceInputs Face;
    FaceSurface Shaped;
    SurfaceModel Surface;
    AppearanceChoices Choices;
    /// Supplied bytes per declared map; invalid until a use connects them.
    StaticArray<Input, MAX_HUMAN_MAPS> Maps{};
    /// Indices of the details with a nonzero strength, in declared order.
    StaticArray<uint32, MAX_HUMAN_DETAILS> UsedDetails{};
    usize UsedDetailCount = 0;
};

void DescribeMap(const SurfaceMap& map, HumanSlot slot, HumanAppearanceReport& outReport) noexcept
{
    outReport.Slot = slot;
    outReport.Map = map.Id;
    outReport.File = map.File;
}

void OfferRemoval(const SurfaceDetail& detail, HumanAppearanceReport& outReport) noexcept
{
    outReport.Choice = detail.Id;
    outReport.RepairChoice = detail.Id;
    outReport.RepairValue = 0;
    outReport.HasRepair = true;
}

const HumanMapInput* FindMapInput(BorrowedView<const HumanMapInput> maps, std::string_view file) noexcept
{
    for (usize i = 0; i < maps.GetSize(); ++i)
    {
        if (maps[i].File == file)
        {
            return &maps[i];
        }
    }
    return nullptr;
}

// Check one map against its use and connect its bytes. An optional detail offers its own removal as the repair.
GenerationStatus ConnectMap(const HumanAppearanceInputs& inputs,
                            const MapUse& use,
                            AppearanceInputs& inoutParsed,
                            HumanAppearanceReport& outReport) noexcept
{
    const SurfaceModel& surface = inoutParsed.Surface;
    const SurfaceMap& map = surface.Maps[use.Map];
    const HumanMapInput* const inputOrNull = FindMapInput(inputs.Maps, map.File.View());
    const bool isAdmitted = inputOrNull != nullptr && inputOrNull->Bytes.IsValid() == true &&
                            inputOrNull->Bytes.GetSize() <= MAX_HUMAN_MAP_BYTES;
    MapTexels texels;
    HumanAppearanceIssue issue = HumanAppearanceIssue::None;
    if (map.UvRevision.View() != use.UvRevision.View())
    {
        issue = HumanAppearanceIssue::WrongUvRevision;
        outReport.ExpectedUvRevision = use.UvRevision;
        outReport.FoundUvRevision = map.UvRevision;
    }
    else if (map.IsSrgb != use.IsSrgb || map.Channels != use.Channels)
    {
        issue = HumanAppearanceIssue::WrongEncoding;
    }
    else if (inputOrNull == nullptr)
    {
        issue = HumanAppearanceIssue::MissingMap;
    }
    else if (isAdmitted == true && ComputeGenerationDigest(inputOrNull->Bytes) != map.Content)
    {
        issue = HumanAppearanceIssue::ChangedMap;
    }
    // The details share the roughness map's size, because one texture combines them.
    else if (isAdmitted == false || TryReadMapTexels(inputOrNull->Bytes, map.Size, map.Channels, texels) == false ||
             (use.Detail != NO_INDEX && map.Size != surface.Maps[surface.RoughnessMap].Size))
    {
        issue = HumanAppearanceIssue::InvalidMap;
    }
    if (issue == HumanAppearanceIssue::None)
    {
        inoutParsed.Maps[use.Map] = inputOrNull->Bytes;
        return GenerationStatus::Success;
    }
    outReport.Issue = issue;
    outReport.Document = HumanAppearanceDocument::Map;
    DescribeMap(map, use.Slot, outReport);
    if (use.Detail != NO_INDEX)
    {
        OfferRemoval(surface.Details[use.Detail], outReport);
    }
    return GenerationStatus::ConstraintFailed;
}

GenerationStatus ConnectMaps(const HumanAppearanceInputs& inputs,
                             AppearanceInputs& inoutParsed,
                             HumanAppearanceReport& outReport) noexcept
{
    const SurfaceModel& surface = inoutParsed.Surface;
    const AppearanceChoices& choices = inoutParsed.Choices;
    for (uint32 i = 0; i < surface.Details.GetSize(); ++i)
    {
        if (choices.Strengths[i] == 0)
        {
            continue;
        }
        const MapUse use{surface.Details[i].Map, HumanSlot::Skin, surface.UvRevision, false, 1, i};
        const GenerationStatus status = ConnectMap(inputs, use, inoutParsed, outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
        inoutParsed.UsedDetails[inoutParsed.UsedDetailCount] = i;
        ++inoutParsed.UsedDetailCount;
    }
    // Roughness, normals and both irises.
    constexpr usize REQUIRED_MAPS = 4;
    const StaticArray<MapUse, REQUIRED_MAPS> uses{{
        {surface.RoughnessMap, HumanSlot::Skin, surface.UvRevision, false, 1, NO_INDEX},
        {surface.NormalMap, HumanSlot::Skin, surface.UvRevision, false, COLOR_CHANNELS, NO_INDEX},
        {surface.Irises[choices.LeftIris].Map,
         HumanSlot::LeftEye,
         surface.EyeUvRevision,
         true,
         COLOR_CHANNELS,
         NO_INDEX},
        {surface.Irises[choices.RightIris].Map,
         HumanSlot::RightEye,
         surface.EyeUvRevision,
         true,
         COLOR_CHANNELS,
         NO_INDEX},
    }};
    for (const MapUse& use : uses)
    {
        const GenerationStatus status = ConnectMap(inputs, use, inoutParsed, outReport);
        if (status != GenerationStatus::Success)
        {
            return status;
        }
    }
    return GenerationStatus::Success;
}

// Validate the face inputs, re-evaluate the identity and require it to match the accepted face.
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

GenerationStatus ReadInputs(const HumanAppearanceInputs& inputs,
                            const HumanFace& face,
                            AppearanceInputs& outParsed,
                            HumanAppearanceReport& outReport) noexcept
{
    GenerationStatus status = ReadShapedFace(inputs.Face, face, outParsed.Face, outParsed.Shaped, outReport);
    if (status == GenerationStatus::Success)
    {
        status = TryReadSurface(inputs.Surface, outParsed.Face, inputs.SurfaceMesh, outParsed.Surface, outReport);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadAppearance(inputs.Appearance, outParsed.Surface, outParsed.Choices, outReport);
    }
    return status == GenerationStatus::Success ? ConnectMaps(inputs, outParsed, outReport) : status;
}

bool TryGetNeutralAnchors(const FaceModel& model, Array<Vector3d>& outAnchors) noexcept
{
    Array<Vector3d> features;
    for (const FaceFeature& feature : model.Features)
    {
        if (features.TryAdd(feature.Position) == false)
        {
            return false;
        }
    }
    return TryJoinAnchors(model.Points, features, outAnchors);
}

GenerationDigest DigestRig(const AppearanceInputs& parsed) noexcept
{
    GenerationByteWriter writer;
    writer.WriteDigest(parsed.Face.Model.Topology);
    for (const FamilyGuide& guide : parsed.Face.Family.Guides)
    {
        WriteText(guide.Name, writer);
        writer.WriteUInt32(guide.Parent);
        WriteVector(guide.Position, writer);
    }
    WritePoints(parsed.Shaped.Features, writer);
    return writer.HasFailed() == true ? GenerationDigest{} : writer.ComputeDigest();
}

Pigmentation ResolvePigmentation(const AppearanceInputs& parsed) noexcept
{
    const SurfaceModel& surface = parsed.Surface;
    Pigmentation pigmentation;
    pigmentation.BaseColor = surface.Tones[parsed.Choices.Tone].BaseColor;
    pigmentation.DetailCount = parsed.UsedDetailCount;
    for (usize i = 0; i < parsed.UsedDetailCount; ++i)
    {
        const uint32 detail = parsed.UsedDetails[i];
        const float64 strength = parsed.Choices.Strengths[detail];
        const Vector3d tint = surface.Details[detail].Tint;
        pigmentation.Tints[i] = {1 - (strength * (1 - tint.X)),
                                 1 - (strength * (1 - tint.Y)),
                                 1 - (strength * (1 - tint.Z))};
    }
    return pigmentation;
}

HumanSlotAssignment& GetSlot(HumanAppearance& inoutAppearance, HumanSlot slot) noexcept
{
    return inoutAppearance.Slots[static_cast<usize>(slot)];
}

// The recipe's choices and factors, before the meshes and textures exist.
HumanAppearance ResolveAssignments(const AppearanceInputs& parsed) noexcept
{
    const SurfaceModel& surface = parsed.Surface;
    const AppearanceChoices& choices = parsed.Choices;
    HumanAppearance appearance;
    const SurfaceTone& tone = surface.Tones[choices.Tone];
    HumanSlotAssignment& skin = GetSlot(appearance, HumanSlot::Skin);
    skin.Choice = tone.Id;
    skin.BaseColor = {1, 1, 1};
    skin.Roughness = 1;
    skin.ScatteringDistance = tone.ScatteringDistance;
    HumanSlotAssignment& left = GetSlot(appearance, HumanSlot::LeftEye);
    left.Choice = surface.Irises[choices.LeftIris].Id;
    HumanSlotAssignment& right = GetSlot(appearance, HumanSlot::RightEye);
    right.Choice = surface.Irises[choices.RightIris].Id;
    for (HumanSlotAssignment* eye : {&left, &right})
    {
        eye->BaseColor = {1, 1, 1};
        eye->Roughness = surface.EyeRoughness;
    }
    HumanSlotAssignment& teeth = GetSlot(appearance, HumanSlot::Teeth);
    teeth.Choice = surface.Teeth[choices.Teeth].Id;
    teeth.BaseColor = surface.Teeth[choices.Teeth].BaseColor;
    teeth.Roughness = surface.Teeth[choices.Teeth].Roughness;
    HumanSlotAssignment& gums = GetSlot(appearance, HumanSlot::Gums);
    gums.Choice = surface.Gums[choices.Gums].Id;
    gums.BaseColor = surface.Gums[choices.Gums].BaseColor;
    gums.Roughness = surface.Gums[choices.Gums].Roughness;
    appearance.Eye = surface.Eye;
    appearance.UvRevision = surface.UvRevision;
    appearance.EyeUvRevision = surface.EyeUvRevision;
    appearance.DetailCount = surface.Details.GetSize();
    for (usize i = 0; i < surface.Details.GetSize(); ++i)
    {
        appearance.Details[i] = {surface.Details[i].Id, choices.Strengths[i]};
    }
    return appearance;
}

void WriteDefinitionParameters(const AppearanceInputs& parsed,
                               const HumanAppearance& appearance,
                               GenerationByteWriter& outWriter) noexcept
{
    const SurfaceModel& surface = parsed.Surface;
    const FamilyModel& family = parsed.Face.Family;
    for (std::string_view text : {family.Family,
                                  family.Attribution,
                                  family.License,
                                  parsed.Face.Model.Face.View(),
                                  surface.Surface.View(),
                                  surface.UvRevision.View(),
                                  surface.EyeUvRevision.View(),
                                  surface.Attribution.View(),
                                  surface.License.View()})
    {
        WriteText(text, outWriter);
    }
    outWriter.WriteUInt64(surface.Revision);
    for (const HumanSlotAssignment& slot : appearance.Slots)
    {
        WriteText(slot.Choice.View(), outWriter);
        WriteVector(slot.BaseColor, outWriter);
        WriteFloat(slot.Roughness, outWriter);
        WriteVector(slot.ScatteringDistance, outWriter);
    }
    for (usize i = 0; i < appearance.DetailCount; ++i)
    {
        WriteText(appearance.Details[i].Detail.View(), outWriter);
        WriteFloat(appearance.Details[i].Strength, outWriter);
    }
    for (float64 value : {appearance.Eye.CorneaIndex,
                          appearance.Eye.IrisRadius,
                          appearance.Eye.LimbusRadius,
                          appearance.Eye.IrisDepth,
                          appearance.Eye.Wetness})
    {
        WriteFloat(value, outWriter);
    }
}

using Plan = StaticArray<GenerationStage, PLAN_STAGES>;

/// The kernels of one cook, kept until its report is written.
struct PlanKernels final
{
    LayoutKernel Layout;
    GeometryKernel Geometry;
    ColorKernel Color;
    TextureKernel Roughness;
    TextureKernel Normal;
    TextureKernel LeftIris;
    TextureKernel RightIris;
    DefinitionKernel Definition;
};

bool TrySetParameters(const GenerationByteWriter& writer, GenerationStage& inoutStage) noexcept
{
    return writer.HasFailed() == false && inoutStage.Parameters.TryAddRange(writer.GetBytes()) == true;
}

bool TryConnectAsset(const AppearanceInputs& parsed, uint32 map, GenerationStage& inoutStage) noexcept
{
    return inoutStage.Assets.TryAdd({map, parsed.Maps[map]});
}

bool TryAddTextureStage(const AppearanceInputs& parsed,
                        HumanTexture texture,
                        uint32 map,
                        float64 limit,
                        GenerationStage& inoutStage) noexcept
{
    GenerationByteWriter writer;
    WriteTextureParameters(parsed.Surface.Maps[map].Size, texture, limit, writer);
    return TrySetParameters(writer, inoutStage) == true && TryConnectAsset(parsed, map, inoutStage) == true;
}

bool TryAddGeometryStages(const AppearanceInputs& parsed, Plan& inoutPlan) noexcept
{
    const SurfaceModel& surface = parsed.Surface;
    Array<Vector3d> neutral;
    if (TryGetNeutralAnchors(parsed.Face.Model, neutral) == false)
    {
        return false;
    }
    GenerationByteWriter layout;
    WriteFloat(surface.Tolerances.MinimumMetresPerUv, layout);
    WriteFloat(surface.Tolerances.MaximumMetresPerUv, layout);
    WritePoints(neutral, layout);
    WriteSurfacePart(surface.Parts[SKIN_PART], layout);
    GenerationByteWriter geometry;
    geometry.WriteDigest(DigestRig(parsed));
    WriteFloat(surface.Tolerances.MinimumNormalAlignment, geometry);
    WritePoints(neutral, geometry);
    WritePoints(parsed.Shaped.Points, geometry);
    WritePoints(parsed.Shaped.Features, geometry);
    for (const SurfacePart& part : surface.Parts)
    {
        WriteSurfacePart(part, geometry);
    }
    return TrySetParameters(layout, inoutPlan[LAYOUT_INDEX]) == true &&
           TrySetParameters(geometry, inoutPlan[GEOMETRY_INDEX]) == true;
}

bool TryAddColorStage(const AppearanceInputs& parsed, GenerationStage& inoutStage) noexcept
{
    const SurfaceModel& surface = parsed.Surface;
    GenerationByteWriter writer;
    WriteColorParameters(surface.Maps[surface.RoughnessMap].Size,
                         ResolvePigmentation(parsed),
                         surface.Tolerances.ColorSeam,
                         writer);
    bool isAdded = TrySetParameters(writer, inoutStage);
    for (usize i = 0; i < parsed.UsedDetailCount && isAdded == true; ++i)
    {
        // Two details may share a mask, so the asset is named after the detail.
        const uint32 detail = parsed.UsedDetails[i];
        isAdded = inoutStage.Assets.TryAdd({detail, parsed.Maps[surface.Details[detail].Map]});
    }
    return isAdded;
}

bool TryBuildPlan(const AppearanceInputs& parsed,
                  const HumanAppearance& appearance,
                  PlanKernels& inoutKernels,
                  Plan& outPlan) noexcept
{
    const StaticArray<uint32, PLAN_STAGES> operators{{LAYOUT_OPERATOR,
                                                      GEOMETRY_OPERATOR,
                                                      COLOR_OPERATOR,
                                                      TEXTURE_OPERATOR,
                                                      TEXTURE_OPERATOR,
                                                      TEXTURE_OPERATOR,
                                                      TEXTURE_OPERATOR,
                                                      DEFINITION_OPERATOR}};
    const StaticArray<GenerationStageKernel*, PLAN_STAGES> kernels{{&inoutKernels.Layout,
                                                                    &inoutKernels.Geometry,
                                                                    &inoutKernels.Color,
                                                                    &inoutKernels.Roughness,
                                                                    &inoutKernels.Normal,
                                                                    &inoutKernels.LeftIris,
                                                                    &inoutKernels.RightIris,
                                                                    &inoutKernels.Definition}};
    for (usize i = 0; i < PLAN_STAGES; ++i)
    {
        outPlan[i].Scope = APPEARANCE_SCOPE;
        outPlan[i].Stage = static_cast<uint32>(i + 1);
        outPlan[i].Operator = operators[i];
        outPlan[i].OperatorVersion = APPEARANCE_VERSION;
        outPlan[i].Schema = APPEARANCE_VERSION;
        outPlan[i].KernelOrNull = kernels[i];
    }
    const SurfaceModel& surface = parsed.Surface;
    GenerationByteWriter definition;
    WriteDefinitionParameters(parsed, appearance, definition);
    if (TryAddGeometryStages(parsed, outPlan) == false || TryAddColorStage(parsed, outPlan[COLOR_INDEX]) == false ||
        TryAddTextureStage(parsed,
                           HumanTexture::SkinRoughness,
                           surface.RoughnessMap,
                           surface.Tolerances.RoughnessSeam,
                           outPlan[ROUGHNESS_INDEX]) == false ||
        TryAddTextureStage(parsed,
                           HumanTexture::SkinNormal,
                           surface.NormalMap,
                           surface.Tolerances.NormalSeamDegrees,
                           outPlan[NORMAL_INDEX]) == false ||
        TryAddTextureStage(parsed,
                           HumanTexture::LeftIris,
                           surface.Irises[parsed.Choices.LeftIris].Map,
                           0,
                           outPlan[LEFT_IRIS_INDEX]) == false ||
        TryAddTextureStage(parsed,
                           HumanTexture::RightIris,
                           surface.Irises[parsed.Choices.RightIris].Map,
                           0,
                           outPlan[RIGHT_IRIS_INDEX]) == false ||
        TrySetParameters(definition, outPlan[DEFINITION_INDEX]) == false)
    {
        return false;
    }
    for (usize i : {COLOR_INDEX, ROUGHNESS_INDEX, NORMAL_INDEX})
    {
        if (outPlan[i].Inputs.TryAdd(LAYOUT_INDEX) == false)
        {
            return false;
        }
    }
    for (usize i = GEOMETRY_INDEX; i < DEFINITION_INDEX; ++i)
    {
        if (outPlan[DEFINITION_INDEX].Inputs.TryAdd(i) == false)
        {
            return false;
        }
    }
    return true;
}

// The detail whose own mask differs most across the seams: removing it repairs a colour seam that no other input
// causes.
uint32 FindSeamDetail(const AppearanceInputs& parsed, Input layoutProduct) noexcept
{
    SurfaceLayout layout;
    const BorrowedView<const Input> products{&layoutProduct, 1};
    if (TryReadLayoutInput(products, layout) == false)
    {
        return NO_INDEX;
    }
    uint32 worstDetail = NO_INDEX;
    float64 worst = 0;
    for (usize i = 0; i < parsed.UsedDetailCount; ++i)
    {
        const uint32 detail = parsed.UsedDetails[i];
        const SurfaceMap& map = parsed.Surface.Maps[parsed.Surface.Details[detail].Map];
        MapTexels texels;
        SeamSample seam;
        if (TryReadMapTexels(parsed.Maps[parsed.Surface.Details[detail].Map], map.Size, 1, texels) == false)
        {
            continue;
        }
        const float64 value = MeasureColorSeam(layout.Seams, texels, seam) * parsed.Choices.Strengths[detail];
        if (value > worst)
        {
            worst = value;
            worstDetail = detail;
        }
    }
    return worstDetail;
}

void DescribeFailure(const AppearanceInputs& parsed,
                     const PlanKernels& kernels,
                     const GenerationCandidate& candidate,
                     HumanAppearanceReport& outReport) noexcept
{
    const StaticArray<const AppearanceKernel*, DEFINITION_INDEX> stages{{&kernels.Layout,
                                                                         &kernels.Geometry,
                                                                         &kernels.Color,
                                                                         &kernels.Roughness,
                                                                         &kernels.Normal,
                                                                         &kernels.LeftIris,
                                                                         &kernels.RightIris}};
    for (usize i = 0; i < stages.GetSize(); ++i)
    {
        const AppearanceFailure& failure = stages[i]->GetFailure();
        if (failure.Issue == HumanAppearanceIssue::None)
        {
            continue;
        }
        outReport.Issue = failure.Issue;
        outReport.Element = failure.Element;
        outReport.OtherElement = failure.OtherElement;
        outReport.Value = failure.Value;
        outReport.Limit = failure.Limit;
        outReport.Document = i == GEOMETRY_INDEX ? HumanAppearanceDocument::Face : HumanAppearanceDocument::SurfaceMesh;
        const SurfaceModel& surface = parsed.Surface;
        if (i == ROUGHNESS_INDEX || i == NORMAL_INDEX)
        {
            outReport.Document = HumanAppearanceDocument::Map;
            const uint32 map = i == ROUGHNESS_INDEX ? surface.RoughnessMap : surface.NormalMap;
            DescribeMap(surface.Maps[map], HumanSlot::Skin, outReport);
        }
        const uint32 detail =
            i == COLOR_INDEX ? FindSeamDetail(parsed, View(candidate.Products[LAYOUT_INDEX].Bytes)) : NO_INDEX;
        if (detail != NO_INDEX)
        {
            outReport.Document = HumanAppearanceDocument::Map;
            DescribeMap(surface.Maps[surface.Details[detail].Map], HumanSlot::Skin, outReport);
            OfferRemoval(surface.Details[detail], outReport);
        }
        return;
    }
}

// Fill the measured results and content digests from the ready products.
bool TryReadProducts(const Plan& plan, const GenerationCandidate& candidate, HumanAppearance& inoutAppearance) noexcept
{
    const auto getParameters = [&plan](usize index) noexcept -> GenerationDigest {
        return ComputeGenerationDigest(View(plan[index].Parameters));
    };
    const auto getProduct = [&candidate](usize index) noexcept -> Input {
        return View(candidate.Products[index].Bytes);
    };
    SurfaceLayout layout;
    GeometryHeader geometry;
    StaticArray<MeshSpan, HUMAN_SLOT_COUNT> meshes;
    StaticArray<TextureSpan, HUMAN_TEXTURE_COUNT> textures;
    bool isValid = TryReadLayout(getParameters(LAYOUT_INDEX), getProduct(LAYOUT_INDEX), layout) == true &&
                   TryReadGeometry(getParameters(GEOMETRY_INDEX), getProduct(GEOMETRY_INDEX), geometry, meshes) == true;
    for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
    {
        const usize stage = FIRST_TEXTURE_INDEX + i;
        isValid = isValid == true && TryReadTexture(getParameters(stage), getProduct(stage), textures[i]) == true;
    }
    if (isValid == false)
    {
        return false;
    }
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        inoutAppearance.Slots[i].VertexCount = meshes[i].VertexCount;
        inoutAppearance.Slots[i].TriangleCount = meshes[i].TriangleCount;
        inoutAppearance.Slots[i].Mesh = ComputeGenerationDigest(meshes[i].Bytes);
    }
    const auto getTexture = [&textures](HumanTexture texture) noexcept -> const TextureSpan& {
        return textures[static_cast<usize>(texture)];
    };
    HumanSlotAssignment& skin = GetSlot(inoutAppearance, HumanSlot::Skin);
    skin.ColorTexture = ComputeGenerationDigest(getTexture(HumanTexture::SkinColor).Texels);
    skin.RoughnessTexture = ComputeGenerationDigest(getTexture(HumanTexture::SkinRoughness).Texels);
    skin.NormalTexture = ComputeGenerationDigest(getTexture(HumanTexture::SkinNormal).Texels);
    GetSlot(inoutAppearance, HumanSlot::LeftEye).ColorTexture =
        ComputeGenerationDigest(getTexture(HumanTexture::LeftIris).Texels);
    GetSlot(inoutAppearance, HumanSlot::RightEye).ColorTexture =
        ComputeGenerationDigest(getTexture(HumanTexture::RightIris).Texels);
    HumanAppearanceQuality& quality = inoutAppearance.Quality;
    quality.MinimumMetresPerUv = layout.MinimumMetresPerUv;
    quality.MaximumMetresPerUv = layout.MaximumMetresPerUv;
    quality.SeamEdges = static_cast<uint32>(layout.Seams.GetSize() / SEAM_SAMPLES);
    quality.ColorSeam = getTexture(HumanTexture::SkinColor).Seam;
    quality.RoughnessSeam = getTexture(HumanTexture::SkinRoughness).Seam;
    quality.NormalSeamDegrees = getTexture(HumanTexture::SkinNormal).Seam;
    quality.MinimumNormalAlignment = geometry.MinimumNormalAlignment;
    inoutAppearance.FacePositions = geometry.FacePositions;
    inoutAppearance.Rig = geometry.Rig;
    inoutAppearance.Geometry = candidate.Products[GEOMETRY_INDEX].Output;
    inoutAppearance.Definition = candidate.Products[DEFINITION_INDEX].Output;
    return true;
}

// An accepted product and the parameter digest it starts with. Published products were validated against their stage.
Input GetAcceptedProduct(const GenerationManifest& accepted, usize index, GenerationDigest& outParameters) noexcept
{
    const GenerationProduct* const productOrNull =
        accepted.FindProduct(APPEARANCE_SCOPE, static_cast<uint32>(index + 1));
    if (accepted.Products.GetSize() != PLAN_STAGES || productOrNull == nullptr)
    {
        return {};
    }
    const Input product = View(productOrNull->Bytes);
    GenerationByteReader reader(product);
    outParameters = reader.ReadDigest();
    return product;
}

bool TryReadFloats(GenerationByteReader& inoutReader, usize count, Array<float32>& inoutValues) noexcept
{
    for (usize i = 0; i < count; ++i)
    {
        if (inoutValues.TryAdd(std::bit_cast<float32>(inoutReader.ReadUInt32())) == false)
        {
            return false;
        }
    }
    return true;
}

bool TryDecodeMesh(const MeshSpan& span, HumanSlotMesh& outMesh) noexcept
{
    GenerationByteReader reader(span.Bytes);
    outMesh.Origin = span.Origin;
    for (uint32 i = 0; i < span.VertexCount; ++i)
    {
        if (TryReadFloats(reader, FLOATS_PER_POSITION, outMesh.Positions) == false ||
            TryReadFloats(reader, FLOATS_PER_POSITION, outMesh.Normals) == false ||
            TryReadFloats(reader, FLOATS_PER_UV, outMesh.TextureCoordinates) == false)
        {
            return false;
        }
    }
    for (usize i = 0; i < usize{span.TriangleCount} * CORNERS; ++i)
    {
        if (outMesh.Indices.TryAdd(reader.ReadUInt32()) == false)
        {
            return false;
        }
    }
    return reader.IsAtEnd();
}
} // namespace

std::string_view GetHumanSlotName(HumanSlot slot) noexcept
{
    const usize index = static_cast<usize>(slot);
    return index < HUMAN_SLOT_COUNT ? SLOT_NAMES[index] : std::string_view{};
}

GenerationStatus TryListHumanMaps(foundation::BorrowedView<const uint8> surface,
                                  foundation::Array<ResourcePath>& outFiles,
                                  HumanAppearanceReport& outReport) noexcept
{
    HumanAppearanceReport report;
    SurfaceModel model;
    const GenerationStatus status = TryReadSurfaceManifest(surface, model, report);
    Array<ResourcePath> files;
    for (usize i = 0; status == GenerationStatus::Success && i < model.Maps.GetSize(); ++i)
    {
        if (files.TryAdd(model.Maps[i].File) == false)
        {
            outReport = {};
            return GenerationStatus::OutOfMemory;
        }
    }
    if (status == GenerationStatus::Success)
    {
        outFiles = Move(files);
    }
    outReport = report;
    return status;
}

GenerationStatus TryCookHumanAppearance(const HumanAppearanceInputs& inputs,
                                        const HumanFace& face,
                                        GenerationCoordinator& inoutCoordinator,
                                        GenerationTrace& inoutTrace,
                                        HumanAppearance& outAppearance,
                                        HumanAppearanceReport& outReport) noexcept
{
    HumanAppearanceReport report;
    AppearanceInputs parsed;
    GenerationStatus status = ReadInputs(inputs, face, parsed, report);
    if (status != GenerationStatus::Success)
    {
        outReport = report;
        return status;
    }
    HumanAppearance appearance = ResolveAssignments(parsed);
    PlanKernels kernels;
    Plan plan;
    if (TryBuildPlan(parsed, appearance, kernels, plan) == false)
    {
        outReport = report;
        return GenerationStatus::OutOfMemory;
    }
    const BorrowedView<const GenerationStage> stages{plan.GetData(), PLAN_STAGES};
    GenerationCandidate candidate;
    status = inoutCoordinator.TryBeginCandidate(stages, candidate);
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryRequestAll(stages, inoutTrace, candidate);
    }
    if (status == GenerationStatus::ConstraintFailed)
    {
        DescribeFailure(parsed, kernels, candidate, report);
    }
    if (status == GenerationStatus::Success && TryReadProducts(plan, candidate, appearance) == false)
    {
        status = GenerationStatus::OutOfMemory;
    }
    if (status == GenerationStatus::Success)
    {
        status = inoutCoordinator.TryPublish(candidate);
    }
    if (status == GenerationStatus::Success)
    {
        outAppearance = appearance;
        report = {};
    }
    else
    {
        inoutCoordinator.Reject(candidate);
    }
    outReport = report;
    return status;
}

bool TryReadHumanSlotMesh(const GenerationManifest& accepted, HumanSlot slot, HumanSlotMesh& outMesh) noexcept
{
    const usize index = static_cast<usize>(slot);
    GenerationDigest parameters;
    const Input product = GetAcceptedProduct(accepted, GEOMETRY_INDEX, parameters);
    GeometryHeader header;
    StaticArray<MeshSpan, HUMAN_SLOT_COUNT> spans;
    HumanSlotMesh mesh;
    if (index >= HUMAN_SLOT_COUNT || product.IsEmpty() == true ||
        TryReadGeometry(parameters, product, header, spans) == false || TryDecodeMesh(spans[index], mesh) == false)
    {
        return false;
    }
    outMesh = Move(mesh);
    return true;
}

bool TryReadHumanTexture(const GenerationManifest& accepted, HumanTexture texture, HumanTextureImage& outImage) noexcept
{
    const usize index = static_cast<usize>(texture);
    GenerationDigest parameters;
    TextureSpan span;
    if (index >= HUMAN_TEXTURE_COUNT)
    {
        return false;
    }
    const Input product = GetAcceptedProduct(accepted, FIRST_TEXTURE_INDEX + index, parameters);
    HumanTextureImage image;
    if (product.IsEmpty() == true || TryReadTexture(parameters, product, span) == false ||
        image.Texels.TryAddRange(span.Texels) == false)
    {
        return false;
    }
    image.Size = span.Size;
    image.IsSrgb = span.IsSrgb;
    outImage = Move(image);
    return true;
}

GenerationStatus TryPoseHumanAppearance(const HumanAppearanceInputs& inputs,
                                        foundation::BorrowedView<const uint8> pose,
                                        const HumanFace& face,
                                        foundation::StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& outMeshes,
                                        HumanAppearanceReport& outReport) noexcept
{
    HumanAppearanceReport report;
    HumanFacePose checked;
    GenerationStatus status = TryPoseHumanFace(inputs.Face, pose, face, checked, report.Face);
    if (status != GenerationStatus::Success)
    {
        if (report.Face.Issue != HumanFaceIssue::None)
        {
            report.Issue = HumanAppearanceIssue::InvalidFace;
            report.Document = HumanAppearanceDocument::Face;
        }
        outReport = report;
        return status;
    }
    FaceInputs parsed;
    FaceRequest expressions;
    SurfaceModel surface;
    FaceSurface shaped;
    status = TryReadFaceInputs(inputs.Face, parsed, report.Face);
    if (status == GenerationStatus::Success)
    {
        status = TryReadFaceRequest(pose, HumanFaceDocument::Pose, parsed.Model, expressions, report.Face);
    }
    if (status == GenerationStatus::Success)
    {
        status = TryReadSurface(inputs.Surface, parsed, inputs.SurfaceMesh, surface, report);
    }
    StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT> meshes;
    if (status == GenerationStatus::Success)
    {
        const FaceValues values = WithExpressions(parsed.Model, parsed.Identity, expressions.Values);
        const bool isBuilt = TryEvaluateFace(parsed.Model, values, shaped) == true &&
                             TryBuildSlotMeshes(surface.Parts, shaped.Points, shaped.Features, meshes) == true;
        status = isBuilt == true ? GenerationStatus::Success : GenerationStatus::OutOfMemory;
    }
    if (status == GenerationStatus::Success)
    {
        for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
        {
            outMeshes[i] = Move(meshes[i]);
        }
        report = {};
    }
    outReport = report;
    return status;
}
} // namespace ludus::content::procedural
