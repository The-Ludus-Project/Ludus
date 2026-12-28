#pragma once

// A device-free RT1 CPU-oracle session over the reference RHI backend, with one quad mesh and lit materials.
#include "internal/lifecycle.h"
#include "internal/resources.h"
#include "reference_raster.h"

#include <ludus/content/scene_format/material.h>
#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/graphics/renderer/reference.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/raster.h>
#include <ludus/graphics/rhi/render.h>

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::renderer::test
{
using namespace ludus::foundation;
namespace math = ludus::foundation::math;
namespace format = ludus::content::scene_format;

inline constexpr uint32 SPIRV_VERSION_1_3 = 0x00010300U;
inline constexpr usize MAX_CAPTURE_STEPS = 10000;
inline constexpr float32 GLASS_INDEX = 1.5F;

inline rhi::ShaderDescription
MakeShaderArtifact(rhi::ShaderStage stage, std::string_view source, std::string_view entry) noexcept
{
    static constexpr StaticArray<uint32, rhi::internal::SPIRV_HEADER_WORDS> SPIRV_HEADER{rhi::internal::SPIRV_MAGIC,
                                                                                         SPIRV_VERSION_1_3,
                                                                                         0,
                                                                                         1,
                                                                                         0};
    return
    {
        .Stage = stage,
        .Spirv = {SPIRV_HEADER.GetData(), SPIRV_HEADER.GetSize()},
        .Wgsl = source,
        .SpirvEntry = entry,
        .WgslEntry = entry,
        .Msl = source,
        .MslEntry = entry,
    };
}

struct Rt1TraceSession final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::Renderer Renderer;
    MaterialProgram LitProgram{};
    Mesh QuadMesh{};

    Rt1TraceSession()
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::HdrAvailable = true;
        rhi::reference::ComputeAvailable = true;
        rhi::reference::HasLineFill = true;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::DeviceDescription deviceDescription;
        REQUIRE(rhi::CreateDevice({}, {}, deviceDescription, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});

        rhi::RasterShaderInput flatInputs[6]{};
        for (uint32 i = 0; i < 6; ++i)
        {
            flatInputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        rhi::RasterShaderDescription flatVertex{};
        flatVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "flat vertex", "vertexMain");
        flatVertex.Inputs = flatInputs;
        rhi::RasterShaderDescription flatFragment{};
        flatFragment.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "flat fragment", "fragmentMain");
        REQUIRE(Renderer.Initialize(Device, flatVertex, flatFragment) == rhi::RasterStatus::Ready);

        const rhi::RasterShaderInput compositeInputs[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding compositeBindings[]{
            {0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        rhi::RasterShaderDescription compositeVertex{};
        compositeVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "composite vertex", "vertexMain");
        compositeVertex.Inputs = compositeInputs;
        rhi::RasterShaderDescription compositeFragment{};
        compositeFragment.Artifact =
            MakeShaderArtifact(rhi::ShaderStage::Fragment, "composite fragment", "fragmentMain");
        compositeFragment.Bindings = compositeBindings;
        REQUIRE(Renderer.InitializeViews(compositeVertex, compositeFragment) == rhi::RasterStatus::Ready);

        rhi::RasterShaderInput litInputs[16]{};
        for (uint32 i = 0; i < 16; ++i)
        {
            litInputs[i] = {i,
                            (i == 0 || i == 7)    ? rhi::RasterVertexFormat::Float3
                            : (i == 6 || i == 15) ? rhi::RasterVertexFormat::Float2
                                                  : rhi::RasterVertexFormat::Float4};
        }
        const rhi::RasterBinding litBindings[6]{
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 8336},
            {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
            {3, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {4, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {5, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        const char* memberNames[11]{"Tint",
                                    "UvTransform",
                                    "Options",
                                    "Pbr",
                                    "Emission",
                                    "EnvironmentIrradiance",
                                    "EnvironmentRadiance",
                                    "BakeScale",
                                    "BakeUv",
                                    "Lights",
                                    "ShadowData"};
        rhi::RasterUniformMember litMembers[11]{};
        for (usize i = 0; i < 11; ++i)
        {
            litMembers[i] = {0,
                             memberNames[i],
                             i == 10 ? 656 : i * 16,
                             i >= 9 ? rhi::RasterUniformShape::Float4Array : rhi::RasterUniformShape::Float4};
        }
        rhi::RasterShaderDescription litVertex{};
        litVertex.Artifact = MakeShaderArtifact(rhi::ShaderStage::Vertex, "lit vertex", "vertexMain");
        litVertex.Inputs = litInputs;
        rhi::RasterShaderDescription litFragment{};
        litFragment.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "lit fragment", "fragmentMain");
        litFragment.Bindings = litBindings;
        litFragment.UniformMembers = litMembers;
        rhi::RasterShaderDescription litShadow = litFragment;
        litShadow.Artifact = MakeShaderArtifact(rhi::ShaderStage::Fragment, "lit shadow", "fragmentMain");
        litShadow.Bindings = {litBindings, 3};

        const rhi::RasterShaderInput outputInput[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding outputBindings[]{
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 16},
            {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        const rhi::RasterUniformMember outputMembers[]{{0, "Output", 0, rhi::RasterUniformShape::Float4}};
        rhi::RasterShaderDescription outputVertex = litVertex;
        outputVertex.Inputs = outputInput;
        rhi::RasterShaderDescription outputFragment = litFragment;
        outputFragment.Bindings = outputBindings;
        outputFragment.UniformMembers = outputMembers;
        rhi::RasterShaderDescription shadowOnly = litShadow;
        shadowOnly.Bindings = {};
        shadowOnly.UniformMembers = {};
        REQUIRE(Renderer.InitializeLighting(outputVertex, outputFragment, shadowOnly) == rhi::RasterStatus::Ready);
        rhi::RasterStatus programStatus = Renderer.PrewarmLitProgram(litVertex, litFragment, litShadow, LitProgram);
        for (usize i = 0; i < 20 && programStatus == rhi::RasterStatus::Pending; ++i)
        {
            programStatus = Renderer.GetStatus(LitProgram);
        }
        REQUIRE(programStatus == rhi::RasterStatus::Ready);

        const ReferenceRenderingOptions options{ReferenceTraversal::CpuOracle, usize{8} * 1024 * 1024, 0, 8};
        REQUIRE(Renderer.EnableReferenceRendering({}, options) == rhi::RasterStatus::Ready);

        // Unit quad in XY spanning [-1, 1] x [-1, 1] at z = 0, facing -Z.
        const math::Vector3 positions[4]{{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
        const math::Vector3 normals[4]{{0, 0, -1}, {0, 0, -1}, {0, 0, -1}, {0, 0, -1}};
        const uint32 indices[6]{0, 2, 1, 0, 3, 2};
        MeshDescription meshDescription{positions, 4, indices, 6};
        meshDescription.Normals = normals;
        REQUIRE(Renderer.CreateMesh(meshDescription, QuadMesh) == rhi::RasterStatus::Ready);
    }

    MaterialVersion CreateDiffuseMaterial(math::Vector3 albedo)
    {
        LitMaterialDescription description{};
        description.Surface.Tint = {albedo.X, albedo.Y, albedo.Z, 1.0F};
        description.Roughness = 1.0F;
        description.Metallic = 0.0F;
        description.Scattering.Model = format::MaterialModel::Diffuse;
        MaterialVersion version{};
        LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    MaterialVersion CreateEmissiveMaterial(math::Vector3 emission)
    {
        LitMaterialDescription description{};
        description.Surface.Tint = {0.0F, 0.0F, 0.0F, 1.0F};
        description.Roughness = 1.0F;
        description.Metallic = 0.0F;
        description.Emission = emission;
        description.Scattering.Model = format::MaterialModel::Diffuse;
        MaterialVersion version{};
        LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    MaterialVersion CreateGlossyMaterial(math::Vector3 tint, float32 roughness)
    {
        LitMaterialDescription description{};
        description.Surface.Tint = {tint.X, tint.Y, tint.Z, 1.0F};
        description.Roughness = roughness;
        description.Metallic = 1.0F;
        description.Scattering.Model = format::MaterialModel::MetallicRoughness;
        MaterialVersion version{};
        LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    MaterialVersion CreateConductorMirrorMaterial()
    {
        LitMaterialDescription description{};
        description.Surface.Tint = {1.0F, 1.0F, 1.0F, 1.0F};
        description.Scattering.Model = format::MaterialModel::Conductor;
        description.Scattering.Eta[0] = 0.2F;
        description.Scattering.Eta[1] = 0.2F;
        description.Scattering.Eta[2] = 0.2F;
        description.Scattering.K[0] = 3.0F;
        description.Scattering.K[1] = 3.0F;
        description.Scattering.K[2] = 3.0F;
        description.Scattering.AlphaU = 0.05F;
        description.Scattering.AlphaV = 0.05F;
        MaterialVersion version{};
        LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    MaterialVersion CreateGlassMaterial(format::MaterialModel model)
    {
        LitMaterialDescription description{};
        description.Surface.Tint = {1.0F, 1.0F, 1.0F, 1.0F};
        description.Scattering = format::MakeDielectricScattering(model, { .IndexD = GLASS_INDEX });
        description.Scattering.AlphaU = format::MIN_MATERIAL_ALPHA;
        description.Scattering.AlphaV = format::MIN_MATERIAL_ALPHA;
        MaterialVersion version{};
        LightSelection selection{};
        REQUIRE(Renderer.CreateLitMaterial(LitProgram, description, version, selection) == rhi::RasterStatus::Ready);
        return version;
    }

    void FinishCapture(ReferenceCapture capture)
    {
        rhi::RasterStatus status = rhi::RasterStatus::Pending;
        for (usize step = 0; step < MAX_CAPTURE_STEPS && status == rhi::RasterStatus::Pending; ++step)
        {
            status = Renderer.AdvanceReferenceCapture(capture);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
    }
};

inline SceneItem MakeQuadItem(Mesh mesh,
                              MaterialVersion material,
                              math::Vector3 translation,
                              uint64 sourceId,
                              math::Vector3 scale = {1, 1, 1})
{
    SceneItem item{};
    item.SourceId = sourceId;
    item.Geometry = mesh;
    item.Surface = material;
    item.Transform.Columns[0] = {scale.X, 0, 0};
    item.Transform.Columns[1] = {0, scale.Y, 0};
    item.Transform.Columns[2] = {0, 0, scale.Z};
    item.Transform.Translation = translation;
    return item;
}
} // namespace ludus::graphics::renderer::test
