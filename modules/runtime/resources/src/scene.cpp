#include <ludus/runtime/resources/scene.h>

#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/terrain_layers.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <atomic>
#include <cstring>
#include <new>

namespace ludus::resources
{
// Thanks to James Boer, "Resource and Memory Management", Game Programming Gems 1,
// section 1.7, pp. 80-87, for retaining metadata independently of payload residency
// and explicit lifetime holds. See docs/architecture/resource-management-reference-review.md.
// This original aggregate CPU adapter owns no GPU objects. Project-level exact
// artifact/dependency contracts: docs/architecture/resource-management.md.
namespace
{
namespace math = foundation::math;
namespace format = content::scene_format;
// The decoded in-memory types must hold exactly the LUSCN wire components.
static_assert(sizeof(format::VertexRecord) == 2 * sizeof(math::Vector3) + sizeof(math::Vector2));
static_assert(sizeof(format::ObjectRecord::Linear) == sizeof(math::Affine3::Columns) &&
              sizeof(format::ObjectRecord::Translation) == sizeof(math::Affine3::Translation));
static_assert(sizeof(format::Header::Eye) == sizeof(math::Vector3));
/// Largest decoded definition an adapter binds: every admitted bundle's arrays, which
/// are no larger than their wire records, plus the per-record container headers.
constexpr uint64 MAX_RESIDENT_SCENE_BYTES = uint64{640} * 1024 * 1024;
static_assert(MAX_RESIDENT_SCENE_BYTES > format::MAX_ASSEMBLED_BUNDLE_BYTES);
class Reader final
{
public:
    LUDUS_INLINE Reader(const uint8* bytes, usize count) noexcept : mBytes(bytes), mRemaining(count) {}
    const uint8* Take(usize count) noexcept
    {
        if (count > mRemaining)
        {
            return nullptr;
        }
        const uint8* result = mBytes;
        mBytes += count;
        mRemaining -= count;
        return result;
    }
    bool Read(uint32& outValue) noexcept
    {
        const uint8* bytesOrNull = Take(sizeof(uint32));
        return bytesOrNull != nullptr &&
               foundation::core::TryReadLittleEndian<uint32>({bytesOrNull, sizeof(uint32)}, outValue) == true;
    }
    bool Read(uint64& outValue) noexcept
    {
        const uint8* bytesOrNull = Take(sizeof(uint64));
        return bytesOrNull != nullptr &&
               foundation::core::TryReadLittleEndian<uint64>({bytesOrNull, sizeof(uint64)}, outValue) == true;
    }
    bool Read(float32& outValue) noexcept
    {
        uint32 bits = 0;
        if (Read(bits) == false)
        {
            return false;
        }
        std::memcpy(&outValue, &bits, sizeof(outValue));
        return math::IsFinite(outValue);
    }
    bool Read(math::Vector3& outValue) noexcept
    {
        return Read(outValue.X) == true && Read(outValue.Y) == true && Read(outValue.Z) == true;
    }
    bool Read(math::Vector2& outValue) noexcept
    {
        return Read(outValue.X) == true && Read(outValue.Y) == true;
    }
    [[nodiscard]] LUDUS_INLINE usize Remaining() const noexcept
    {
        return mRemaining;
    }

private:
    const uint8* mBytes;
    usize mRemaining;
};
/// Read a LUSCN v11 program record and validate it completely.
bool ReadMaterialProgram(Reader& inoutReader, format::MaterialProgram& outProgram) noexcept
{
    const uint8* bytesOrNull = inoutReader.Take(format::MATERIAL_PROGRAM_BYTES);
    return bytesOrNull != nullptr &&
           format::DecodeMaterialProgram({bytesOrNull, format::MATERIAL_PROGRAM_BYTES}, outProgram) == true;
}
/// Read the LUSCN v19 ConductorSpectrumRecord that follows a rough conductor's extension, if its version has one;
/// other materials keep ConductorSpectrum::None.
bool ReadConductorSpectrum(Reader& inoutReader, uint32 version, format::MaterialScattering& inoutScattering) noexcept
{
    if (format::HasConductorSpectrumRecord(version, inoutScattering.Model) == false)
    {
        return true;
    }
    uint32 tag = 0;
    if (inoutReader.Read(tag) == false || format::IsConductorSpectrumTagValid(tag) == false)
    {
        return false;
    }
    inoutScattering.IndexSpectrum = static_cast<format::ConductorSpectrum>(tag);
    return true;
}
bool IsNonnegative(const math::Vector3& value, float32 maximum) noexcept
{
    return value.X >= 0 && value.Y >= 0 && value.Z >= 0 && value.X <= maximum && value.Y <= maximum &&
           value.Z <= maximum;
}
bool IsNonzero(const math::Vector3& value) noexcept
{
    return value.X != 0 || value.Y != 0 || value.Z != 0;
}
bool IsTextureReference(uint32 texture, uint32 textureCount) noexcept
{
    return texture == format::NO_TEXTURE || texture < textureCount;
}
/// Read the LUSCN v22 TerrainLayerMapsRecord that follows a material's cliff repeat and check its three images, so a
/// shader never reads an absent layer or a weight outside its patch.
bool ReadTerrainLayerMaps(Reader& inoutReader,
                          const foundation::Array<SceneTexture>& textures,
                          SceneMaterial& inoutMaterial) noexcept
{
    if (inoutReader.Read(inoutMaterial.TerrainColorAtlas) == false ||
        inoutReader.Read(inoutMaterial.TerrainSurfaceAtlas) == false ||
        inoutReader.Read(inoutMaterial.TerrainControl) == false)
    {
        return false;
    }
    if (inoutMaterial.TerrainColorAtlas == format::NO_TEXTURE &&
        inoutMaterial.TerrainSurfaceAtlas == format::NO_TEXTURE && inoutMaterial.TerrainControl == format::NO_TEXTURE)
    {
        return true;
    }
    if (inoutMaterial.TerrainColorAtlas >= textures.GetSize() ||
        inoutMaterial.TerrainSurfaceAtlas >= textures.GetSize() || inoutMaterial.TerrainControl >= textures.GetSize() ||
        inoutMaterial.CliffRepeatMetres > 0 ||
        inoutMaterial.Scattering.Model != format::MaterialModel::MetallicRoughness ||
        inoutMaterial.IsAlphaMasked == true || inoutMaterial.SurfaceTexture != format::NO_TEXTURE ||
        inoutMaterial.EmissionTexture != format::NO_TEXTURE)
    {
        return false;
    }
    const SceneTexture& control = textures[inoutMaterial.TerrainControl];
    format::TerrainLayerDimensions dimensions;
    if (format::TryReadTerrainControl({control.Pixels.GetData(), control.Pixels.GetSize()},
                                      control.Width,
                                      control.Height,
                                      dimensions) == false)
    {
        return false;
    }
    const uint32 atlasHeight = format::GetTerrainAtlasHeight(dimensions.LayerCount);
    for (const uint32 index : {inoutMaterial.TerrainColorAtlas, inoutMaterial.TerrainSurfaceAtlas})
    {
        if (textures[index].Width != LUDUS_TERRAIN_LAYER_ATLAS_WIDTH || textures[index].Height != atlasHeight)
        {
            return false;
        }
    }
    return true;
}
/// Read a v6 vertex tangent: handedness +1/-1 with a direction not parallel to the
/// vertex normal, or all zero.
bool IsValidTangent(Reader& inoutReader, const math::Vector3& normal, math::Vector4& outTangent) noexcept
{
    math::Vector3 direction;
    float32 handedness = 0;
    if (inoutReader.Read(direction) == false || inoutReader.Read(handedness) == false)
    {
        return false;
    }
    const bool isPresent = handedness == 1 || handedness == -1;
    math::Vector3 unitNormal;
    if (isPresent == true &&
        (math::TryNormalize(normal, unitNormal) != math::MathStatus::Success ||
         math::Length(direction - unitNormal * math::Dot(unitNormal, direction)) <= format::MIN_TANGENT_PERPENDICULAR))
    {
        return false;
    }
    if (isPresent == false && (handedness != 0 || IsNonzero(direction) == true))
    {
        return false;
    }
    outTangent = {direction.X, direction.Y, direction.Z, handedness};
    return true;
}
Status ReadLighting(Reader& inoutReader, uint32 version, SceneDefinition& inoutScene) noexcept
{
    uint32 profile = 0;
    uint32 lightCount = 0;
    SceneEnvironment& environment = inoutScene.Environment;
    if (inoutReader.Read(profile) == false || profile != format::LIGHTING_PROFILE_REC709_PHOTOMETRIC ||
        inoutReader.Read(lightCount) == false || lightCount > format::MAX_LIGHTS ||
        inoutReader.Read(environment.Width) == false || inoutReader.Read(environment.Height) == false ||
        environment.Width > format::MAX_ENVIRONMENT_DIMENSION ||
        environment.Height > format::MAX_ENVIRONMENT_DIMENSION ||
        ((environment.Width == 0) != (environment.Height == 0)) || inoutReader.Read(environment.Rgb) == false ||
        IsNonnegative(environment.Rgb, format::MAX_EMISSION) == false)
    {
        return Status::Failed;
    }
    const usize pixelCount = usize(environment.Width) * environment.Height;
    const usize payloadBytes =
        usize(lightCount) * sizeof(format::LightRecord) + pixelCount * format::ENVIRONMENT_TEXEL_BYTES;
    if (payloadBytes > inoutReader.Remaining() ||
        (format::HasAnalyticSurfaces(version) == false && payloadBytes != inoutReader.Remaining()))
    {
        return Status::Failed;
    }
    if (inoutScene.Lights.TryResize(lightCount) == false || environment.Pixels.TryResize(pixelCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < lightCount; ++i)
    {
        SceneLight& light = inoutScene.Lights[i];
        uint32 kind = 0;
        uint32 flags = 0;
        if (inoutReader.Read(light.SourceId) == false || light.SourceId == 0 || inoutReader.Read(kind) == false ||
            kind > format::LIGHT_SPOT || inoutReader.Read(flags) == false ||
            format::AreLightFlagsValid(version, kind, flags) == false ||
            inoutReader.Read(light.IntensityRgb) == false ||
            IsNonnegative(light.IntensityRgb, format::MAX_LIGHT_INTENSITY) == false ||
            inoutReader.Read(light.PositionWorld) == false || math::Abs(light.PositionWorld.X) > 1000000 ||
            math::Abs(light.PositionWorld.Y) > 1000000 || math::Abs(light.PositionWorld.Z) > 1000000 ||
            inoutReader.Read(light.DirectionWorld) == false || IsNonzero(light.DirectionWorld) == false ||
            inoutReader.Read(light.Range) == false || light.Range < .01F || light.Range > format::MAX_LIGHT_INTENSITY ||
            inoutReader.Read(light.InnerCos) == false || inoutReader.Read(light.OuterCos) == false ||
            light.InnerCos <= -1 || light.InnerCos > 1 || light.OuterCos <= -1 || light.OuterCos >= light.InnerCos)
        {
            return Status::Failed;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (inoutScene.Lights[j].SourceId == light.SourceId)
            {
                return Status::Failed;
            }
        }
        light.Kind = static_cast<SceneLightKind>(kind);
        light.IsEnabled = (flags & format::LIGHT_ENABLED) != 0;
        if ((flags & format::LIGHT_ANGULAR_RADIUS) != 0)
        {
            light.AngularRadiusRadians = light.PositionWorld.X;
            if (light.AngularRadiusRadians <= 0 ||
                light.AngularRadiusRadians > format::MAX_LIGHT_ANGULAR_RADIUS_RADIANS || light.PositionWorld.Y != 0 ||
                light.PositionWorld.Z != 0)
            {
                return Status::Failed;
            }
            light.PositionWorld = {};
        }
    }
    for (math::Vector3& pixel : environment.Pixels)
    {
        if (inoutReader.Read(pixel) == false || IsNonnegative(pixel, format::MAX_EMISSION) == false)
        {
            return Status::Failed;
        }
    }
    return Status::Ok;
}
/// Read one planar mask's openings (LUSCN v25+) or finite loops (v26+). Unbounded and unused ends are stored as zero,
/// so one mask has one encoding.
bool ReadPlanarMask(Reader& inoutReader, uint32 version, format::PlanarMask& outMask) noexcept
{
    format::PlanarMask mask;
    if (inoutReader.Read(mask.OpeningCount) == false || inoutReader.Read(mask.Flags) == false)
    {
        return false;
    }
    if (version >= format::VERSION_26 && mask.OpeningCount == 0)
    {
        if (mask.Flags > 1 || inoutReader.Read(mask.SegmentCount) == false || mask.SegmentCount == 0 ||
            mask.SegmentCount > format::MAX_PLANAR_SEGMENTS)
        {
            return false;
        }
        mask.IsOccupiedAtInfinity = mask.Flags == 1;
        mask.Flags = 0;
        for (uint32 index = 0; index < mask.SegmentCount; ++index)
        {
            format::PlanarMaskSegment& edge = mask.Segments[index];
            if (inoutReader.Read(edge.BeginU) == false || inoutReader.Read(edge.BeginV) == false ||
                inoutReader.Read(edge.EndU) == false || inoutReader.Read(edge.EndV) == false)
            {
                return false;
            }
        }
    }
    else
    {
        for (uint32 index = 0; index < format::MAX_PLANAR_MASK_OPENINGS; ++index)
        {
            format::PlanarMaskOpening& opening = mask.Openings[index];
            if (inoutReader.Read(opening.BeginLocal) == false || inoutReader.Read(opening.EndLocal) == false)
            {
                return false;
            }
            const bool isUsed = index < mask.OpeningCount;
            if (((isUsed == false || format::HasPlanarMaskBegin(mask, index) == false) && opening.BeginLocal != 0) ||
                ((isUsed == false || format::HasPlanarMaskEnd(mask, index) == false) && opening.EndLocal != 0))
            {
                return false;
            }
        }
    }
    if (format::FindPlanarMaskProblem(mask).Error != format::PlanarMaskError::None)
    {
        return false;
    }
    outMask = mask;
    return true;
}
/// Read the analytic surface trailer (LUSCN v21 and later): every surface names a material and has an invertible
/// transform and its own identity. The openings of its planar masks follow (v24).
Status ReadAnalyticSurfaces(Reader& inoutReader, uint32 version, SceneDefinition& inoutScene) noexcept
{
    uint32 count = 0;
    if (inoutReader.Read(count) == false || count > format::MAX_ANALYTIC_SURFACES ||
        usize{count} * sizeof(format::AnalyticSurfaceRecord) > inoutReader.Remaining())
    {
        return Status::Failed;
    }
    if (inoutScene.AnalyticSurfaces.TryResize(count) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < count; ++i)
    {
        SceneAnalyticSurface& surface = inoutScene.AnalyticSurfaces[i];
        uint32 kind = 0;
        math::Affine3 inverse;
        if (inoutReader.Read(surface.SourceId) == false || surface.SourceId == 0 || inoutReader.Read(kind) == false ||
            format::IsAnalyticSurfaceKind(version, kind) == false || inoutReader.Read(surface.Material) == false ||
            surface.Material >= inoutScene.Materials.GetSize() ||
            inoutReader.Read(surface.Transform.Columns[0]) == false ||
            inoutReader.Read(surface.Transform.Columns[1]) == false ||
            inoutReader.Read(surface.Transform.Columns[2]) == false ||
            inoutReader.Read(surface.Transform.Translation) == false ||
            math::TryInverse(surface.Transform, inverse) != math::MathStatus::Success)
        {
            return Status::Failed;
        }
        surface.Kind = static_cast<SceneAnalyticSurfaceKind>(kind);
        for (usize j = 0; j < i; ++j)
        {
            if (inoutScene.AnalyticSurfaces[j].SourceId == surface.SourceId)
            {
                return Status::Failed;
            }
        }
        for (const SceneObject& object : inoutScene.Objects)
        {
            if (object.SourceId == surface.SourceId)
            {
                return Status::Failed;
            }
        }
    }
    for (SceneAnalyticSurface& surface : inoutScene.AnalyticSurfaces)
    {
        if (surface.Kind == SceneAnalyticSurfaceKind::PlanarMask &&
            ReadPlanarMask(inoutReader, version, surface.Mask) == false)
        {
            return Status::Failed;
        }
    }
    return Status::Ok;
}
/// Read one foliage set and validate its page set against the terrain generation the record names.
/// @param outPages Views the bytes being decoded, not outSet.Pages.
Status ReadFoliageSet(Reader& inoutReader,
                      SceneFoliageSet& outSet,
                      content::foliage_pages::FoliagePageSetView& outPages) noexcept
{
    namespace foliage_pages = content::foliage_pages;
    uint32 pageBytes = 0;
    if (inoutReader.Read(outSet.SourceId) == false || outSet.SourceId == 0 ||
        inoutReader.Read(outSet.DomainId) == false || inoutReader.Read(outSet.TerrainRevision) == false ||
        inoutReader.Read(outSet.SampleMetres) == false || outSet.SampleMetres <= 0 ||
        inoutReader.Read(outSet.OriginWorld) == false || inoutReader.Read(pageBytes) == false)
    {
        return Status::Failed;
    }
    const uint8* bytesOrNull = inoutReader.Take(pageBytes);
    if (bytesOrNull == nullptr)
    {
        return Status::Failed;
    }
    const foundation::BorrowedView<const uint8> bytes{bytesOrNull, pageBytes};
    foliage_pages::FoliagePageDiagnostic diagnostic;
    if (foliage_pages::ReadFoliagePageSet(bytes,
                                          { .DomainId = outSet.DomainId, .TerrainRevision = outSet.TerrainRevision },
                                          {},
                                          outPages,
                                          diagnostic) != foliage_pages::FoliagePageStatus::Ok)
    {
        return Status::Failed;
    }
    return outSet.Pages.TryAddRange(bytes) == true ? Status::Ok : Status::OutOfMemory;
}
/// Whether a page set lists the species and variant a part draws.
[[nodiscard]] bool HasFoliageVariant(const content::foliage_pages::FoliagePageSetView& pages,
                                     const SceneFoliagePart& part) noexcept
{
    for (usize index = 0; index < pages.GetSpeciesCount(); ++index)
    {
        content::foliage_pages::FoliageSpecies species;
        if (pages.TryGetSpecies(index, species) == content::foliage_pages::FoliagePageStatus::Ok &&
            species.Key == part.SpeciesKey)
        {
            return part.Variant < species.VariantCount;
        }
    }
    return false;
}
/// Read one FoliagePartRecord whose set index and species the caller checks against the sets.
[[nodiscard]] bool
ReadFoliagePart(Reader& inoutReader, usize meshCount, usize materialCount, SceneFoliagePart& outPart) noexcept
{
    uint32 flags = 0;
    uint32 reserved = 0;
    if (inoutReader.Read(outPart.SpeciesKey) == false || inoutReader.Read(outPart.Set) == false ||
        inoutReader.Read(outPart.Variant) == false || inoutReader.Read(outPart.Mesh) == false ||
        outPart.Mesh >= meshCount || inoutReader.Read(outPart.Material) == false || outPart.Material >= materialCount ||
        inoutReader.Read(outPart.LodMesh) == false || outPart.LodMesh >= meshCount ||
        inoutReader.Read(outPart.LodPixels) == false || inoutReader.Read(flags) == false ||
        inoutReader.Read(reserved) == false)
    {
        return false;
    }
    outPart.IsCosmetic = (flags & format::FOLIAGE_PART_COSMETIC) != 0;
    const bool isLodValid = outPart.LodPixels > 0 || (outPart.LodPixels == 0 && outPart.LodMesh == outPart.Mesh);
    return isLodValid == true && (flags & ~format::FOLIAGE_PART_COSMETIC) == 0 && reserved == 0;
}
/// Read the foliage trailer (LUSCN v24): every set holds a valid page set and every part names an existing species
/// variant, mesh and material.
Status ReadFoliage(Reader& inoutReader, SceneDefinition& inoutScene) noexcept
{
    uint32 setCount = 0;
    uint32 partCount = 0;
    if (inoutReader.Read(setCount) == false || inoutReader.Read(partCount) == false ||
        setCount > format::MAX_FOLIAGE_SETS || partCount > format::MAX_FOLIAGE_PARTS)
    {
        return Status::Failed;
    }
    foundation::Array<content::foliage_pages::FoliagePageSetView> pageSets;
    if (inoutScene.FoliageSets.TryResize(setCount) == false || inoutScene.FoliageParts.TryResize(partCount) == false ||
        pageSets.TryResize(setCount) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < setCount; ++i)
    {
        SceneFoliageSet& set = inoutScene.FoliageSets[i];
        const Status status = ReadFoliageSet(inoutReader, set, pageSets[i]);
        if (status != Status::Ok)
        {
            return status;
        }
        for (usize j = 0; j < i; ++j)
        {
            if (inoutScene.FoliageSets[j].SourceId == set.SourceId)
            {
                return Status::Failed;
            }
        }
    }
    for (SceneFoliagePart& part : inoutScene.FoliageParts)
    {
        if (ReadFoliagePart(inoutReader, inoutScene.Meshes.GetSize(), inoutScene.Materials.GetSize(), part) == false ||
            part.Set >= setCount || HasFoliageVariant(pageSets[part.Set], part) == false)
        {
            return Status::Failed;
        }
    }
    return Status::Ok;
}
std::atomic<uint64> NextEpoch{1};
uint64 ReserveEpoch() noexcept
{
    auto next = NextEpoch.load(std::memory_order_relaxed);
    while (next != 0)
    {
        const uint64 following = next == ~uint64{0} ? 0 : next + 1;
        if (NextEpoch.compare_exchange_weak(next, following, std::memory_order_relaxed) == true)
        {
            return next;
        }
    }
    return 0;
}
} // namespace
Status SceneDefinition::Decode(const uint8* bytesOrNull, usize count, SceneDefinition& outScene) noexcept
{
    if (bytesOrNull == nullptr || count < sizeof(format::Header) || count > format::MAX_ASSEMBLED_BUNDLE_BYTES)
    {
        return Status::Failed;
    }
    Reader reader(bytesOrNull, count);
    const uint8* magic = reader.Take(format::MAGIC.size());
    uint32 version = 0;
    uint32 meshes = 0;
    uint32 materials = 0;
    uint32 textures = 0;
    uint32 objects = 0;
    SceneDefinition scene;
    if (std::memcmp(magic, format::MAGIC.data(), format::MAGIC.size()) != 0 || reader.Read(version) == false ||
        format::IsSupportedVersion(version) == false)
    {
        return Status::Failed;
    }
    const format::BundleLimits& limits = format::GetBundleLimits(version);
    if (count > limits.BundleBytes || reader.Read(meshes) == false || meshes == 0 || meshes > limits.Meshes ||
        reader.Read(materials) == false || materials == 0 || materials > limits.Materials ||
        reader.Read(textures) == false || textures > limits.Textures || reader.Read(objects) == false || objects == 0 ||
        objects > limits.Objects || reader.Read(scene.Eye) == false || reader.Read(scene.Target) == false ||
        reader.Read(scene.Up) == false || reader.Read(scene.VerticalFov) == false)
    {
        return Status::Failed;
    }
    math::Matrix4 view;
    math::Matrix4 projection;
    if (math::TryLookAt(scene.Eye, scene.Target, scene.Up, view) != math::MathStatus::Success ||
        math::TryPerspectiveReverseZ(scene.VerticalFov, 1, .05F, 100, projection) != math::MathStatus::Success)
    {
        return Status::Failed;
    }
    if (scene.Textures.TryResize(textures) == false || scene.Materials.TryResize(materials) == false ||
        scene.Meshes.TryResize(meshes) == false || scene.Objects.TryResize(objects) == false)
    {
        return Status::OutOfMemory;
    }
    usize textureBytes = 0;
    for (SceneTexture& texture : scene.Textures)
    {
        uint32 size = 0;
        if (reader.Read(texture.Width) == false || reader.Read(texture.Height) == false || reader.Read(size) == false ||
            texture.Width == 0 || texture.Height == 0 || texture.Width > format::MAX_TEXTURE_DIMENSION ||
            texture.Height > format::MAX_TEXTURE_DIMENSION ||
            size != usize(texture.Width) * texture.Height * format::TEXEL_BYTES || size > format::MAX_TEXTURE_BYTES ||
            textureBytes + size > limits.TotalTextureBytes)
        {
            return Status::Failed;
        }
        const uint8* pixelsOrNull = reader.Take(size);
        if (pixelsOrNull == nullptr)
        {
            return Status::Failed;
        }
        if (texture.Pixels.TryResize(size) == false)
        {
            return Status::OutOfMemory;
        }
        std::memcpy(texture.Pixels.GetData(), pixelsOrNull, size);
        textureBytes += size;
    }
    for (usize materialIndex = 0; materialIndex < scene.Materials.GetSize(); ++materialIndex)
    {
        SceneMaterial& material = scene.Materials[materialIndex];
        uint32 address = 0;
        if (reader.Read(material.Texture) == false ||
            (version >= format::VERSION_2 && (reader.Read(address) == false || address > format::ADDRESS_REPEAT)))
        {
            return Status::Failed;
        }
        material.Repeat = version >= format::VERSION_2 ? address == format::ADDRESS_REPEAT
                                                       : material.Texture > 0 && material.Texture < textures;
        if (reader.Read(material.Metallic) == false || reader.Read(material.Roughness) == false ||
            reader.Read(material.Emission) == false ||
            (material.Texture != format::NO_TEXTURE && material.Texture >= textures) || material.Metallic < 0 ||
            material.Metallic > 1 || material.Roughness < format::MIN_ROUGHNESS || material.Roughness > 1 ||
            IsNonnegative(material.Emission, format::MAX_EMISSION) == false)
        {
            return Status::Failed;
        }
        material.AreaSourceId = IsNonzero(material.Emission) == true ? materialIndex + 1 : 0;
        if (format::HasLightingRecords(version) == true)
        {
            uint32 flags = 0;
            uint32 alphaMode = format::ALPHA_OPAQUE;
            uint32 reserved = 0;
            const bool hasSurfaceMaps = format::HasSurfaceMaps(version);
            if (reader.Read(flags) == false || reader.Read(material.AreaSourceId) == false ||
                reader.Read(material.EmissionPower) == false ||
                (format::HasMaterialAlpha(version) == true &&
                 (reader.Read(alphaMode) == false || reader.Read(material.AlphaCutoff) == false)) ||
                (hasSurfaceMaps == false && (reader.Read(reserved) == false || reserved != 0)) ||
                (hasSurfaceMaps == true &&
                 (reader.Read(material.SurfaceTexture) == false || reader.Read(material.EmissionTexture) == false ||
                  reader.Read(material.NormalScale) == false ||
                  IsTextureReference(material.SurfaceTexture, textures) == false ||
                  IsTextureReference(material.EmissionTexture, textures) == false || material.NormalScale < 0 ||
                  material.NormalScale > format::MAX_NORMAL_SCALE ||
                  (material.SurfaceTexture == format::NO_TEXTURE && material.NormalScale != 0))) ||
                material.EmissionPower < 0 || material.EmissionPower > format::MAX_LIGHT_INTENSITY ||
                alphaMode > format::ALPHA_MASKED || material.AlphaCutoff < 0 || material.AlphaCutoff > 1 ||
                (alphaMode == format::ALPHA_OPAQUE && material.AlphaCutoff != 0))
            {
                return Status::Failed;
            }
            material.IsAlphaMasked = alphaMode == format::ALPHA_MASKED;
            material.IsEmissionTwoSided = (flags & format::EMISSION_TWO_SIDED) != 0;
            material.HasEmissionPower = (flags & format::EMISSION_HAS_POWER) != 0;
            material.IsEmissionDisplayOnly = (flags & format::EMISSION_DISPLAY_ONLY) != 0;
            if (format::AreMaterialEmissionFlagsValid(version,
                                                      flags,
                                                      material.AreaSourceId,
                                                      IsNonzero(material.Emission)) == false ||
                (material.HasEmissionPower == false && material.EmissionPower != 0))
            {
                return Status::Failed;
            }
        }
        if (version >= format::VERSION_7)
        {
            uint32 nameBytes = 0;
            uint32 model = 0;
            if (reader.Read(material.SourceIdentity) == false || reader.Read(nameBytes) == false ||
                nameBytes > format::MAX_MATERIAL_NAME_BYTES)
            {
                return Status::Failed;
            }
            const uint8* nameOrNull = reader.Take(format::MAX_MATERIAL_NAME_BYTES);
            if (nameOrNull == nullptr || reader.Read(model) == false ||
                version < format::GetMaterialModelBundleVersion(static_cast<format::MaterialModel>(model)) ||
                material.Name.Set({reinterpret_cast<const char*>(nameOrNull), nameBytes}) == false ||
                reader.Read(material.Reflectance) == false || IsNonnegative(material.Reflectance, 1) == false)
            {
                return Status::Failed;
            }
            for (usize byte = nameBytes; byte < format::MAX_MATERIAL_NAME_BYTES; ++byte)
            {
                if (nameOrNull[byte] != 0)
                {
                    return Status::Failed;
                }
            }
            foundation::parsing::ParseError utf8;
            if (foundation::parsing::ValidateUtf8(material.Name.View(), utf8) != foundation::parsing::ParseStatus::Ok)
            {
                return Status::Failed;
            }
            material.Scattering.Model = static_cast<format::MaterialModel>(model);
            for (float32& value : material.Scattering.Eta)
            {
                if (reader.Read(value) == false)
                {
                    return Status::Failed;
                }
            }
            for (float32& value : material.Scattering.K)
            {
                if (reader.Read(value) == false)
                {
                    return Status::Failed;
                }
            }
            if (reader.Read(material.Scattering.AlphaU) == false || reader.Read(material.Scattering.AlphaV) == false ||
                reader.Read(material.Scattering.CoatingEta) == false ||
                reader.Read(material.Scattering.CoatingThickness) == false ||
                ReadConductorSpectrum(reader, version, material.Scattering) == false ||
                format::IsStoredMaterialScatteringValid(material.Scattering) == false ||
                (format::RequiresZeroMetallic(material.Scattering.Model) == true && material.Metallic != 0) ||
                (material.Scattering.Model == format::MaterialModel::Program &&
                 ReadMaterialProgram(reader, material.Program) == false))
            {
                return Status::Failed;
            }
            if (version >= format::VERSION_20)
            {
                if (reader.Read(material.CliffRepeatMetres) == false || material.CliffRepeatMetres < 0)
                {
                    return Status::Failed;
                }
                if (material.CliffRepeatMetres > 0 &&
                    (math::IsFinite(1 / material.CliffRepeatMetres) == false || material.Repeat == false ||
                     material.Scattering.Model != format::MaterialModel::MetallicRoughness ||
                     material.IsAlphaMasked == true || material.SurfaceTexture == format::NO_TEXTURE ||
                     material.EmissionTexture != format::NO_TEXTURE))
                {
                    return Status::Failed;
                }
            }
            if (format::HasTerrainLayerMaps(version) == true &&
                ReadTerrainLayerMaps(reader, scene.Textures, material) == false)
            {
                return Status::Failed;
            }
            material.HasSourceMaterial = true;
        }
    }
    // Surface maps are linear data; a texture cannot also be sampled as sRGB colour.
    for (const SceneMaterial& material : scene.Materials)
    {
        for (const uint32 linear : {material.SurfaceTexture, material.TerrainSurfaceAtlas, material.TerrainControl})
        {
            if (linear != format::NO_TEXTURE)
            {
                scene.Textures[linear].IsLinear = true;
            }
        }
    }
    for (const SceneMaterial& material : scene.Materials)
    {
        for (const uint32 color : {material.Texture, material.EmissionTexture, material.TerrainColorAtlas})
        {
            if (color != format::NO_TEXTURE && scene.Textures[color].IsLinear == true)
            {
                return Status::Failed;
            }
        }
    }
    usize vertexTotal = 0;
    usize indexTotal = 0;
    const usize vertexBytes = format::GetVertexRecordBytes(version);
    const bool hasBakeCoordinates = format::HasStoredBakeCoordinates(version);
    const bool hasTangents = format::HasSurfaceMaps(version);
    for (SceneMesh& mesh : scene.Meshes)
    {
        uint32 vertices = 0;
        uint32 indices = 0;
        if (reader.Read(vertices) == false || reader.Read(indices) == false || vertices == 0 ||
            vertices > limits.Vertices || indices == 0 || indices > limits.TotalIndices ||
            indices % format::TRIANGLE_CORNERS != 0 || vertexTotal + vertices > limits.Vertices ||
            (format::HasImplicitBakeCoordinates(version) == true && indexTotal + indices > limits.TotalIndices) ||
            (format::HasImplicitBakeCoordinates(version) == false && indices > format::MAX_INDICES) ||
            usize(vertices) * vertexBytes + usize(indices) * sizeof(uint32) > reader.Remaining())
        {
            return Status::Failed;
        }
        if (mesh.Positions.TryResize(vertices) == false || mesh.Normals.TryResize(vertices) == false ||
            mesh.Texcoords.TryResize(vertices) == false || mesh.Indices.TryResize(indices) == false ||
            (hasBakeCoordinates == true && mesh.BakeTexcoords.TryResize(vertices) == false) ||
            (hasTangents == true && mesh.Tangents.TryResize(vertices) == false))
        {
            return Status::OutOfMemory;
        }
        for (usize i = 0; i < vertices; ++i)
        {
            if (reader.Read(mesh.Positions[i]) == false || reader.Read(mesh.Normals[i]) == false ||
                reader.Read(mesh.Texcoords[i]) == false || IsNonzero(mesh.Normals[i]) == false)
            {
                return Status::Failed;
            }
            if (hasBakeCoordinates == true &&
                (reader.Read(mesh.BakeTexcoords[i]) == false || mesh.BakeTexcoords[i].X < 0 ||
                 mesh.BakeTexcoords[i].X > 1 || mesh.BakeTexcoords[i].Y < 0 || mesh.BakeTexcoords[i].Y > 1))
            {
                return Status::Failed;
            }
            if (hasTangents == true && IsValidTangent(reader, mesh.Normals[i], mesh.Tangents[i]) == false)
            {
                return Status::Failed;
            }
        }
        for (uint32& index : mesh.Indices)
        {
            if (reader.Read(index) == false || index >= vertices)
            {
                return Status::Failed;
            }
        }
        vertexTotal += vertices;
        indexTotal += indices;
    }
    for (usize i = 0; i < scene.Objects.GetSize(); ++i)
    {
        SceneObject& object = scene.Objects[i];
        object.SourceId = i + 1;
        if (reader.Read(object.Mesh) == false || object.Mesh >= meshes || reader.Read(object.Material) == false ||
            object.Material >= materials)
        {
            return Status::Failed;
        }
        for (math::Vector3& column : object.Transform.Columns)
        {
            if (reader.Read(column) == false)
            {
                return Status::Failed;
            }
        }
        math::Affine3 inverse;
        if (reader.Read(object.Transform.Translation) == false ||
            math::TryInverse(object.Transform, inverse) != math::MathStatus::Success)
        {
            return Status::Failed;
        }
        if (format::HasLightingRecords(version) == true)
        {
            if (reader.Read(object.SourceId) == false || object.SourceId == 0)
            {
                return Status::Failed;
            }
            for (usize j = 0; j < i; ++j)
            {
                if (scene.Objects[j].SourceId == object.SourceId)
                {
                    return Status::Failed;
                }
            }
        }
    }
    if (format::HasLightingRecords(version) == true)
    {
        const Status lightingStatus = ReadLighting(reader, version, scene);
        if (lightingStatus != Status::Ok)
        {
            return lightingStatus;
        }
    }
    if (format::HasAnalyticSurfaces(version) == true)
    {
        const Status surfaceStatus = ReadAnalyticSurfaces(reader, version, scene);
        if (surfaceStatus != Status::Ok)
        {
            return surfaceStatus;
        }
    }
    if (format::HasFoliage(version) == true)
    {
        const Status foliageStatus = ReadFoliage(reader, scene);
        if (foliageStatus != Status::Ok)
        {
            return foliageStatus;
        }
    }
    if (reader.Remaining() != 0)
    {
        return Status::Failed;
    }
    outScene = foundation::Move(scene);
    return Status::Ok;
}
uint64 SceneDefinition::Bytes() const noexcept
{
    uint64 bytes = Textures.GetSize() * sizeof(SceneTexture) + Materials.GetSize() * sizeof(SceneMaterial) +
                   Meshes.GetSize() * sizeof(SceneMesh) + Objects.GetSize() * sizeof(SceneObject) +
                   Lights.GetSize() * sizeof(SceneLight) + AnalyticSurfaces.GetSize() * sizeof(SceneAnalyticSurface) +
                   FoliageSets.GetSize() * sizeof(SceneFoliageSet) + FoliageParts.GetSize() * sizeof(SceneFoliagePart) +
                   Environment.Pixels.GetSize() * sizeof(math::Vector3);
    for (const SceneFoliageSet& set : FoliageSets)
    {
        bytes += set.Pages.GetSize();
    }
    for (const SceneTexture& texture : Textures)
    {
        bytes += texture.Pixels.GetSize();
    }
    for (const SceneMesh& mesh : Meshes)
    {
        bytes += mesh.Positions.GetSize() * sizeof(math::Vector3) + mesh.Normals.GetSize() * sizeof(math::Vector3) +
                 mesh.Texcoords.GetSize() * sizeof(math::Vector2) +
                 mesh.BakeTexcoords.GetSize() * sizeof(math::Vector2) + mesh.Indices.GetSize() * sizeof(uint32);
    }
    return bytes;
}
namespace
{
template <typename ElementType>
[[nodiscard]] bool TryCopyArray(const foundation::Array<ElementType>& source,
                                foundation::Array<ElementType>& outCopy) noexcept
{
    return outCopy.TryAddRange({source.GetData(), source.GetSize()}) == true;
}
} // namespace
Status SceneDefinition::TryCopyTo(SceneDefinition& outScene) const noexcept
{
    LUDUS_ASSERT(&outScene != this);
    SceneDefinition copy;
    if (copy.Textures.TryResize(Textures.GetSize()) == false || copy.Meshes.TryResize(Meshes.GetSize()) == false ||
        TryCopyArray(Materials, copy.Materials) == false || TryCopyArray(Objects, copy.Objects) == false ||
        TryCopyArray(Lights, copy.Lights) == false || TryCopyArray(AnalyticSurfaces, copy.AnalyticSurfaces) == false ||
        TryCopyArray(FoliageParts, copy.FoliageParts) == false ||
        copy.FoliageSets.TryResize(FoliageSets.GetSize()) == false ||
        TryCopyArray(Environment.Pixels, copy.Environment.Pixels) == false)
    {
        return Status::OutOfMemory;
    }
    for (usize i = 0; i < Textures.GetSize(); ++i)
    {
        const SceneTexture& source = Textures[i];
        SceneTexture& texture = copy.Textures[i];
        texture.Width = source.Width;
        texture.Height = source.Height;
        texture.IsLinear = source.IsLinear;
        if (TryCopyArray(source.Pixels, texture.Pixels) == false)
        {
            return Status::OutOfMemory;
        }
    }
    for (usize i = 0; i < Meshes.GetSize(); ++i)
    {
        const SceneMesh& source = Meshes[i];
        SceneMesh& mesh = copy.Meshes[i];
        if (TryCopyArray(source.Positions, mesh.Positions) == false ||
            TryCopyArray(source.Normals, mesh.Normals) == false ||
            TryCopyArray(source.Texcoords, mesh.Texcoords) == false ||
            TryCopyArray(source.BakeTexcoords, mesh.BakeTexcoords) == false ||
            TryCopyArray(source.Tangents, mesh.Tangents) == false ||
            TryCopyArray(source.Indices, mesh.Indices) == false)
        {
            return Status::OutOfMemory;
        }
    }
    for (usize i = 0; i < FoliageSets.GetSize(); ++i)
    {
        const SceneFoliageSet& source = FoliageSets[i];
        SceneFoliageSet& set = copy.FoliageSets[i];
        set.SourceId = source.SourceId;
        set.DomainId = source.DomainId;
        set.TerrainRevision = source.TerrainRevision;
        set.SampleMetres = source.SampleMetres;
        set.OriginWorld = source.OriginWorld;
        if (TryCopyArray(source.Pages, set.Pages) == false)
        {
            return Status::OutOfMemory;
        }
    }
    copy.Environment.Width = Environment.Width;
    copy.Environment.Height = Environment.Height;
    copy.Environment.Rgb = Environment.Rgb;
    copy.Eye = Eye;
    copy.Target = Target;
    copy.Up = Up;
    copy.VerticalFov = VerticalFov;
    outScene = foundation::Move(copy);
    return Status::Ok;
}
struct SceneDefinitionAdapter::State final
{
    struct Job final
    {
        bool Used = false;
        bool Cancelled = false;
    };
    content::Resource Resource;
    const SceneDefinition* Scene = nullptr;
    uint64 Epoch = 0;
    Job Jobs[16];
};
SceneDefinitionAdapter::~SceneDefinitionAdapter() noexcept
{
    if (mState != nullptr)
    {
        for (const auto& job : mState->Jobs)
        {
            LUDUS_REQUIRE(job.Used == false);
        }
    }
    delete mState;
}
Status SceneDefinitionAdapter::Initialize(const content::Resource& resource, const SceneDefinition& scene) noexcept
{
    if (mState != nullptr || resource.Type != content::Kind::CookedScene ||
        content::ValidId(resource.Id.View()) == false || content::ValidPath(resource.Path.View()) == false ||
        scene.Meshes.IsEmpty() == true || scene.Objects.IsEmpty() == true || scene.Bytes() > MAX_RESIDENT_SCENE_BYTES)
    {
        return Status::InvalidState;
    }
    const auto epoch = ReserveEpoch();
    if (epoch == 0)
    {
        return Status::LimitExceeded;
    }
    auto* state = new (std::nothrow) State;
    if (state == nullptr)
    {
        return Status::OutOfMemory;
    }
    state->Resource = resource;
    state->Scene = &scene;
    state->Epoch = epoch;
    mState = state;
    return Status::Ok;
}
Adapter SceneDefinitionAdapter::Descriptor() noexcept
{
    Adapter adapter;
    adapter.Type = content::Kind::CookedScene;
    adapter.Context = this;
    adapter.Epoch = Epoch;
    adapter.Begin = Begin;
    adapter.Poll = Poll;
    adapter.Cancel = Cancel;
    adapter.Retire = Retire;
    adapter.Validate = Validate;
    return adapter;
}
uint64 SceneDefinitionAdapter::Epoch(void* context) noexcept
{
    const auto* state = static_cast<SceneDefinitionAdapter*>(context)->mState;
    return state == nullptr ? 0 : state->Epoch;
}
Status SceneDefinitionAdapter::Begin(void* context, const content::Resource& resource, void*& candidate) noexcept
{
    auto* state = static_cast<SceneDefinitionAdapter*>(context)->mState;
    if (state == nullptr || resource.Id.View() != state->Resource.Id.View() ||
        resource.Path.View() != state->Resource.Path.View() || resource.Type != content::Kind::CookedScene)
    {
        return Status::NotFound;
    }
    for (auto& job : state->Jobs)
    {
        if (job.Used == false)
        {
            job = { .Used = true, .Cancelled = false };
            candidate = &job;
            return Status::Ok;
        }
    }
    return Status::QueueFull;
}
Status SceneDefinitionAdapter::Poll(void* context, void* candidate, const void*& payload) noexcept
{
    if (context == candidate)
    {
        return Status::InvalidHandle;
    }
    auto* state = static_cast<SceneDefinitionAdapter*>(context)->mState;
    const auto& job = *static_cast<State::Job*>(candidate);
    if (job.Used == false || job.Cancelled == true)
    {
        return Status::Cancelled;
    }
    payload = state->Scene;
    return Status::Ok;
}
void SceneDefinitionAdapter::Cancel(void*, void* candidate) noexcept
{
    static_cast<State::Job*>(candidate)->Cancelled = true;
}
Status SceneDefinitionAdapter::Retire(void*, void* candidate) noexcept
{
    *static_cast<State::Job*>(candidate) = {};
    return Status::Ok;
}
Status SceneDefinitionAdapter::Validate(void* context, const void* payload) noexcept
{
    if (context == payload)
    {
        return Status::InvalidHandle;
    }
    const auto* state = static_cast<SceneDefinitionAdapter*>(context)->mState;
    return state != nullptr && payload == state->Scene ? Status::Ok : Status::InvalidHandle;
}
} // namespace ludus::resources
