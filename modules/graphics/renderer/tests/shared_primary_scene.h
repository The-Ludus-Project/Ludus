#pragma once

// Mixed mesh, masked cutout, mirror, analytic sphere, and unbounded plane scene for the shared primary interaction
// parity suite (issue 3687).

#include "shared_primary_cases.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/projection.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/light_selection.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/scene_shader.hpp>

#include <cmath>

namespace ludus::graphics::renderer::testing
{
struct SharedPrimaryScene final
{
    // NOLINTNEXTLINE(performance-enum-size): 32-bit material table index.
    enum Material : foundation::uint32
    {
        Floor,
        Wall,
        Mirror,
        FrontQuad,
        SphereMat,
        TieMat,
        Masked,
        Lamp,
        MaterialCount,
    };

    static constexpr foundation::usize QUAD_VERTICES = 4;
    static constexpr foundation::usize QUAD_INDICES = 6;
    static constexpr foundation::usize MESH_COUNT = 6;
    static constexpr foundation::usize ANALYTIC_COUNT = 4;
    static constexpr foundation::usize MASK_TEXTURE_BYTES = 8; // 2x1 RGBA cutout texture matching x < 0

    using Quad = foundation::StaticArray<foundation::math::Vector3, QUAD_VERTICES>;
    using QuadUv = foundation::StaticArray<foundation::math::Vector2, QUAD_VERTICES>;

    // Floor z = 0, facing +Z.
    Quad FloorPositions{{{-5, -2, 0}, {5, -2, 0}, {5, 10, 0}, {-5, 10, 0}}};
    // Back wall y = 8, facing -Y.
    Quad WallBackPositions{{{-5, 8, 0}, {5, 8, 0}, {5, 8, 5}, {-5, 8, 5}}};
    // Mirror on left side, angled toward the off-camera analytic sphere at (-6, -4, 1.5).
    Quad MirrorPositions{{{-3.2F, 2.8F, 0.2F}, {-1.4F, 1.8F, 0.2F}, {-1.4F, 1.8F, 2.8F}, {-3.2F, 2.8F, 2.8F}}};
    // Small opaque foreground quad in front of the center sphere (x in [-0.35, 0.35], y = 1.6, z in [1.0, 1.8]).
    Quad FrontQuadPositions{{{-0.35F, 1.6F, 1.0F}, {0.35F, 1.6F, 1.0F}, {0.35F, 1.6F, 1.8F}, {-0.35F, 1.6F, 1.8F}}};
    // Tie mesh coincident with tie planes at y = 6.
    Quad TieMeshPositions{{{-1.0F, 6.0F, 2.2F}, {1.0F, 6.0F, 2.2F}, {1.0F, 6.0F, 3.4F}, {-1.0F, 6.0F, 3.4F}}};
    // Masked cutout quad in mesh-local X in [-1, 1] placed at x in [0.6, 2.6], y = 1.5, z in [0.5, 2.5].
    // Left half (local x < 0, u < 0.5) is discarded; right half (local x >= 0, u >= 0.5) is opaque.
    Quad MaskPositions{{{-1.0F, 0.0F, -1.0F}, {1.0F, 0.0F, -1.0F}, {1.0F, 0.0F, 1.0F}, {-1.0F, 0.0F, 1.0F}}};
    QuadUv MaskUvs{{{0.0F, 0.0F}, {1.0F, 0.0F}, {1.0F, 1.0F}, {0.0F, 1.0F}}};
    foundation::StaticArray<foundation::uint32, QUAD_INDICES> QuadIndices{{0, 1, 2, 0, 2, 3}};
    // 2x1 RGBA8 texture: texel 0 has alpha = 0 (hole), texel 1 has alpha = 255 (solid).
    foundation::StaticArray<foundation::uint8, MASK_TEXTURE_BYTES> MaskTexels{{230, 200, 60, 0, 230, 200, 60, 255}};
    // Emissive lamp quad at z = 6.0 facing -Z.
    Quad LampPositions{{{-1.2F, 1.0F, 6.0F}, {-1.2F, 3.0F, 6.0F}, {1.2F, 3.0F, 6.0F}, {1.2F, 1.0F, 6.0F}}};
    // NOTE: MESH_COUNT is 6, so Lamp is mesh 5 or we keep tie_mesh/mask/front/mirror/wall/lamp!
    // Wait: let's put Floor as an analytic plane or include 7 meshes. Let's use 7 meshes cleanly.
    foundation::StaticArray<foundation::float32, 1> ZeroMaskThreshold{{0.0F}};
    foundation::StaticArray<foundation::uint32, MESH_COUNT> Bindings{{Wall, Mirror, FrontQuad, TieMat, Masked, Lamp}};
    foundation::StaticArray<RenderGraphMesh, MESH_COUNT> Meshes{};
    foundation::StaticArray<RenderGraphItem, MESH_COUNT> Items{};
    foundation::StaticArray<SceneShaderMaterial, MaterialCount> Materials{};
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    foundation::StaticArray<AnalyticSurface, ANALYTIC_COUNT> Surfaces{};
    DirectLight Sun{};
    SceneShaderInputs Inputs{};

