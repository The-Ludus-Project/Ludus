#include "human_export.h"

#include "png_encoder.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <bit>

// The scene follows the Khronos glTF 2.0 specification, section 3 (buffers, accessors, meshes, materials and cameras),
// and the KHR_lights_punctual extension: https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html
namespace ludus::content::procedural
{
namespace
{
using foundation::Array;
using foundation::float32;
using foundation::float64;
using foundation::StaticArray;
using foundation::math::Vector3d;
using foundation::parsing::JsonWriter;
using foundation::parsing::ParseStatus;

/// Text budget of the scene and of the record.
constexpr usize MAX_EXPORT_TEXT_BYTES = usize{32} * 1024;
constexpr usize POSITION_COMPONENTS = 3;
constexpr usize RGB_BYTES = 3;
constexpr usize RGBA_BYTES = 4;
constexpr uint8 OPAQUE = 0xFF;
constexpr usize ELEMENT_BYTES = 4;
/// Positions, normals, texture coordinates and indices.
constexpr usize ACCESSORS_PER_SLOT = 4;
/// glTF enumerants (sections 3.6.2 and 5.4): component types, buffer targets and the clamp-to-edge wrap mode.
constexpr uint64 GLTF_FLOAT = 5126;
constexpr uint64 GLTF_UNSIGNED_INT = 5125;
constexpr uint64 GLTF_ARRAY_BUFFER = 34962;
constexpr uint64 GLTF_ELEMENT_ARRAY_BUFFER = 34963;
constexpr uint64 GLTF_CLAMP_TO_EDGE = 33071;

/// A directional light of the fixed portrait setup.
struct PortraitLight final
{
    std::string_view Name;
    /// Travel direction in family space; normalised when written.
    Vector3d Direction;
    /// Linear Rec.709 colour.
    Vector3d Color;
    /// Illuminance in lux.
    float64 Intensity = 0;
};

constexpr usize PORTRAIT_LIGHT_COUNT = 3;
/// Warm key from the person's right, cool fill from the left and a light behind that shows the seam at the nape.
constexpr StaticArray<PortraitLight, PORTRAIT_LIGHT_COUNT> PORTRAIT_LIGHTS{{
    {"Key", {0.40, -0.83, -0.39}, {1, 0.91, 0.81}, 3.6},
    {"Fill", {-0.77, -0.12, -0.63}, {0.78, 0.88, 1}, 1.4},
    {"Back", {0.25, -0.35, 0.9}, {1, 0.96, 0.9}, 2.4},
}};
/// The portrait camera looks along -Z from 80 cm in front of the eyes.
constexpr Vector3d PORTRAIT_CAMERA{0, 1.63, 0.8};
constexpr float64 PORTRAIT_FIELD_OF_VIEW = 0.44;
constexpr float64 PORTRAIT_NEAR = 0.01;
constexpr float64 PORTRAIT_FAR = 10;

/// Texture indices follow HumanTexture.
uint64 GetTextureIndex(HumanTexture texture) noexcept
{
    return static_cast<uint64>(texture);
}

bool IsZero(const GenerationDigest& digest) noexcept
{
    return digest == GenerationDigest{};
}

/// Comma-separated JSON on top of the validated writer.
class RecordWriter final
{
public:
    explicit RecordWriter(Bytes& inoutStorage) noexcept : mWriter(inoutStorage.Data()) {}

