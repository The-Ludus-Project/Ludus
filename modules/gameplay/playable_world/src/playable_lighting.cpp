#include <ludus/gameplay/playable_world/playable_lighting.h>

#include <ludus/gameplay/playable_world/playable_snapshot.h>

#include <ludus/content/content.h>
#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <bit>

namespace ludus::first_person
{
using namespace foundation;
namespace format = content::scene_format;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
using Bytes = BorrowedView<const uint8>;
constexpr usize TRIANGLE_INDEX_COUNT = 3;
constexpr float32 MAX_IRRADIANCE_SCALE = 10000;

class LightingReader final
{
public:
    explicit LightingReader(Bytes bytes) noexcept : mRemaining(bytes) {}

    [[nodiscard]] bool ReadBytes(usize count, Bytes& outBytes) noexcept
    {
        if (count > mRemaining.GetSize())
        {
            return false;
        }
        outBytes = {mRemaining.GetDataOrNull(), count};
        mRemaining = {mRemaining.GetDataOrNull() + count, mRemaining.GetSize() - count};
        return true;
    }

    template <typename IntegerType>
    [[nodiscard]] bool ReadInteger(IntegerType& outValue) noexcept
    {
        Bytes bytes;
        return ReadBytes(sizeof(IntegerType), bytes) == true && TryReadLittleEndian(bytes, outValue) == true;
    }

    [[nodiscard]] bool ReadFloat(float32& outValue) noexcept
    {
        uint32 bits = 0;
        if (ReadInteger(bits) == false)
        {
            return false;
        }
        outValue = std::bit_cast<float32>(bits);
        return math::IsFinite(outValue);
    }

    [[nodiscard]] bool ReadVector(math::Vector3& outValue) noexcept
    {
        return ReadFloat(outValue.X) == true && ReadFloat(outValue.Y) == true && ReadFloat(outValue.Z) == true;
    }

    [[nodiscard]] bool ReadTexture(uint32 width, uint32 height, rhi::TextureCpuContent& outTexture) noexcept
    {
        usize rowBytes = 0;
        usize byteCount = 0;
        Bytes texels;
        if (TryMultiply(usize{width}, usize{format::TEXEL_BYTES}, rowBytes) == false ||
            TryMultiply(rowBytes, usize{height}, byteCount) == false || ReadBytes(byteCount, texels) == false)
        {
            return false;
        }
        outTexture = {texels.GetDataOrNull(), byteCount, rowBytes, width, height, rhi::RasterFormat::Rgba8Unorm};
        return true;
    }

    [[nodiscard]] bool IsAtEnd() const noexcept
    {
        return mRemaining.IsEmpty();
    }

private:
    Bytes mRemaining;
};

bool MatchesDigest(Bytes expected, Bytes bytes) noexcept
{
    const content::Digest digest = content::Hash({bytes.GetDataOrNull(), bytes.GetSize()});
    static_assert(format::COOKED_WORLD_LIGHTING_DIGEST_BYTES == sizeof(digest.Data));
    for (usize index = 0; index < expected.GetSize(); ++index)
    {
        if (expected[index] != digest.Data[index])
        {
            return false;
        }
    }
    return true;
}

bool IsStaticLight(const PlayableSnapshot& snapshot, uint64 sourceId) noexcept
{
    for (const PlayerLightFlicker& flicker : snapshot.LightFlickers)
    {
        if (flicker.SourceId == sourceId)
        {
            return false;
        }
    }
    for (const PlayerBehaviorBinding& behavior : snapshot.Behaviors)
    {
        if (behavior.LightSourceId == sourceId)
        {
            return false;
        }
    }
    for (const PlayerSwitchBinding& binding : snapshot.Switches)
    {
        if (binding.LightSourceId == sourceId)
        {
            return false;
        }
    }
    for (const PlayerEarthLight& light : snapshot.Earth.Lights)
    {
        if (light.SourceId == sourceId)
        {
            return false;
        }
    }
    for (const resources::SceneLight& light : snapshot.Scene.Lights)
    {
        if (light.SourceId == sourceId)
        {
            return light.IsEnabled;
        }
    }
    return false;
}

bool ReadCharts(LightingReader& inoutReader,
                const resources::SceneDefinition& scene,
                PlayableLighting& inoutLighting) noexcept
{
    for (const resources::SceneObject& object : scene.Objects)
    {
        uint64 sourceId = 0;
        uint32 width = 0;
        uint32 height = 0;
        renderer::SceneSurfaceChart chart;
        if (inoutReader.ReadInteger(sourceId) == false || sourceId != object.SourceId ||
            inoutReader.ReadInteger(width) == false || inoutReader.ReadInteger(height) == false ||
            inoutReader.ReadVector(chart.Scale) == false)
        {
            return false;
        }
        if (width == 0 && height == 0)
        {
            if (chart.Scale != math::Vector3{} || inoutLighting.ProbeReceiverIds.TryAdd(sourceId) == false)
            {
                return false;
            }
        }
        else
        {
            format::BakeChartLayout layout;
            const usize triangles = scene.Meshes[object.Mesh].Indices.GetSize() / TRIANGLE_INDEX_COUNT;
            if (format::TryMakeBakeChartLayout(static_cast<uint32>(triangles), layout) == false ||
                width != layout.Width || height != layout.Height || chart.Scale.X < 0 || chart.Scale.Y < 0 ||
                chart.Scale.Z < 0 || chart.Scale.X > MAX_IRRADIANCE_SCALE || chart.Scale.Y > MAX_IRRADIANCE_SCALE ||
                chart.Scale.Z > MAX_IRRADIANCE_SCALE ||
                inoutReader.ReadTexture(width, height, chart.Irradiance) == false)
            {
                return false;
            }
            chart.SourceId = sourceId;
            chart.MeshToWorld = object.Transform;
        }
        if (inoutLighting.Charts.TryAdd(chart) == false)
        {
            return false;
        }
    }
    return true;
}

bool ReadProbeVolume(LightingReader& inoutReader, renderer::SceneGiProbeVolume& outVolume) noexcept
{
    uint32 width = 0;
    uint32 height = 0;
    if (inoutReader.ReadInteger(width) == false || inoutReader.ReadInteger(height) == false)
    {
        return false;
    }
    if (width == 0 && height == 0)
    {
        return true;
    }
    renderer::GiProbeGrid& grid = outVolume.Grid;
    if (inoutReader.ReadVector(grid.OriginWorld) == false || inoutReader.ReadFloat(grid.Spacing) == false)
    {
        return false;
    }
    for (uint32& count : grid.Counts)
    {
        if (inoutReader.ReadInteger(count) == false)
        {
            return false;
        }
    }
    return renderer::HasGiProbeAtlasExtent(grid, width, height) == true &&
           inoutReader.ReadFloat(outVolume.IrradianceScale) == true && outVolume.IrradianceScale >= 0 &&
           outVolume.IrradianceScale <= MAX_IRRADIANCE_SCALE &&
           inoutReader.ReadTexture(width, height, outVolume.Atlas) == true;
}
} // namespace

