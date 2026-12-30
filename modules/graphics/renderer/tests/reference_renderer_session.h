#pragma once

// A Renderer on the RHI's reference backend, which records raster commands without executing shader code and can
// refuse a submission. Link ludus_rhi_reference_backend and ludus_rhi_reference_device, and call it from one thread.

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <ludus/graphics/renderer/materials.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/raster.h>

#include "internal/lifecycle.h"
#include "internal/resources.h"
#include "reference_raster.h"

#include <catch2/catch_test_macros.hpp>

#include <string_view>

namespace ludus::graphics::rhi::backend
{
extern foundation::uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend

namespace ludus::graphics::renderer::testing
{
using namespace foundation;

// The reference backend records raster commands without executing shader code. Its RHI registry
// still requires an artifact for the selected API, including a SPIR-V module header for Vulkan.
inline rhi::ShaderDescription
MakeFixtureShaderArtifact(rhi::ShaderStage stage, std::string_view source, std::string_view entry) noexcept
{
    constexpr uint32 SPIRV_VERSION_1_3 = 0x00010300U;
    static constexpr StaticArray<uint32, rhi::internal::SPIRV_HEADER_WORDS>
        SPIRV_MODULE_HEADER{rhi::internal::SPIRV_MAGIC, SPIRV_VERSION_1_3, 0, 1, 0};
    return
    {
        .Stage = stage,
        .Spirv = {SPIRV_MODULE_HEADER.GetData(), SPIRV_MODULE_HEADER.GetSize()},
        .Wgsl = source,
        .SpirvEntry = entry,
        .WgslEntry = entry,
        .Msl = source,
        .MslEntry = entry,
    };
}

/// Owns the process-wide reference device; make one at a time.
struct ReferenceRendererSession final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
    renderer::Renderer Renderer;
    renderer::Mesh Mesh;
    explicit ReferenceRendererSession(bool isHdrAvailable = true,
                                      const Limits& limits = {},
                                      const rhi::StorageLimits& storage = {},
                                      bool isComputeAvailable = true,
                                      bool hasLineFill = true,
                                      rhi::Backend backend = rhi::Backend::WebGPU)
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::HdrAvailable = isHdrAvailable;
        rhi::reference::ComputeAvailable = isComputeAvailable;
        rhi::reference::HasLineFill = hasLineFill;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = backend;
        rhi::backend::IsSelectionSupported = true;
        rhi::DeviceDescription deviceDescription;
        deviceDescription.Storage = storage;
        REQUIRE(rhi::CreateDevice({}, {}, deviceDescription, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        Initialize(Renderer, limits);
        const math::Vector3 positions[]{{-.1F, -.1F, .5F}, {.1F, -.1F, .5F}, {0, .1F, .5F}};
        const uint32 indices[]{0, 1, 2};
        REQUIRE(Renderer.CreateMesh({positions, 3, indices, 3}, Mesh) == rhi::RasterStatus::Ready);
    }
    void Initialize(renderer::Renderer& inoutRenderer, const Limits& limits = {})
    {
        REQUIRE(InitializeStatus(inoutRenderer, limits) == rhi::RasterStatus::Ready);
    }
    rhi::RasterStatus InitializeStatus(renderer::Renderer& inoutRenderer, const Limits& limits)
    {
        rhi::RasterShaderInput inputs[6];
        for (uint32 i = 0; i < 6; ++i)
        {
            inputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        rhi::RasterShaderDescription vertex;
        rhi::RasterShaderDescription fragment;
        vertex.Artifact = MakeFixtureShaderArtifact(rhi::ShaderStage::Vertex, "flat vertex fixture", "vertexMain");
        vertex.Inputs = inputs;
        fragment.Artifact =
            MakeFixtureShaderArtifact(rhi::ShaderStage::Fragment, "flat fragment fixture", "fragmentMain");
        return inoutRenderer.Initialize(Device, vertex, fragment, limits);
    }
    void EnableViews()
    {
        const rhi::RasterShaderInput inputs[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding bindings[]{{0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                                            {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        rhi::RasterShaderDescription vertex;
        rhi::RasterShaderDescription fragment;
        vertex.Artifact = MakeFixtureShaderArtifact(rhi::ShaderStage::Vertex, "composite vertex fixture", "vertexMain");
        vertex.Inputs = inputs;
        fragment.Artifact =
            MakeFixtureShaderArtifact(rhi::ShaderStage::Fragment, "composite fragment fixture", "fragmentMain");
        fragment.Bindings = bindings;
        REQUIRE(Renderer.InitializeViews(vertex, fragment) == rhi::RasterStatus::Ready);
    }
    rhi::RasterStatus EnableGrid()
    {
        rhi::RasterShaderInput inputs[12];
        for (uint32 i = 0; i < 12; ++i)
        {
            inputs[i] = {i, i == 0 ? rhi::RasterVertexFormat::Float3 : rhi::RasterVertexFormat::Float4};
        }
        rhi::RasterShaderDescription vertex;
        rhi::RasterShaderDescription fragment;
        vertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        vertex.Artifact.Wgsl = "grid vertex fixture";
        vertex.Artifact.WgslEntry = "vertexMain";
        vertex.Inputs = inputs;
        fragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        fragment.Artifact.Wgsl = "grid fragment fixture";
        fragment.Artifact.WgslEntry = "fragmentMain";
        return Renderer.InitializeGrid(vertex, fragment);
    }
    ~ReferenceRendererSession()
    {
        Renderer.Reset();
        rhi::Shutdown();
    }
    [[nodiscard]] SceneItem Item(uint64 id, math::Vector3 translation = {}) const
    {
        SceneItem item;
        item.Geometry = Mesh;
        item.SourceId = id;
        item.Transform.Translation = translation;
        return item;
    }
};

/// Shader interfaces for the lit, shadow and output passes of a ReferenceRendererSession.
struct LitFixture final
{
    rhi::RasterShaderInput Inputs[16];
    // The two unlisted entries use RasterBinding's default member initializers.
    // NOLINTNEXTLINE(bugprone-invalid-enum-default-initialization)
    rhi::RasterBinding Bindings[8]{{0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 8336},
                                   {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                                   {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0},
                                   {3, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                                   {4, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
                                   {5, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
    rhi::RasterUniformMember Members[14];
    rhi::RasterShaderDescription Vertex;
    rhi::RasterShaderDescription Fragment;
    rhi::RasterShaderDescription Shadow;
    explicit LitFixture(bool isClustered = false)
    {
        for (uint32 i = 0; i < 16; ++i)
        {
            Inputs[i] = {i,
                         (i == 0 || i == 7)    ? rhi::RasterVertexFormat::Float3
                         : (i == 6 || i == 15) ? rhi::RasterVertexFormat::Float2
                                               : rhi::RasterVertexFormat::Float4};
        }
        const char* names[]{"Tint",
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
        for (usize i = 0; i < 11; ++i)
        {
            Members[i] = {0,
                          names[i],
                          i == 10 ? 656 : i * 16,
                          i >= 9 ? rhi::RasterUniformShape::Float4Array : rhi::RasterUniformShape::Float4};
        }
        Vertex.Artifact = MakeFixtureShaderArtifact(rhi::ShaderStage::Vertex, "lit vertex", "vertexMain");
        Vertex.Inputs = Inputs;
        Fragment.Artifact = MakeFixtureShaderArtifact(rhi::ShaderStage::Fragment, "lit fragment", "fragmentMain");
        if (isClustered == true)
        {
            Bindings[0].MinSize = 16096;
            Bindings[6] = {6, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0};
            Bindings[7] = {7, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0};
            Members[10].Offset = 8336;
            Members[11] = {0, "GridRows", 16016, rhi::RasterUniformShape::Float4Array};
            Members[12] = {0, "GridMinimum", 16064, rhi::RasterUniformShape::Float4};
            Members[13] = {0, "GridScale", 16080, rhi::RasterUniformShape::Float4};
        }
        Fragment.Bindings = {Bindings, isClustered == true ? 8U : 6U};
        Fragment.UniformMembers = {Members, isClustered == true ? 14U : 11U};
        Shadow = Fragment;
        Shadow.Artifact = MakeFixtureShaderArtifact(rhi::ShaderStage::Fragment, "masked shadow", "fragmentMain");
        Shadow.Bindings = {Bindings, 3};
    }
    void Enable(ReferenceRendererSession& inoutSession)
    {
        inoutSession.EnableViews();
        const rhi::RasterShaderInput input[]{{0, rhi::RasterVertexFormat::Float4}};
        const rhi::RasterBinding bindings[]{
            {0, rhi::RasterBindingKind::UniformBuffer, rhi::RasterVisibility::Fragment, 16},
            {1, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
            {2, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}};
        const rhi::RasterUniformMember members[]{{0, "Output", 0, rhi::RasterUniformShape::Float4}};
        rhi::RasterShaderDescription vertex = Vertex;
        vertex.Inputs = input;
        rhi::RasterShaderDescription fragment = Fragment;
        fragment.Bindings = bindings;
        fragment.UniformMembers = members;
        rhi::RasterShaderDescription shadow = Shadow;
        shadow.Bindings = {};
        shadow.UniformMembers = {};
        REQUIRE(inoutSession.Renderer.InitializeLighting(vertex, fragment, shadow) == rhi::RasterStatus::Ready);
    }
    MaterialProgram Prewarm(ReferenceRendererSession& inoutSession)
    {
        MaterialProgram program;
        rhi::RasterStatus status = inoutSession.Renderer.PrewarmLitProgram(Vertex, Fragment, Shadow, program);
        for (usize i = 0; i < 20 && status == rhi::RasterStatus::Pending; ++i)
        {
            status = inoutSession.Renderer.GetStatus(program);
        }
        REQUIRE(status == rhi::RasterStatus::Ready);
        return program;
    }
};
} // namespace ludus::graphics::renderer::testing