    void Open(char bracket) noexcept
    {
        separate();
        mWriter.Raw({&bracket, 1});
        mIsFirst = true;
    }
    void Close(char bracket) noexcept
    {
        mWriter.Raw({&bracket, 1});
        mIsFirst = false;
    }
    /// Start a member; the next Value, Index or Open writes it.
    RecordWriter& Key(std::string_view name) noexcept
    {
        separate();
        mWriter.String(name);
        mWriter.Raw(":");
        mIsFirst = true;
        return *this;
    }
    void OpenKey(std::string_view name, char bracket) noexcept
    {
        Key(name);
        Open(bracket);
    }
    void Integer(std::string_view name, uint64 value) noexcept
    {
        Key(name);
        mWriter.Integer(value);
        mIsFirst = false;
    }
    void Number(std::string_view name, float64 value) noexcept
    {
        Key(name);
        Value(value);
    }
    void Value(float64 value) noexcept
    {
        separate();
        // Negative zero is not a distinct coordinate; writing it would make equal records differ.
        mWriter.Number(value == 0 ? 0 : value);
    }
    void Index(usize value) noexcept
    {
        separate();
        mWriter.Integer(value);
    }
    void Value(std::string_view value) noexcept
    {
        separate();
        mWriter.String(value);
    }
    void Vector(std::string_view name, const Vector3d& value) noexcept
    {
        OpenKey(name, '[');
        Value(value.X);
        Value(value.Y);
        Value(value.Z);
        Close(']');
    }
    void Digest(std::string_view name, const GenerationDigest& digest) noexcept
    {
        constexpr std::string_view HEXADECIMAL = "0123456789abcdef";
        constexpr usize HIGH_SHIFT = 4;
        constexpr usize LOW_MASK = 15;
        constexpr usize DIGEST_BYTES = sizeof(digest.Data);
        StaticArray<char, DIGEST_BYTES * 2> text{};
        for (usize i = 0; i < DIGEST_BYTES; ++i)
        {
            const usize value = digest.Data[i];
            text[i * 2] = HEXADECIMAL[value >> HIGH_SHIFT];
            text[(i * 2) + 1] = HEXADECIMAL[value & LOW_MASK];
        }
        Key(name).Value(std::string_view{text.GetData(), text.GetSize()});
    }
    /// Start the next element on its own line.
    void Break() noexcept
    {
        mIsBreakPending = true;
    }

    [[nodiscard]] bool TryFinish(Bytes& outText) noexcept
    {
        std::span<const uint8> written;
        Bytes text;
        if (mWriter.Finish(written) != ParseStatus::Ok || text.Resize(written.size()) == false)
        {
            return false;
        }
        for (usize i = 0; i < written.size(); ++i)
        {
            text.Data()[i] = written[i];
        }
        outText = foundation::Move(text);
        return true;
    }

private:
    void separate() noexcept
    {
        if (mIsFirst == false)
        {
            mWriter.Raw(",");
        }
        if (mIsBreakPending == true)
        {
            mWriter.Raw("\n");
        }
        mIsFirst = false;
        mIsBreakPending = false;
    }

    JsonWriter mWriter;
    bool mIsFirst = true;
    bool mIsBreakPending = false;
};

/// Append little-endian 32-bit words to a buffer sized in advance.
class WordWriter final
{
public:
    explicit WordWriter(Bytes& inoutBuffer) noexcept : mBuffer(inoutBuffer.Data()) {}