void DecodePlayableLighting(BorrowedView<const uint8> bytes,
                            BorrowedView<const uint8> manifest,
                            PlayableSnapshot& inoutSnapshot) noexcept
{
    inoutSnapshot.Lighting = {};
    constexpr usize DIGEST_BYTES = format::COOKED_WORLD_LIGHTING_DIGEST_BYTES;
    if (bytes.GetSize() <= DIGEST_BYTES || bytes.GetSize() > format::MAX_COOKED_WORLD_LIGHTING_BYTES ||
        bytes.IsValid() == false || manifest.IsValid() == false || inoutSnapshot.FluidSurfaces.IsEmpty() == false)
    {
        return;
    }
    const usize sectionSize = bytes.GetSize() - DIGEST_BYTES;
    const Bytes section{bytes.GetDataOrNull(), sectionSize};
    if (MatchesDigest({bytes.GetDataOrNull() + sectionSize, DIGEST_BYTES}, section) == false)
    {
        return;
    }

    PlayableLighting lighting;
    if (lighting.Bytes.TryAddRange(section) == false)
    {
        return;
    }
    LightingReader reader(lighting.Bytes.AsView());
    uint32 magic = 0;
    uint32 version = 0;
    uint32 profile = 0;
    uint32 objectCount = 0;
    uint32 lightCount = 0;
    Bytes digest;
    if (reader.ReadInteger(magic) == false || magic != format::COOKED_WORLD_LIGHTING_MAGIC ||
        reader.ReadInteger(version) == false || version != format::COOKED_WORLD_LIGHTING_VERSION ||
        reader.ReadInteger(profile) == false || profile != renderer::LIGHTING_PROFILE_VERSION ||
        reader.ReadBytes(DIGEST_BYTES, digest) == false || MatchesDigest(digest, manifest) == false ||
        reader.ReadInteger(objectCount) == false || objectCount == 0 ||
        objectCount != inoutSnapshot.Scene.Objects.GetSize() || reader.ReadInteger(lightCount) == false ||
        lightCount == 0 || lightCount > renderer::MAX_DIRECT_LIGHTS)
    {
        return;
    }
    for (uint32 index = 0; index < lightCount; ++index)
    {
        uint64 sourceId = 0;
        if (reader.ReadInteger(sourceId) == false || IsStaticLight(inoutSnapshot, sourceId) == false)
        {
            return;
        }
        for (const uint64 acceptedId : lighting.SelectedLightIds)
        {
            if (sourceId == acceptedId)
            {
                return;
            }
        }
        if (lighting.SelectedLightIds.TryAdd(sourceId) == false)
        {
            return;
        }
    }
    if (ReadCharts(reader, inoutSnapshot.Scene, lighting) == false ||
        ReadProbeVolume(reader, lighting.ProbeVolume) == false || reader.IsAtEnd() == false)
    {
        return;
    }
    // A moving probe receiver was excluded from the offline transport. Moving any other object could
    // invalidate occlusion and indirect light across the World, even if its own chart is discarded.
    for (const PlayerSequenceBinding& sequence : inoutSnapshot.Sequences)
    {
        for (const usize index : sequence.Objects)
        {
            if (lighting.Charts[index].SourceId != 0)
            {
                return;
            }
        }
    }
    if (lighting.ProbeVolume.Atlas.Bytes == nullptr)
    {
        lighting.ProbeReceiverIds.Clear();
    }
    inoutSnapshot.Lighting = Move(lighting);
}
} // namespace ludus::first_person