    SharedPrimaryScene()
    {
        setQuad(0, WallBackPositions, Bindings[0], SHARED_PRIMARY_SOURCE_WALL_BACK, false);
        setQuad(1, MirrorPositions, Bindings[1], SHARED_PRIMARY_SOURCE_MIRROR, false);
        setQuad(2, FrontQuadPositions, Bindings[2], SHARED_PRIMARY_SOURCE_FRONT_QUAD, false);
        setQuad(3, TieMeshPositions, Bindings[3], SHARED_PRIMARY_SOURCE_TIE_MESH, false);
        setQuad(4, MaskPositions, Bindings[4], SHARED_PRIMARY_SOURCE_MASK, true);
        Meshes[4].Geometry.Texcoords = MaskUvs.GetData();
        Items[4].MeshToWorld.Translation = {1.6F, 1.5F, 1.5F};
        setQuad(5, LampPositions, Bindings[5], SHARED_PRIMARY_SOURCE_LAMP, false);

        setMaterials();

        // Analytic floor plane z = 0, facing +Z.
        Surfaces[0] = {SHARED_PRIMARY_SOURCE_FLOOR, AnalyticSurfaceKind::Plane, {}, Floor};
        // Analytic sphere centered at (0.0, 3.0, 1.2) radius 0.6 (behind FrontQuad, in front of WallBack).
        Surfaces[1] = {SHARED_PRIMARY_SOURCE_SPHERE,
                       AnalyticSurfaceKind::Sphere,
                       {{{0.6F, 0, 0}, {0, 0.6F, 0}, {0, 0, 0.6F}}, {0.0F, 3.0F, 1.2F}},
                       SphereMat};
        // Analytic sphere behind the masked cutout quad (centered at (1.5, 3.0, 1.5) radius 0.9).
        Surfaces[2] = {SHARED_PRIMARY_SOURCE_TIE_HIGH,
                       AnalyticSurfaceKind::Sphere,
                       {{{0.9F, 0, 0}, {0, 0.9F, 0}, {0, 0, 0.9F}}, {1.5F, 3.0F, 1.5F}},
                       SphereMat};
        // Off-camera analytic sphere: mirror target and shadow caster at (-6, -4, 1.5) radius 1.2.
        Surfaces[3] = {SHARED_PRIMARY_SOURCE_OFFSCREEN,
                       AnalyticSurfaceKind::Sphere,
                       {{{1.2F, 0, 0}, {0, 1.2F, 0}, {0, 0, 1.2F}}, {-6.0F, -4.0F, 1.5F}},
                       TieMat};

        const foundation::float32 sunLength = std::sqrt(1.0F + 2.0F * 2.0F + 4.0F * 4.0F);
        Sun.SourceId = 1;
        Sun.Kind = LightKind::Directional;
        Sun.Intensity = 3.0F;
        Sun.Direction = {1.0F / sunLength, 2.0F / sunLength, -4.0F / sunLength};

        Inputs.Materials = {Materials.GetData(), Materials.GetSize()};
        Inputs.Lights = {&Sun, 1};
        Inputs.AnalyticSurfaces = {Surfaces.GetData(), Surfaces.GetSize()};
    }