    void Write(uint32 value) noexcept
    {
        uint8 encoded[ELEMENT_BYTES]{};
        (void)foundation::TryWriteLittleEndian(value, encoded);
        for (uint8 byte : encoded)
        {
            mBuffer[mOffset] = byte;
            ++mOffset;
        }
    }
    void Write(const Array<float32>& values) noexcept
    {
        for (float32 value : values)
        {
            Write(std::bit_cast<uint32>(value));
        }
    }

private:
    std::span<uint8> mBuffer;
    usize mOffset = 0;
};

void WriteTexture(RecordWriter& inoutWriter, std::string_view name, HumanTexture texture) noexcept
{
    inoutWriter.OpenKey(name, '{');
    inoutWriter.Integer("index", GetTextureIndex(texture));
    inoutWriter.Close('}');
}

void WriteMaterial(RecordWriter& inoutWriter, HumanSlot slot, const HumanSlotAssignment& assignment) noexcept
{
    inoutWriter.Break();
    inoutWriter.Open('{');
    inoutWriter.Key("name").Value(GetHumanSlotName(slot));
    inoutWriter.OpenKey("pbrMetallicRoughness", '{');
    if (IsZero(assignment.ColorTexture) == false)
    {
        const HumanTexture texture = slot == HumanSlot::Skin      ? HumanTexture::SkinColor
                                     : slot == HumanSlot::LeftEye ? HumanTexture::LeftIris
                                                                  : HumanTexture::RightIris;
        WriteTexture(inoutWriter, "baseColorTexture", texture);
    }
    inoutWriter.OpenKey("baseColorFactor", '[');
    inoutWriter.Value(assignment.BaseColor.X);
    inoutWriter.Value(assignment.BaseColor.Y);
    inoutWriter.Value(assignment.BaseColor.Z);
    inoutWriter.Value(1);
    inoutWriter.Close(']');
    inoutWriter.Integer("metallicFactor", 0);
    inoutWriter.Number("roughnessFactor", assignment.Roughness);
    if (IsZero(assignment.RoughnessTexture) == false)
    {
        WriteTexture(inoutWriter, "metallicRoughnessTexture", HumanTexture::SkinRoughness);
    }
    inoutWriter.Close('}');
    if (IsZero(assignment.NormalTexture) == false)
    {
        WriteTexture(inoutWriter, "normalTexture", HumanTexture::SkinNormal);
    }
    inoutWriter.Close('}');
}

void WriteAccessor(RecordWriter& inoutWriter,
                   usize view,
                   uint64 componentType,
                   usize count,
                   std::string_view type,
                   const Array<float32>* boundsOrNull = nullptr) noexcept
{
    inoutWriter.Break();
    inoutWriter.Open('{');
    inoutWriter.Integer("bufferView", view);
    inoutWriter.Integer("componentType", componentType);
    inoutWriter.Integer("count", count);
    inoutWriter.Key("type").Value(type);
    if (boundsOrNull != nullptr && boundsOrNull->IsEmpty() == false)
    {
        const Array<float32>& positions = *boundsOrNull;
        for (const bool isMaximum : {false, true})
        {
            inoutWriter.OpenKey(isMaximum == true ? "max" : "min", '[');
            for (usize axis = 0; axis < POSITION_COMPONENTS; ++axis)
            {
                float32 bound = positions[axis];
                for (usize i = axis; i < positions.GetSize(); i += POSITION_COMPONENTS)
                {
                    const bool isOutside = isMaximum == true ? positions[i] > bound : positions[i] < bound;
                    bound = isOutside == true ? positions[i] : bound;
                }
                inoutWriter.Value(static_cast<float64>(bound));
            }
            inoutWriter.Close(']');
        }
    }
    inoutWriter.Close('}');
}

/// Rotate -Z, the direction a punctual light shines, onto a travel direction by the shortest arc.
void WriteLightNode(RecordWriter& inoutWriter, usize index) noexcept
{
    const PortraitLight& light = PORTRAIT_LIGHTS[index];
    const float64 length = foundation::math::Length(light.Direction);
    const Vector3d direction = light.Direction * (1 / length);
    const float64 cosine = foundation::math::Sqrt((1 - direction.Z) / 2);
    inoutWriter.Break();
    inoutWriter.Open('{');
    inoutWriter.Key("name").Value(light.Name);
    inoutWriter.OpenKey("rotation", '[');
    inoutWriter.Value(direction.Y / (2 * cosine));
    inoutWriter.Value(-direction.X / (2 * cosine));
    inoutWriter.Value(0);
    inoutWriter.Value(cosine);
    inoutWriter.Close(']');
    inoutWriter.OpenKey("extensions", '{');
    inoutWriter.OpenKey("KHR_lights_punctual", '{');
    inoutWriter.Integer("light", index);
    inoutWriter.Close('}');
    inoutWriter.Close('}');
    inoutWriter.Close('}');
}

void WriteNodes(RecordWriter& inoutWriter, const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes) noexcept
{
    inoutWriter.Integer("scene", 0);
    inoutWriter.OpenKey("scenes", '[');
    inoutWriter.Open('{');
    inoutWriter.OpenKey("nodes", '[');
    // The slots, the lights and the camera.
    for (usize i = 0; i < HUMAN_SLOT_COUNT + PORTRAIT_LIGHT_COUNT + 1; ++i)
    {
        inoutWriter.Index(i);
    }
    inoutWriter.Close(']');
    inoutWriter.Close('}');
    inoutWriter.Close(']');
    inoutWriter.OpenKey("nodes", '[');
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        inoutWriter.Break();
        inoutWriter.Open('{');
        inoutWriter.Key("name").Value(GetHumanSlotName(static_cast<HumanSlot>(i)));
        inoutWriter.Integer("mesh", i);
        inoutWriter.Vector("translation", meshes[i].Origin);
        inoutWriter.Close('}');
    }
    for (usize i = 0; i < PORTRAIT_LIGHT_COUNT; ++i)
    {
        WriteLightNode(inoutWriter, i);
    }
    inoutWriter.Break();
    inoutWriter.Open('{');
    inoutWriter.Key("name").Value(std::string_view{"Portrait camera"});
    inoutWriter.Integer("camera", 0);
    inoutWriter.Vector("translation", PORTRAIT_CAMERA);
    inoutWriter.Close('}');
    inoutWriter.Close(']');
}

void WriteLightsAndCamera(RecordWriter& inoutWriter) noexcept
{
    inoutWriter.OpenKey("extensionsUsed", '[');
    inoutWriter.Value(std::string_view{"KHR_lights_punctual"});
    inoutWriter.Close(']');
    inoutWriter.OpenKey("extensions", '{');
    inoutWriter.OpenKey("KHR_lights_punctual", '{');
    inoutWriter.OpenKey("lights", '[');
    for (const PortraitLight& light : PORTRAIT_LIGHTS)
    {
        inoutWriter.Break();
        inoutWriter.Open('{');
        inoutWriter.Key("name").Value(light.Name);
        inoutWriter.Key("type").Value(std::string_view{"directional"});
        inoutWriter.Vector("color", light.Color);
        inoutWriter.Number("intensity", light.Intensity);
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.Close('}');
    inoutWriter.Close('}');
    inoutWriter.OpenKey("cameras", '[');
    inoutWriter.Open('{');
    inoutWriter.Key("type").Value(std::string_view{"perspective"});
    inoutWriter.OpenKey("perspective", '{');
    inoutWriter.Number("yfov", PORTRAIT_FIELD_OF_VIEW);
    inoutWriter.Number("znear", PORTRAIT_NEAR);
    inoutWriter.Number("zfar", PORTRAIT_FAR);
    inoutWriter.Close('}');
    inoutWriter.Close('}');
    inoutWriter.Close(']');
}

void WriteMeshes(RecordWriter& inoutWriter, const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes) noexcept
{
    inoutWriter.OpenKey("meshes", '[');
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        const usize accessor = i * ACCESSORS_PER_SLOT;
        inoutWriter.Break();
        inoutWriter.Open('{');
        inoutWriter.Key("name").Value(GetHumanSlotName(static_cast<HumanSlot>(i)));
        inoutWriter.OpenKey("primitives", '[');
        inoutWriter.Open('{');
        inoutWriter.OpenKey("attributes", '{');
        inoutWriter.Integer("POSITION", accessor);
        inoutWriter.Integer("NORMAL", accessor + 1);
        inoutWriter.Integer("TEXCOORD_0", accessor + 2);
        inoutWriter.Close('}');
        inoutWriter.Integer("indices", accessor + ACCESSORS_PER_SLOT - 1);
        inoutWriter.Integer("material", i);
        inoutWriter.Close('}');
        inoutWriter.Close(']');
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.OpenKey("accessors", '[');
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        const usize view = i * ACCESSORS_PER_SLOT;
        const HumanSlotMesh& mesh = meshes[i];
        const usize vertices = mesh.Positions.GetSize() / POSITION_COMPONENTS;
        WriteAccessor(inoutWriter, view, GLTF_FLOAT, vertices, "VEC3", &mesh.Positions);
        WriteAccessor(inoutWriter, view + 1, GLTF_FLOAT, vertices, "VEC3");
        WriteAccessor(inoutWriter, view + 2, GLTF_FLOAT, vertices, "VEC2");
        WriteAccessor(inoutWriter, view + ACCESSORS_PER_SLOT - 1, GLTF_UNSIGNED_INT, mesh.Indices.GetSize(), "SCALAR");
    }
    inoutWriter.Close(']');
}

void WriteBuffer(RecordWriter& inoutWriter, const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes) noexcept
{
    usize offset = 0;
    inoutWriter.OpenKey("bufferViews", '[');
    for (const HumanSlotMesh& mesh : meshes)
    {
        const StaticArray<usize, ACCESSORS_PER_SLOT> counts{{mesh.Positions.GetSize(),
                                                             mesh.Normals.GetSize(),
                                                             mesh.TextureCoordinates.GetSize(),
                                                             mesh.Indices.GetSize()}};
        for (usize i = 0; i < ACCESSORS_PER_SLOT; ++i)
        {
            inoutWriter.Break();
            inoutWriter.Open('{');
            inoutWriter.Integer("buffer", 0);
            inoutWriter.Integer("byteOffset", offset);
            inoutWriter.Integer("byteLength", counts[i] * ELEMENT_BYTES);
            inoutWriter.Integer("target", i + 1 == ACCESSORS_PER_SLOT ? GLTF_ELEMENT_ARRAY_BUFFER : GLTF_ARRAY_BUFFER);
            inoutWriter.Close('}');
            offset += counts[i] * ELEMENT_BYTES;
        }
    }
    inoutWriter.Close(']');
    inoutWriter.OpenKey("buffers", '[');
    inoutWriter.Open('{');
    inoutWriter.Key("uri").Value(HUMAN_EXPORT_BUFFER);
    inoutWriter.Integer("byteLength", offset);
    inoutWriter.Close('}');
    inoutWriter.Close(']');
}

void WriteTextures(RecordWriter& inoutWriter) noexcept
{
    inoutWriter.OpenKey("samplers", '[');
    inoutWriter.Open('{');
    inoutWriter.Integer("wrapS", GLTF_CLAMP_TO_EDGE);
    inoutWriter.Integer("wrapT", GLTF_CLAMP_TO_EDGE);
    inoutWriter.Close('}');
    inoutWriter.Close(']');
    inoutWriter.OpenKey("textures", '[');
    for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
    {
        inoutWriter.Open('{');
        inoutWriter.Integer("source", i);
        inoutWriter.Integer("sampler", 0);
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
    inoutWriter.OpenKey("images", '[');
    for (usize i = 0; i < HUMAN_TEXTURE_COUNT; ++i)
    {
        inoutWriter.Open('{');
        inoutWriter.Key("uri").Value(GetHumanTextureFile(static_cast<HumanTexture>(i)));
        inoutWriter.Close('}');
    }
    inoutWriter.Close(']');
}

void WriteQuality(RecordWriter& inoutWriter, const HumanAppearanceQuality& quality) noexcept
{
    inoutWriter.OpenKey("quality", '{');
    inoutWriter.Number("minimumMetresPerUv", quality.MinimumMetresPerUv);
    inoutWriter.Number("maximumMetresPerUv", quality.MaximumMetresPerUv);
    inoutWriter.Integer("seamEdges", quality.SeamEdges);
    inoutWriter.Number("colorSeam", quality.ColorSeam);
    inoutWriter.Number("roughnessSeam", quality.RoughnessSeam);
    inoutWriter.Number("normalSeamDegrees", quality.NormalSeamDegrees);
    inoutWriter.Number("minimumNormalAlignment", quality.MinimumNormalAlignment);
    inoutWriter.Close('}');
}

void WriteSlot(RecordWriter& inoutWriter, HumanSlot slot, const HumanSlotAssignment& assignment) noexcept
{
    inoutWriter.Break();
    inoutWriter.Open('{');
    inoutWriter.Key("slot").Value(GetHumanSlotName(slot));
    inoutWriter.Key("choice").Value(assignment.Choice.View());
    inoutWriter.Vector("baseColor", assignment.BaseColor);
    inoutWriter.Number("roughness", assignment.Roughness);
    inoutWriter.Vector("scatteringDistanceMetres", assignment.ScatteringDistance);
    inoutWriter.Integer("vertices", assignment.VertexCount);
    inoutWriter.Integer("triangles", assignment.TriangleCount);
    inoutWriter.Digest("meshSha256", assignment.Mesh);
    if (IsZero(assignment.ColorTexture) == false)
    {
        inoutWriter.Digest("colorSha256", assignment.ColorTexture);
    }
    if (IsZero(assignment.RoughnessTexture) == false)
    {
        inoutWriter.Digest("roughnessSha256", assignment.RoughnessTexture);
    }
    if (IsZero(assignment.NormalTexture) == false)
    {
        inoutWriter.Digest("normalSha256", assignment.NormalTexture);
    }
    inoutWriter.Close('}');
}
} // namespace

std::string_view GetHumanTextureFile(HumanTexture texture) noexcept
{
    switch (texture)
    {
        case HumanTexture::SkinColor:
            return "skin-color.png";
        case HumanTexture::SkinRoughness:
            return "skin-roughness.png";
        case HumanTexture::SkinNormal:
            return "skin-normal.png";
        case HumanTexture::LeftIris:
            return "eye-left.png";
        default:
            return "eye-right.png";
    }
}

bool TryPackHumanBuffer(const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes, Bytes& outBuffer) noexcept
{
    usize words = 0;
    for (const HumanSlotMesh& mesh : meshes)
    {
        words += mesh.Positions.GetSize() + mesh.Normals.GetSize() + mesh.TextureCoordinates.GetSize() +
                 mesh.Indices.GetSize();
    }
    Bytes buffer;
    if (buffer.Resize(words * ELEMENT_BYTES) == false)
    {
        return false;
    }
    WordWriter writer(buffer);
    for (const HumanSlotMesh& mesh : meshes)
    {
        writer.Write(mesh.Positions);
        writer.Write(mesh.Normals);
        writer.Write(mesh.TextureCoordinates);
        for (uint32 index : mesh.Indices)
        {
            writer.Write(index);
        }
    }
    outBuffer = foundation::Move(buffer);
    return true;
}

bool TryEncodeHumanTexture(const HumanTextureImage& image, Bytes& outPng) noexcept
{
    const usize texels = usize{image.Size} * image.Size;
    usize encoded = 0;
    Bytes pixels;
    Bytes text;
    if (image.Texels.GetSize() != texels * RGB_BYTES || png::TryGetPngBytes(image.Size, image.Size, encoded) == false ||
        pixels.Resize(texels * RGBA_BYTES) == false || text.Resize(encoded) == false)
    {
        return false;
    }
    for (usize i = 0; i < texels; ++i)
    {
        for (usize channel = 0; channel < RGB_BYTES; ++channel)
        {
            pixels.Data()[(i * RGBA_BYTES) + channel] = image.Texels[(i * RGB_BYTES) + channel];
        }
        pixels.Data()[(i * RGBA_BYTES) + RGB_BYTES] = OPAQUE;
    }
    if (png::TryEncodePng({pixels.Data().data(), pixels.Data().size()},
                          usize{image.Size} * RGBA_BYTES,
                          image.Size,
                          image.Size,
                          {text.Data().data(), text.Data().size()}) == false)
    {
        return false;
    }
    outPng = foundation::Move(text);
    return true;
}

bool TryWriteHumanScene(const HumanAppearance& appearance,
                        const StaticArray<HumanSlotMesh, HUMAN_SLOT_COUNT>& meshes,
                        Bytes& outScene) noexcept
{
    Bytes storage;
    if (storage.Resize(MAX_EXPORT_TEXT_BYTES) == false)
    {
        return false;
    }
    RecordWriter writer(storage);
    writer.Open('{');
    writer.OpenKey("asset", '{');
    writer.Key("version").Value(std::string_view{"2.0"});
    writer.Key("generator").Value(std::string_view{"ludus_export_human"});
    writer.Close('}');
    WriteNodes(writer, meshes);
    WriteLightsAndCamera(writer);
    WriteMeshes(writer, meshes);
    writer.OpenKey("materials", '[');
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        WriteMaterial(writer, static_cast<HumanSlot>(i), appearance.Slots[i]);
    }
    writer.Close(']');
    WriteTextures(writer);
    WriteBuffer(writer, meshes);
    writer.Close('}');
    return writer.TryFinish(outScene);
}

