#include <ludus/graphics/renderer/world_feature.hpp>

#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
WorldFeatureSupport GetWorldFeatureSupport(const RenderGraphPrograms& programs, WorldFeature feature) noexcept
{
    if (feature == WorldFeature::Foliage)
    {
        const bool hasMaterialPass =
            programs.HasClusteredDeferred == true || programs.ForwardVertex.Inputs.IsEmpty() == false;
        return hasMaterialPass == true && programs.HasVisibilityBuffer == false &&
                       programs.HasSceneShaderInterface == false
                   ? WorldFeatureSupport::Supported
                   : WorldFeatureSupport::NotRendered;
    }
    // No raster pass draws an analytic surface, so its support follows the ray kernels' declared query providers.
    if (feature == WorldFeature::VoxelGrids)
    {
        return programs.HasVoxelQueries == true ? WorldFeatureSupport::Approximated : WorldFeatureSupport::NotRendered;
    }
    if (feature == WorldFeature::DistanceFields)
    {
        return programs.HasFieldQueries == true ? WorldFeatureSupport::Approximated : WorldFeatureSupport::NotRendered;
    }
    if (feature == WorldFeature::AnalyticSurfaces)
    {
        return programs.HasAnalyticQueries == true ? WorldFeatureSupport::Approximated
                                                   : WorldFeatureSupport::NotRendered;
    }
    // The clustered deferred resolve composes the whole Atmosphere (render_graph_atmosphere.cpp). A ray kernel draws a
    // feature only when reflection kept the table its scene function reads, so the flags follow the kernel's calls.
    if (programs.HasClusteredDeferred == true)
    {
        return WorldFeatureSupport::Supported;
    }
    switch (feature)
    {
        case WorldFeature::AtmosphereSky:
            return programs.HasAtmosphereSky == true ? WorldFeatureSupport::Approximated
                                                     : WorldFeatureSupport::NotRendered;
        case WorldFeature::AerialPerspective:
            return programs.HasAerialPerspective == true ? WorldFeatureSupport::Approximated
                                                         : WorldFeatureSupport::NotRendered;
        case WorldFeature::Fog:
        case WorldFeature::Aurora:
        case WorldFeature::CloudLayer:
        case WorldFeature::VoxelGrids:
        case WorldFeature::AnalyticSurfaces:
        case WorldFeature::Rain:
        case WorldFeature::Foliage:
        case WorldFeature::DistanceFields:
            return WorldFeatureSupport::NotRendered;
    }
    return WorldFeatureSupport::NotRendered;
}
} // namespace ludus::graphics::renderer