    SharedPrimaryScene(const SharedPrimaryScene&) = delete;
    SharedPrimaryScene& operator=(const SharedPrimaryScene&) = delete;

    [[nodiscard]] static ViewDescription MakePerspectiveView(foundation::math::Vector3 eye,
                                                             foundation::math::Vector3 target,
                                                             foundation::uint32 width,
                                                             foundation::uint32 height,
                                                             foundation::float32 nearPlane = 0.25F,
                                                             foundation::float32 farPlane = 100.0F) noexcept
    {
        ViewDescription view;
        foundation::math::Matrix4 look;
        foundation::math::Matrix4 projection;
        (void)foundation::math::TryLookAt(eye, target, {0, 0, 1}, look);
        const foundation::float32 aspect =
            static_cast<foundation::float32>(width) / static_cast<foundation::float32>(height);
        (void)foundation::math::TryPerspectiveReverseZ(1.04719755F, aspect, nearPlane, farPlane, projection);
        view.WorldToClip = projection * look;
        view.Depth = DepthConvention::ReverseZ;
        view.CameraPosition = eye;
        const foundation::math::Vector3 forward = target - eye;
        const foundation::float32 length =
            std::sqrt(forward.X * forward.X + forward.Y * forward.Y + forward.Z * forward.Z);
        view.CameraForward = {forward.X / length, forward.Y / length, forward.Z / length};
        view.OrthographicCamera = false;
        return view;
    }

private:
    void setQuad(foundation::usize index,
                 const Quad& positions,
                 const foundation::uint32& binding,
                 foundation::uint64 sourceId,
                 bool isMasked)
    {
        Meshes[index].Geometry = {positions.GetData(),
                                  positions.GetSize(),
                                  QuadIndices.GetData(),
                                  QuadIndices.GetSize()};
        Meshes[index].MaterialBindings = {&binding, 1};
        Items[index].SourceId = sourceId;
        Items[index].MeshIndex = static_cast<foundation::uint32>(index);
        Items[index].Material.Color = {1, 1, 1, 1};
        Items[index].Coverage = isMasked == true ? RenderGraphMaterial::Masked : RenderGraphMaterial::Opaque;
        Items[index].Uniforms = {ZeroMaskThreshold.GetData(), ZeroMaskThreshold.GetSize()};
    }

    void setMaterials()
    {
        Materials[Floor].BaseColor = {0.55F, 0.55F, 0.55F};
        Materials[Floor].Roughness = 0.9F;
        Materials[Wall].BaseColor = {0.35F, 0.45F, 0.75F};
        Materials[Wall].Roughness = 0.85F;
        Materials[Mirror].BaseColor = {0.95F, 0.92F, 0.9F};
        Materials[Mirror].Metallic = 1.0F;
        Materials[Mirror].Roughness = 0.05F;
        Materials[FrontQuad].BaseColor = {0.85F, 0.25F, 0.2F};
        Materials[FrontQuad].Roughness = 0.7F;
        Materials[SphereMat].BaseColor = {0.2F, 0.8F, 0.4F};
        Materials[SphereMat].Metallic = 0.2F;
        Materials[SphereMat].Roughness = 0.35F;
        Materials[TieMat].BaseColor = {0.8F, 0.5F, 0.2F};
        Materials[TieMat].Roughness = 0.6F;
        Materials[Masked].BaseColor = {0.9F, 0.8F, 0.2F};
        Materials[Masked].Roughness = 0.7F;
        Materials[Masked].IsAlphaMasked = true;
        Materials[Masked].AlphaCutoff = 0.5F;
        Materials[Masked].ColorTexture =
            {MaskTexels.GetData(), MaskTexels.GetSize(), MaskTexels.GetSize(), 2, 1, rhi::RasterFormat::Rgba8Srgb};
        Materials[Lamp].BaseColor = {0, 0, 0};
        Materials[Lamp].Emission = {8, 7, 6};
        Materials[Lamp].IsEmissionTwoSided = false;
    }
};
} // namespace ludus::graphics::renderer::testing
