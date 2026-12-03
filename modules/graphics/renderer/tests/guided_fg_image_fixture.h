#pragma once

#include "guided_fg_oracle.h"

#include <ludus/content/scene_source/scene_source.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

namespace ludus::graphics::renderer::testing
{
inline constexpr foundation::uint32 FG_IMAGE_WIDTH = 24;
inline constexpr foundation::uint32 FG_IMAGE_HEIGHT = 16;
inline constexpr foundation::uint32 FG_IMAGE_PHOTON_PATHS = FG_IMAGE_WIDTH * FG_IMAGE_HEIGHT;
inline constexpr foundation::float64 FG_IMAGE_RADIUS_WORLD = 0.25;
using FgImage = foundation::StaticArray<foundation::math::Vector3d, FG_IMAGE_PHOTON_PATHS>;

struct FgImageFixture final
{
    foundation::Array<foundation::math::Vector3> PositionsWorld;
    foundation::Array<foundation::uint32> Indices;
    foundation::Array<foundation::uint32> MaterialSlots;
    foundation::Array<foundation::uint32> MaterialBindings;
    foundation::Array<SceneShaderMaterial> Materials;
    foundation::Array<FgOracleTriangle> Triangles;
    foundation::StaticArray<RenderGraphMesh, 1> Meshes;
    foundation::StaticArray<RenderGraphItem, 1> Items;
    foundation::StaticArray<ViewDescription, 1> Cameras;
    SceneShaderInputs Inputs;
    foundation::usize FirstEmitterTriangle = 0;
    foundation::math::Vector3d Emission;
    foundation::float64 FocalY = 0;

    /// Read the planar, single-emitter qualification scene. Borrowed views refer to this object's arrays.
    void Build(const content::scene_source::SceneSource& source);
};

struct FgImageOracleResult final
{
    FgImage Indirect{};
    FgImage VisibleCaustics{};
    foundation::uint64 StoredPhotons = 0;
    foundation::uint64 VisibleCausticPhotons = 0;
    foundation::uint64 LowScoreEmitted = 0;
    foundation::uint64 LowScoreVisible = 0;
};

/// Sum independent brute-force photon estimates for a scene generation. There is one diffuse gather
/// event on the camera path, two photon events, and no reuse.
void ComputeFgImageOracle(const FgImageFixture& fixture,
                          foundation::uint64 seed,
                          foundation::uint32 sampleCount,
                          FgImageOracleResult& outResult,
                          bool shouldUseFrozenGuide = false);
} // namespace ludus::graphics::renderer::testing
