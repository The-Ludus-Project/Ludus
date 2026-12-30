#include "internal/world_foliage_scene.h"

#include "internal/render_scene.h"
#include "internal/world_foliage_species.h"

#include <ludus/content/foliage_format/limits.h>
#include <ludus/content/foliage_pages/foliage_pages.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/runtime/resources/scene.h>

namespace ludus::editor
{
namespace
{
namespace math = foundation::math;
namespace renderer = graphics::renderer;
namespace foliage_pages = content::foliage_pages;
using foundation::float32;
using foundation::int32;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;

/// Memory bound of one species' decoded stand.
constexpr usize MAX_STAND_BYTES = usize{64} * 1024 * 1024;
/// Largest accepted deviation of a terrain axis from an upright uniform scale, relative to the scale.
constexpr float32 TRANSFORM_TOLERANCE = 1.0e-4F;

[[nodiscard]] int32 FindMesh(const RenderScene& scene, const QString& id)
{
    for (int32 index = 0; index < scene.Meshes.size(); ++index)
    {
        if (scene.Meshes[index].Id == id)
        {
            return index;
        }
    }
    return -1;
}

[[nodiscard]] int32 AddMesh(const PreviewMesh& mesh, RenderScene& inoutScene)
{
    const int32 existing = FindMesh(inoutScene, mesh.Id);
    if (existing >= 0)
    {
        return existing;
    }
    inoutScene.Meshes.append(mesh);
    return static_cast<int32>(inoutScene.Meshes.size() - 1);
}

/// Share the plant materials between terrains. They stay outside the World's own limit of distinct surfaces.
[[nodiscard]] int32 AddSurface(const WorldFoliageMaterial& material, RenderScene& inoutScene)
{
    for (int32 index = 0; index < inoutScene.Surfaces.size(); ++index)
    {
        const int32 texture = inoutScene.Surfaces[index].Texture;
        if (texture >= 0 && inoutScene.Textures[texture].Id == material.Id)
        {
            return index;
        }
    }
    math::Vector3 mean{};
    float32 coveredTexels = 0;
    for (int32 y = 0; y < material.BaseColor.height(); ++y)
    {
        for (int32 x = 0; x < material.BaseColor.width(); ++x)
        {
            const QColor texel = material.BaseColor.pixelColor(x, y);
            const float32 coverage = texel.alphaF();
            mean = mean + (math::Vector3{math::DecodeSrgb(texel.redF()),
                                         math::DecodeSrgb(texel.greenF()),
                                         math::DecodeSrgb(texel.blueF())} *
                           coverage);
            coveredTexels += coverage;
        }
    }
    mean = mean * (1 / math::Max(coveredTexels, 1.0F));
    PreviewSurface surface;
    surface.Texture = static_cast<int32>(inoutScene.Textures.size());
    surface.FlatTint = {mean.X, mean.Y, mean.Z, 1};
    surface.Roughness = material.Roughness;
    surface.IsAlphaMasked = material.IsAlphaMasked;
    surface.AlphaCutoff = material.AlphaCutoff;
    inoutScene.Textures.append({material.Id, material.BaseColor});
    inoutScene.Surfaces.append(surface);
    return static_cast<int32>(inoutScene.Surfaces.size() - 1);
}

/// Give a part its stand, shared with an earlier part of the same species and set.
[[nodiscard]] bool ExtractStand(RenderScene& inoutScene, PreviewFoliagePart& inoutPart, QString& outError)
{
    for (const PreviewFoliagePart& other : inoutScene.FoliageParts)
    {
        if (other.Set == inoutPart.Set && other.SpeciesKey == inoutPart.SpeciesKey &&
            other.Variant == inoutPart.Variant && other.IsCosmetic == inoutPart.IsCosmetic)
        {
            inoutPart.Draw.FoliageOrNull = other.Draw.FoliageOrNull;
            inoutPart.PlantCount = other.PlantCount;
            return true;
        }
    }
    const PreviewFoliageSet& set = inoutScene.FoliageSets[static_cast<qsizetype>(inoutPart.Set)];
    foliage_pages::FoliagePageSetView pages;
    foliage_pages::FoliagePageDiagnostic diagnostic;
    renderer::FoliageResidency residency;
    const renderer::FoliageExtraction extraction
    {
        .SpeciesKey = inoutPart.SpeciesKey,
        .Variant = static_cast<uint16>(inoutPart.Variant),
        .SampleMetres = set.SampleMetres,
        .OriginWorld = set.OriginWorld,
        .MaximumBytes = MAX_STAND_BYTES,
        .MaximumPages = content::foliage_format::MAX_PAGES,
        .IsCosmetic = inoutPart.IsCosmetic,
    };
    if (foliage_pages::ReadFoliagePageSet(
            {reinterpret_cast<const uint8*>(set.Pages.constData()), static_cast<usize>(set.Pages.size())},
            { .DomainId = set.DomainId, .TerrainRevision = set.TerrainRevision },
            {},
            pages,
            diagnostic) != foliage_pages::FoliagePageStatus::Ok ||
        renderer::ExtractFoliage(pages, extraction, inoutPart.Draw.FoliageOrNull, residency) !=
            graphics::rhi::RasterStatus::Ready)
    {
        outError = QStringLiteral("%1's foliage could not be prepared for drawing. Move the terrain closer to the "
                                  "World origin, or lower a foliage layer's Density.")
                       .arg(inoutPart.Draw.Name);
        return false;
    }
    inoutPart.PlantCount = static_cast<uint32>(residency.Placements);
    return true;
}

/// Keep every mesh of every plant within one view's instance budget.
[[nodiscard]] bool IsWithinInstanceBudget(const RenderScene& scene, QString& outError)
{
    uint64 instances = 0;
    for (const PreviewFoliagePart& part : scene.FoliageParts)
    {
        instances += part.PlantCount;
    }
    if (instances > renderer::Limits::DEFAULT_FOLIAGE_INSTANCES)
    {
        outError = QStringLiteral("The World's plants need %1 mesh instances and one view draws at most %2. Lower a "
                                  "foliage layer's Density or Coverage, or erase part of it.")
                       .arg(instances)
                       .arg(renderer::Limits::DEFAULT_FOLIAGE_INSTANCES);
        return false;
    }
    return true;
}
} // namespace

bool TryGetWorldFoliageScale(const math::Affine3& terrainToWorld, float32& outScale, QString& outError)
{
    const float32 scale = terrainToWorld.Columns[0].X;
    const float32 tolerance = math::Abs(scale) * TRANSFORM_TOLERANCE;
    const math::Vector3 errors[]{terrainToWorld.Columns[0] - math::Vector3{scale, 0, 0},
                                 terrainToWorld.Columns[1] - math::Vector3{0, scale, 0},
                                 terrainToWorld.Columns[2] - math::Vector3{0, 0, scale}};
    bool isUniform = scale > 0;
    for (const math::Vector3& error : errors)
    {
        isUniform = isUniform == true && math::Length(error) <= tolerance;
    }
    if (isUniform == false)
    {
        outError = QStringLiteral("Foliage needs an upright terrain with one scale. Set its rotation to 0 and Scale X, "
                                  "Y and Z to the same positive value, or remove its foliage layers.");
        return false;
    }
    outScale = scale;
    return true;
}

bool AppendWorldFoliage(const PreviewObject& terrain,
                        const WorldFoliageBuild& build,
                        RenderScene& inoutScene,
                        QString& outError)
{
    if (build.PlacementCount == 0)
    {
        return true;
    }
    const WorldFoliageAssets& assets = GetWorldFoliageAssets();
    const uint32 setIndex = static_cast<uint32>(inoutScene.FoliageSets.size());
    inoutScene.FoliageSets.append(
    {
        .SourceId = ComputeEntitySourceId(terrain.Id),
        .DomainId = build.DomainId,
        .TerrainRevision = build.TerrainRevision,
        .SampleMetres = build.SampleMetres,
        .OriginWorld = math::TransformPoint(terrain.Transform, {build.OriginMesh.X, 0, build.OriginMesh.Y}),
        .Pages = build.Pages,
    });
    foliage_pages::FoliagePageSetView pages;
    foliage_pages::FoliagePageDiagnostic diagnostic;
    if (foliage_pages::ReadFoliagePageSet(
            {reinterpret_cast<const uint8*>(build.Pages.constData()), static_cast<usize>(build.Pages.size())},
            { .DomainId = build.DomainId, .TerrainRevision = build.TerrainRevision },
            {},
            pages,
            diagnostic) != foliage_pages::FoliagePageStatus::Ok)
    {
        outError =
            QStringLiteral("%1's foliage is damaged. Refresh the terrain preview to cook it again.").arg(terrain.Name);
        return false;
    }
    QList<bool> hasPlants(static_cast<qsizetype>(pages.GetSpeciesCount()), false);
    for (usize index = 0; index < pages.GetPlacementCount(); ++index)
    {
        foliage_pages::FoliagePlacement placement;
        if (pages.TryGetPlacement(index, placement) == foliage_pages::FoliagePageStatus::Ok)
        {
            hasPlants[placement.Species] = true;
        }
    }
    for (usize index = 0; index < pages.GetSpeciesCount(); ++index)
    {
        foliage_pages::FoliageSpecies species;
        const WorldFoliageSpecies* speciesOrNull =
            pages.TryGetSpecies(index, species) == foliage_pages::FoliagePageStatus::Ok
                ? FindWorldFoliageSpeciesOrNull(species.Key)
                : nullptr;
        // A species whose layers grow nothing has no stand to draw.
        if (speciesOrNull == nullptr || hasPlants[static_cast<qsizetype>(index)] == false)
        {
            continue;
        }
        for (const WorldFoliagePart& source : assets.Parts)
        {
            if (source.SpeciesKey != species.Key)
            {
                continue;
            }
            PreviewFoliagePart part;
            part.TerrainId = terrain.Id;
            part.Set = setIndex;
            part.SpeciesKey = species.Key;
            part.IsCosmetic = speciesOrNull->IsCosmetic;
            part.Draw.Id = terrain.Id + QLatin1Char('#') + source.Mesh.Id;
            part.Draw.Name = terrain.Name + QStringLiteral(" ") + speciesOrNull->Name;
            part.Draw.Mesh = AddMesh(source.Mesh, inoutScene);
            part.Draw.Surface = AddSurface(assets.Materials[source.Material], inoutScene);
            part.Draw.Texture = inoutScene.Surfaces[part.Draw.Surface].Texture;
            part.Draw.FoliageLodMesh = static_cast<uint32>(AddMesh(source.LodMesh, inoutScene));
            part.Draw.FoliageLodPixels = source.LodPixels;
            part.Draw.FoliageWind = source.Wind;
            if (ExtractStand(inoutScene, part, outError) == false)
            {
                return false;
            }
            inoutScene.FoliageParts.append(part);
        }
    }
    if (inoutScene.FoliageSets.size() > static_cast<qsizetype>(content::scene_format::MAX_FOLIAGE_SETS) ||
        inoutScene.FoliageParts.size() > static_cast<qsizetype>(content::scene_format::MAX_FOLIAGE_PARTS))
    {
        outError = QStringLiteral("World exceeds the limit of %1 terrains with foliage or %2 plant meshes. Remove a "
                                  "foliage layer from one terrain.")
                       .arg(content::scene_format::MAX_FOLIAGE_SETS)
                       .arg(content::scene_format::MAX_FOLIAGE_PARTS);
        return false;
    }
    return IsWithinInstanceBudget(inoutScene, outError);
}

bool LoadCookedFoliage(RenderScene& inoutScene, QString& outError)
{
    const resources::SceneDefinition& scene = *inoutScene.Definition;
    for (const resources::SceneFoliageSet& source : scene.FoliageSets)
    {
        inoutScene.FoliageSets.append(
        {
            .SourceId = source.SourceId,
            .DomainId = source.DomainId,
            .TerrainRevision = source.TerrainRevision,
            .SampleMetres = source.SampleMetres,
            .OriginWorld = source.OriginWorld,
            .Pages = QByteArray(reinterpret_cast<const char*>(source.Pages.GetData()),
                                static_cast<qsizetype>(source.Pages.GetSize())),
        });
    }
    for (usize index = 0; index < scene.FoliageParts.GetSize(); ++index)
    {
        const resources::SceneFoliagePart& source = scene.FoliageParts[index];
        PreviewFoliagePart part;
        part.Set = source.Set;
        part.SpeciesKey = source.SpeciesKey;
        part.Variant = source.Variant;
        part.IsCosmetic = source.IsCosmetic;
        part.Draw.Id = QStringLiteral("foliage-part-%1").arg(index);
        part.Draw.Name = QStringLiteral("Foliage part %1").arg(index + 1);
        part.Draw.Mesh = static_cast<int32>(source.Mesh);
        part.Draw.Surface = static_cast<int32>(source.Material);
        part.Draw.Texture = inoutScene.Surfaces[part.Draw.Surface].Texture;
        part.Draw.FoliageLodMesh = source.LodMesh;
        part.Draw.FoliageLodPixels = source.LodPixels;
        if (ExtractStand(inoutScene, part, outError) == false)
        {
            return false;
        }
        inoutScene.FoliageParts.append(part);
    }
    return IsWithinInstanceBudget(inoutScene, outError);
}
} // namespace ludus::editor
