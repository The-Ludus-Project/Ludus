#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>
#include <ludus/graphics/renderer/foliage.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/runtime/resources/scene.h>

namespace ludus::cooked_scene
{
/// @brief Renderer inputs of one decoded LUSCN scene, shared by the players.
///
/// Geometry, texture and environment bytes borrow the decoded scene, so keep that scene alive and unchanged for as
/// long as these inputs are used.
struct CookedSceneInputs
{
    foundation::Array<graphics::renderer::RenderGraphMesh> Meshes;
    foundation::Array<graphics::renderer::RenderGraphItem> Items;
    foundation::Array<graphics::renderer::SceneShaderMaterial> Materials;
    foundation::Array<graphics::renderer::DirectLight> Lights;
    foundation::Array<graphics::renderer::AnalyticSurface> AnalyticSurfaces;
    /// One stand per foliage part, shared by the parts of one species variant. Items borrow these owners.
    foundation::Array<foundation::SharedPtr<const graphics::renderer::FoliageStand>> FoliageStands;
    /// Roots of the foliage parts, counting each species variant of a set once.
    foundation::uint32 FoliagePlacements = 0;
    /// Material index of each item, in item order: the scene's objects, then its foliage parts.
    foundation::Array<foundation::uint32> MaterialBindings;
    graphics::renderer::SceneShaderInputs Inputs;

    /// @brief Convert a decoded scene's meshes, materials, objects, foliage, enabled lights, analytic surfaces and
    /// environment.
    /// @param scene Decoded scene; borrowed for the lifetime of these inputs.
    /// @param rasterUnshadowedLightIds Source IDs of lights that cast no raster shadow.
    /// @return False when storage runs out, a material's emission power cannot be resolved or foliage cannot be
    /// extracted.
    [[nodiscard]] bool Build(const resources::SceneDefinition& scene,
                             foundation::BorrowedView<const foundation::uint64> rasterUnshadowedLightIds = {}) noexcept;
    /// Point Inputs at the material, light and analytic surface tables again after one of them changed.
    void PublishTables() noexcept;

private:
    [[nodiscard]] bool appendFoliage(const resources::SceneDefinition& scene) noexcept;
};
} // namespace ludus::cooked_scene
