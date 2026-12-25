#include "internal/prepared_world.h"

#include <ludus/foundation/base/core.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/gameplay/playable_world/playable_resource_keys.h>

namespace ludus::runtime::game_host
{
using namespace ludus::foundation;
namespace rr = graphics::renderer;
namespace rhi = graphics::rhi;
using game_api::RenderFrameResource;
using game_api::RenderFrameResourceKind;

namespace
{
rhi::TextureCpuContent GetTexture(const resources::SceneDefinition& scene, uint32 index) noexcept
{
    if (index == content::scene_format::NO_TEXTURE || index >= scene.Textures.GetSize())
    {
        return {};
    }
    const resources::SceneTexture& texture = scene.Textures[index];
    return {texture.Pixels.GetData(),
            texture.Pixels.GetSize(),
            texture.Pixels.GetSize() / texture.Height,
            texture.Width,
            texture.Height,
            texture.IsLinear == true ? rhi::RasterFormat::Rgba8Unorm : rhi::RasterFormat::Rgba8Srgb};
}

// The same raster tables the first-person player builds (apps/first_person_player/player_scene.cpp),
// without the gameplay bindings a provider owns.
bool BuildTables(PreparedWorldContent& inoutContent) noexcept
{
    const resources::SceneDefinition& scene = inoutContent.Snapshot.Scene;
    if (inoutContent.Meshes.TryEnsureCapacity(scene.Meshes.GetSize()) == false ||
        inoutContent.Materials.TryEnsureCapacity(scene.Materials.GetSize()) == false)
    {
        return false;
    }
    for (const resources::SceneMesh& mesh : scene.Meshes)
    {
        rr::RenderGraphMesh record;
        record.Geometry.Positions = mesh.Positions.GetData();
        record.Geometry.VertexCount = mesh.Positions.GetSize();
        record.Geometry.Normals = mesh.Normals.GetData();
        record.Geometry.Texcoords = mesh.Texcoords.GetData();
        record.Geometry.Tangents = mesh.Tangents.AsView();
        record.Geometry.Indices = mesh.Indices.GetData();
        record.Geometry.IndexCount = mesh.Indices.GetSize();
        if (inoutContent.Meshes.TryAdd(record) == false)
        {
            return false;
        }
    }
    for (const resources::SceneMaterial& source : scene.Materials)
    {
        rr::SceneShaderMaterial material;
        material.BaseColor = source.Texture == content::scene_format::NO_TEXTURE && source.HasSourceMaterial == false
                                 ? math::Vector3{}
                                 : source.Reflectance;
        material.Metallic = source.Metallic;
        material.Roughness = source.Roughness;
        material.Scattering = source.Scattering;
        material.Program = source.Program;
        material.Emission = source.Emission;
        material.IsEmissionTwoSided = source.IsEmissionTwoSided;
        material.IsEmissionDisplayOnly = source.IsEmissionDisplayOnly;
        material.NormalScale = source.NormalScale;
        material.CliffRepeatMetres = source.CliffRepeatMetres;
        material.IsAlphaMasked = source.IsAlphaMasked;
        material.AlphaCutoff = source.AlphaCutoff;
        material.Sampler.Filter = rhi::RasterFilter::Linear;
        material.Sampler.U = source.Repeat == true ? rhi::RasterAddress::Repeat : rhi::RasterAddress::Clamp;
        material.Sampler.V = material.Sampler.U;
        material.ColorTexture = GetTexture(scene, source.Texture);
        material.SurfaceTexture = GetTexture(scene, source.SurfaceTexture);
        material.EmissionTexture = GetTexture(scene, source.EmissionTexture);
        material.TerrainColorAtlas = GetTexture(scene, source.TerrainColorAtlas);
        material.TerrainSurfaceAtlas = GetTexture(scene, source.TerrainSurfaceAtlas);
        material.TerrainControl = GetTexture(scene, source.TerrainControl);
        if (inoutContent.Materials.TryAdd(material) == false)
        {
            return false;
        }
    }
    const first_person::PlayableLighting& lighting = inoutContent.Snapshot.Lighting;
    rr::SceneShaderInputs& inputs = inoutContent.Inputs;
    inputs.SurfaceCharts = lighting.Charts.AsView();
    inputs.BakedLightIds = lighting.SelectedLightIds.AsView();
    inputs.ProbeReceiverIds = lighting.ProbeReceiverIds.AsView();
    inputs.ProbeVolume = lighting.ProbeVolume;
    inputs.Environment = scene.Environment.Rgb;
    inputs.EnvironmentWidth = scene.Environment.Width;
    inputs.EnvironmentHeight = scene.Environment.Height;
    inputs.EnvironmentPixels = scene.Environment.Pixels.AsView();
    return true;
}
} // namespace

void PreparedWorldCatalog::reset(PreparedWorldContent& inoutContent) noexcept
{
    inoutContent.Generation = 0;
    inoutContent.Leases = 0;
    inoutContent.IsLoaded = false;
    inoutContent.Inputs = {};
    inoutContent.Meshes.Clear();
    inoutContent.Materials.Clear();
    inoutContent.Snapshot = first_person::PlayableSnapshot{};
}

PreparedWorldLoad PreparedWorldCatalog::Load(BorrowedView<const uint8> bytes) noexcept
{
    uint32 target = 0;
    while (target < PREPARED_WORLD_GENERATIONS && target == mCurrent)
    {
        ++target;
    }
    PreparedWorldContent& content = mContents[target];
    if (content.IsLoaded == true && content.Leases != 0)
    {
        return PreparedWorldLoad::RetirementPending;
    }
    reset(content);
    first_person::PlayableSnapshotDiagnostic diagnostic;
    first_person::DecodePlayableSnapshot(bytes, content.Snapshot, diagnostic);
    if (diagnostic.Status != first_person::PlayableSnapshotStatus::Ok)
    {
        reset(content);
        return diagnostic.Status == first_person::PlayableSnapshotStatus::UnsupportedRenderer
                   ? PreparedWorldLoad::UnsupportedRenderer
                   : PreparedWorldLoad::Unreadable;
    }
    if (BuildTables(content) == false)
    {
        reset(content);
        return PreparedWorldLoad::OutOfMemory;
    }
    content.Generation = mNextGeneration++;
    content.IsLoaded = true;
    if (mCurrent < PREPARED_WORLD_GENERATIONS && mContents[mCurrent].Leases == 0)
    {
        reset(mContents[mCurrent]);
    }
    mCurrent = target;
    return PreparedWorldLoad::Ok;
}

uint64 PreparedWorldCatalog::GetCurrentGeneration() const noexcept
{
    return mCurrent < PREPARED_WORLD_GENERATIONS ? mContents[mCurrent].Generation : 0;
}

PreparedWorldContent* PreparedWorldCatalog::findOrNull(uint64 generation) noexcept
{
    for (PreparedWorldContent& content : mContents)
    {
        if (generation != 0 && content.IsLoaded == true && content.Generation == generation)
        {
            return &content;
        }
    }
    return nullptr;
}

const PreparedWorldContent* PreparedWorldCatalog::FindOrNull(uint64 generation) const noexcept
{
    for (const PreparedWorldContent& content : mContents)
    {
        if (generation != 0 && content.IsLoaded == true && content.Generation == generation)
        {
            return &content;
        }
    }
    return nullptr;
}

PreparedResourceStatus
PreparedWorldCatalog::Resolve(uint64 generation, const RenderFrameResource& resource, usize& outIndex) const noexcept
{
    const PreparedWorldContent* contentOrNull = FindOrNull(generation);
    if (contentOrNull == nullptr)
    {
        return PreparedResourceStatus::Stale;
    }
    switch (static_cast<RenderFrameResourceKind>(resource.Kind))
    {
        case RenderFrameResourceKind::Scene:
            if (resource.Key != first_person::PLAYABLE_SCENE_RESOURCE_KEY)
            {
                return PreparedResourceStatus::Missing;
            }
            outIndex = 0;
            return PreparedResourceStatus::Ready;
        case RenderFrameResourceKind::Mesh:
            return first_person::TryGetPlayableResourceIndex(resource.Key, contentOrNull->Meshes.GetSize(), outIndex) ==
                           true
                       ? PreparedResourceStatus::Ready
                       : PreparedResourceStatus::Missing;
        case RenderFrameResourceKind::Material:
            return first_person::TryGetPlayableResourceIndex(resource.Key,
                                                             contentOrNull->Materials.GetSize(),
                                                             outIndex) == true
                       ? PreparedResourceStatus::Ready
                       : PreparedResourceStatus::Missing;
    }
    return PreparedResourceStatus::Unsupported;
}

bool PreparedWorldCatalog::AcquireLease(uint64 generation) noexcept
{
    PreparedWorldContent* contentOrNull = findOrNull(generation);
    if (contentOrNull == nullptr)
    {
        return false;
    }
    ++contentOrNull->Leases;
    return true;
}

void PreparedWorldCatalog::ReleaseLease(uint64 generation) noexcept
{
    PreparedWorldContent* contentOrNull = findOrNull(generation);
    if (contentOrNull == nullptr || contentOrNull->Leases == 0)
    {
        LUDUS_ASSERT(false);
        return;
    }
    --contentOrNull->Leases;
    const bool isCurrent = mCurrent < PREPARED_WORLD_GENERATIONS && contentOrNull == &mContents[mCurrent];
    if (contentOrNull->Leases == 0 && isCurrent == false)
    {
        reset(*contentOrNull);
    }
}

void PreparedWorldCatalog::Clear() noexcept
{
    for (PreparedWorldContent& content : mContents)
    {
        LUDUS_ASSERT(content.Leases == 0);
        reset(content);
    }
    mCurrent = PREPARED_WORLD_GENERATIONS;
}
} // namespace ludus::runtime::game_host