bool TryWriteHumanRecord(const HumanAppearance& appearance, Bytes& outRecord) noexcept
{
    Bytes storage;
    if (storage.Resize(MAX_EXPORT_TEXT_BYTES) == false)
    {
        return false;
    }
    RecordWriter writer(storage);
    writer.Open('{');
    writer.Integer("schema", 1);
    writer.Key("uvRevision").Value(appearance.UvRevision.View());
    writer.Key("eyeUvRevision").Value(appearance.EyeUvRevision.View());
    writer.OpenKey("slots", '[');
    for (usize i = 0; i < HUMAN_SLOT_COUNT; ++i)
    {
        WriteSlot(writer, static_cast<HumanSlot>(i), appearance.Slots[i]);
    }
    writer.Close(']');
    writer.Break();
    writer.OpenKey("details", '{');
    for (usize i = 0; i < appearance.DetailCount; ++i)
    {
        writer.Number(appearance.Details[i].Detail.View(), appearance.Details[i].Strength);
    }
    writer.Close('}');
    writer.Break();
    writer.OpenKey("eye", '{');
    writer.Number("corneaIndex", appearance.Eye.CorneaIndex);
    writer.Number("irisRadius", appearance.Eye.IrisRadius);
    writer.Number("limbusRadius", appearance.Eye.LimbusRadius);
    writer.Number("irisDepth", appearance.Eye.IrisDepth);
    writer.Number("wetness", appearance.Eye.Wetness);
    writer.Close('}');
    writer.Break();
    WriteQuality(writer, appearance.Quality);
    writer.Break();
    writer.Digest("facePositionsSha256", appearance.FacePositions);
    writer.Digest("rigSha256", appearance.Rig);
    writer.Digest("geometrySha256", appearance.Geometry);
    writer.Digest("definitionSha256", appearance.Definition);
    writer.Close('}');
    return writer.TryFinish(outRecord);
}
} // namespace ludus::content::procedural
