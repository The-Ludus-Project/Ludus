#include "internal/scene_material.h"

#include "internal/raster_mesh_light_shadows.h"

namespace ludus::graphics::renderer::internal
{
using namespace foundation;

SceneMaterial::~SceneMaterial() noexcept
{
    if (RendererOrNull != nullptr)
    {
        static_cast<void>(RendererOrNull->Release(Handle));
    }
}
bool AreLitMaterialsEqual(const LitMaterialDescription& left, const LitMaterialDescription& right) noexcept
{
    return left.Surface == right.Surface && left.Metallic == right.Metallic && left.Roughness == right.Roughness &&
           left.SurfaceMap == right.SurfaceMap && left.NormalScale == right.NormalScale &&
           left.AreAuthoredInputsEnabled == right.AreAuthoredInputsEnabled &&
           left.MaterialUvSet == right.MaterialUvSet && left.EnvironmentOrNull == right.EnvironmentOrNull &&
           left.Emission == right.Emission && left.IsEmissionTwoSided == right.IsEmissionTwoSided &&
           left.ShouldBounceEmission == right.ShouldBounceEmission && left.EmissionMap == right.EmissionMap &&
           left.EnvironmentIrradiance == right.EnvironmentIrradiance &&
           left.EnvironmentGroundScale == right.EnvironmentGroundScale &&
           left.EnvironmentRadiance == right.EnvironmentRadiance && left.Bake == right.Bake &&
           left.Shadows == right.Shadows && left.DebugView == right.DebugView && left.Scattering == right.Scattering &&
           left.Program == right.Program && left.ProbeVolume == right.ProbeVolume &&
           left.IsRasterWater == right.IsRasterWater && left.CliffRepeatMetres == right.CliffRepeatMetres &&
           left.CliffOriginWorld == right.CliffOriginWorld && left.TerrainControlMap == right.TerrainControlMap &&
           left.TerrainDimensions == right.TerrainDimensions;
}
bool AreClusterGridsEqual(const LightClusterDescription& left, const LightClusterDescription& right) noexcept
{
    return left.WorldToGrid == right.WorldToGrid && left.Bounds.Min == right.Bounds.Min &&
           left.Bounds.Max == right.Bounds.Max;
}
bool AreMaterialShadowsEqual(const DeferredShadowAtlas& left, const DeferredShadowAtlas& right) noexcept
{
    if (left.DirectionalCount != right.DirectionalCount || left.SkyCount != right.SkyCount ||
        left.LocalSkyCount != right.LocalSkyCount || left.WidthTexels != right.WidthTexels ||
        left.HeightTexels != right.HeightTexels || left.SkyAnchorWorld != right.SkyAnchorWorld ||
        left.PunctualWords != right.PunctualWords)
    {
        return false;
    }
    // Near regions sit between the directional and the sky regions.
    const uint32 count = left.DirectionalCount + left.SkyCount + left.LocalSkyCount;
    for (uint32 index = 0; index < count; ++index)
    {
        const bool isDirectional = index < left.DirectionalCount;
        if (left.Directional[isDirectional == true ? index : index + left.NearCount] !=
            right.Directional[isDirectional == true ? index : index + right.NearCount])
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::graphics::renderer::internal
