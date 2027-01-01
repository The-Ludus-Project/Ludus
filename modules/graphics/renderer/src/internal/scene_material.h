#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/graphics/renderer/lighting.hpp>
#include <ludus/graphics/renderer/renderer.hpp>

namespace ludus::graphics::renderer::internal
{
struct DeferredShadowAtlas;

/// One lit material that scene generations share while its inputs stay equal. The last generation releases it; the
/// renderer keeps its resources until no snapshot or submitted frame uses them.
struct SceneMaterial final
{
    SceneMaterial() noexcept = default;
    ~SceneMaterial() noexcept;
    SceneMaterial(const SceneMaterial&) = delete;
    SceneMaterial& operator=(const SceneMaterial&) = delete;

    /// Renderer of Handle, or null before the material is created.
    Renderer* RendererOrNull = nullptr;
    MaterialVersion Handle{};
    /// What creating it selected, for reports of a generation that reuses it.
    foundation::uint32 DroppedLights = 0;
    foundation::uint32 OverflowClusters = 0;
    foundation::uint32 ClusterAssignments = 0;
};
/// Whether two descriptions create the same material, given equal lights, clusters and shadow words.
/// The borrowed Lights, Clusters and BakedDirectLightIds are not compared; their owners compare the content.
[[nodiscard]] bool AreLitMaterialsEqual(const LitMaterialDescription& left,
                                        const LitMaterialDescription& right) noexcept;
/// Whether two cluster grids are the same.
[[nodiscard]] bool AreClusterGridsEqual(const LightClusterDescription& left,
                                        const LightClusterDescription& right) noexcept;
/// Whether Renderer::createLitMaterial packs the same words from both atlases. It packs no near region, so the
/// camera may move between them.
[[nodiscard]] bool AreMaterialShadowsEqual(const DeferredShadowAtlas& left, const DeferredShadowAtlas& right) noexcept;
} // namespace ludus::graphics::renderer::internal
