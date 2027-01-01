#include "../shaders/renderer_gpu_preview_layout.h"
#include "internal/lifecycle.h"
#include "reference_raster.h"
#include "render_graph_scratch.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/deferred_layout.h>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <limits>
#include <new>
#include <string_view>

using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace format = ludus::content::render_graph_format;
namespace ludus::graphics::rhi::backend
{
extern uint32 PendingToken;
extern StartupError ImmediateError;
extern FrameStatus NextFrame;
extern Backend ActiveKind;
extern bool IsSelectionSupported;
} // namespace ludus::graphics::rhi::backend
namespace
{
constexpr usize COMPOSITE_INPUT_COUNT = 1;
constexpr usize COMPOSITE_BINDING_COUNT = 2;
constexpr usize VERTEX_COUNT = 3;
constexpr usize INDEX_COUNT = 3;
constexpr uint32 WIDTH = 96;
constexpr uint32 HEIGHT = 64;
constexpr uint8 HOST_INTERFACE = 0xA5;
constexpr uint8 OTHER_INTERFACE = 0x5A;
constexpr std::string_view VERTEX_TEXT = "flat vertex fixture";
constexpr std::string_view FRAGMENT_TEXT = "flat fragment fixture";
constexpr std::string_view METAL_TEXT = "metal fixture";
constexpr std::string_view GLSL_TEXT = "glsl es fixture";
constexpr usize SPIRV_WORD_COUNT = 5;
/// SPIR-V magic and version 1.3 lead; the rest set high bits and differ in every byte.
constexpr StaticArray<uint32, SPIRV_WORD_COUNT> SPIRV_WORDS{
    {0x07230203U, 0x00010300U, 0x80FF0001U, 0xFFFFFFFFU, 0x01020304U}};
/// Bytes of a stage artifact whose length is not a whole number of SPIR-V words.
constexpr std::string_view PARTIAL_WORD = "\x03\x02\x23\x07\x01\x03";

/// Independent little-endian writer for the runtime_package.h layout.
struct PackageWriter final
{
    Array<uint8> Bytes;
    /// Whether stage records name their program, from format::PROGRAM_NAME_PACKAGE_VERSION.
    bool HasProgramNames = false;
    void WriteWord(uint32 value)
    {
        for (usize i = 0; i < sizeof(uint32); ++i)
        {
            Bytes.Add(static_cast<uint8>((value >> (8U * i)) & 0xFFU));
        }
    }
    /// Empty storage, scene resources, warm-up counts and recipe table for the selected version.
    // The package version selects which words exist; the scene resource bits are that word's value.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters)
    void WriteSceneResources(uint32 version, uint32 sceneResources = 0, uint32 warmup = 0, uint32 recipeCount = 0)
    // NOLINTEND(bugprone-easily-swappable-parameters)
    {
        if (version >= format::NATIVE_GRAPH_RECORD_PACKAGE_VERSION)
        {
            WriteWord(0);
        }
        if (version >= format::RECORD_READER_PACKAGE_VERSION)
        {
            WriteWord(0);
        }
        if (version >= format::STORAGE_PACKAGE_VERSION)
        {
            WriteWord(0);
        }
        if (version >= format::LTC_TABLE_PACKAGE_VERSION)
        {
            WriteWord(sceneResources);
        }
        if (version >= format::CAPTURE_WARMUP_PACKAGE_VERSION)
        {
            for (usize program = 0; program < format::MAX_RAY_PROGRAMS; ++program)
            {
                WriteWord(program == 0 ? warmup : 0);
            }
        }
        if (version >= format::RECIPE_KEY_PACKAGE_VERSION)
        {
            WriteWord(recipeCount);
        }
    }
    void WritePadded(std::string_view text)
    {
        for (const char character : text)
        {
            Bytes.Add(static_cast<uint8>(character));
        }
        while (Bytes.GetSize() % sizeof(uint32) != 0)
        {
            Bytes.Add(0);
        }
    }
    void WriteIdentity(uint8 value)
    {
        for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
        {
            Bytes.Add(value);
        }
    }
};
struct PackageOptions final
{
    uint8 Interface = HOST_INTERFACE;
    uint8 Generation = 1;
    /// Vertex interface identity, written from format::NAMED_UNIFORM_PACKAGE_VERSION.
    uint8 VertexInterface = HOST_INTERFACE;
    uint32 Version = format::PACKAGE_VERSION;
    uint32 ViewNumerator = 0;
    uint32 ViewDenominator = 1;
    uint32 Backing = 0;
    uint32 SceneData = ::ludus::content::render_graph_format::SCENE_DATA_ALL;
    uint32 AccumulationSamples = 0;
    uint32 CaptureWarmupSamples = 0;
    uint32 RecipeCount = 0;
    format::ShaderTarget RecipeTarget = format::ShaderTarget::Wgsl;
    uint32 SourceColor = format::ABSENT;
    float32 ToneMappingExposure = 0;
    uint32 DenoisingQuality = 0;
    /// Raw pass word, written from format::SPATIAL_ANTIALIASING_PACKAGE_VERSION.
    uint32 Antialiasing = 0;
    /// Raw pass words, written from format::SCENE_DOMAIN_PACKAGE_VERSION.
    uint32 SceneIntent = 0;
    uint32 SceneService = 0;
    format::RayTraversal Traversal = format::RayTraversal::NativeQuery;
    format::DisplayCurve ToneMappingCurve = format::DisplayCurve::Reinhard;
    format::Technique Program = format::Technique::ColorAndDepth;
    std::string_view PassName = "Scene/Opaque";
    bool HasDepthStages = true;
    /// Bind one Material {Float3 tint; Float32 gain} block to the color fragment at slot 0.
    bool HasUniforms = false;
};
constexpr uint32 MATERIAL_VALUE_COUNT = 4;
constexpr uint32 WGSL_MATERIAL_BYTES = 16;
constexpr uint32 METAL_MATERIAL_BYTES = 32;
constexpr std::string_view BLOCK_NAME = "material_block";
constexpr std::string_view PROGRAM_NAME = "fixture/program";
/// Write one stage record; artifact holds the raw bytes for any target, including SPIR-V words.
void WriteStage(PackageWriter& inoutWriter,
                format::StageRole role,
                format::ShaderTarget target,
                std::string_view artifact,
                std::string_view entry,
                std::string_view block = {})
{
    const bool isVertex = static_cast<uint32>(role) % format::TECHNIQUE_STAGE_COUNT == 0;
    inoutWriter.WriteWord(static_cast<uint32>(role));
    inoutWriter.WriteWord(static_cast<uint32>(target));
    inoutWriter.WriteWord(isVertex == true ? static_cast<uint32>(format::STATIC_INPUT_COUNT) : 0);
    inoutWriter.WriteWord(static_cast<uint32>(entry.size()));
    inoutWriter.WriteWord(static_cast<uint32>(artifact.size()));
    inoutWriter.WriteWord(block.empty() == true ? 0 : 1);
    if (inoutWriter.HasProgramNames == true)
    {
        inoutWriter.WriteWord(static_cast<uint32>(PROGRAM_NAME.size()));
        inoutWriter.WritePadded(PROGRAM_NAME);
    }
    for (uint32 i = 0; isVertex == true && i < format::STATIC_INPUT_COUNT; ++i)
    {
        inoutWriter.WriteWord(i);
        inoutWriter.WriteWord(static_cast<uint32>(i == 0 ? format::InputFormat::Float3 : format::InputFormat::Float4));
    }
    if (block.empty() == false)
    {
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(static_cast<uint32>(block.size()));
        inoutWriter.WritePadded(block);
    }
    inoutWriter.WritePadded(entry);
    inoutWriter.WritePadded(artifact);
}
void WriteStage(PackageWriter& inoutWriter, format::StageRole role, std::string_view text, std::string_view entry)
{
    WriteStage(inoutWriter, role, format::ShaderTarget::Wgsl, text, entry);
}
/// One exported RGBA8 color plus its private depth, one camera and one ColorAndDepth pass.
void WritePlan(PackageWriter& inoutWriter, const PackageOptions& options, uint32 stageCount)
{
    inoutWriter.HasProgramNames = options.Version >= format::PROGRAM_NAME_PACKAGE_VERSION;
    inoutWriter.WriteWord(format::PACKAGE_MAGIC);
    inoutWriter.WriteWord(options.Version);
    inoutWriter.WriteWord(2);
    inoutWriter.WriteWord(1);
    inoutWriter.WriteWord(1);
    inoutWriter.WriteWord(options.HasUniforms == true ? MATERIAL_VALUE_COUNT : 0);
    inoutWriter.WriteWord(options.HasUniforms == true ? 1 : 0);
    inoutWriter.WriteWord(options.HasUniforms == true ? 2 : 0);
    inoutWriter.WriteWord(options.HasUniforms == true ? 4 : 0);
    inoutWriter.WriteWord(stageCount);
    inoutWriter.WriteIdentity(options.Interface);
    inoutWriter.WriteIdentity(options.Generation);
    if (options.Version >= format::NAMED_UNIFORM_PACKAGE_VERSION)
    {
        inoutWriter.WriteIdentity(options.VertexInterface);
    }
    for (const uint32 aspect : {static_cast<uint32>(format::Aspect::Color), static_cast<uint32>(format::Aspect::Depth)})
    {
        inoutWriter.WriteWord(WIDTH);
        inoutWriter.WriteWord(HEIGHT);
        inoutWriter.WriteWord(aspect);
        inoutWriter.WriteWord(options.Backing);
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(aspect == 0 ? 1 : 0);
        if (options.Version >= format::VIEW_PACKAGE_VERSION)
        {
            inoutWriter.WriteWord(options.ViewNumerator);
            inoutWriter.WriteWord(options.ViewDenominator);
        }
        if (options.Version >= format::PIXEL_BUFFER_PACKAGE_VERSION)
        {
            inoutWriter.WriteWord(0);
        }
    }
    inoutWriter.WriteWord(0);
    for (const uint32 value : {static_cast<uint32>(options.Program),
                               0U,
                               0U,
                               1U,
                               static_cast<uint32>(format::Load::Clear),
                               static_cast<uint32>(format::Store::Store),
                               static_cast<uint32>(format::Load::Clear),
                               static_cast<uint32>(format::Store::Store),
                               0U})
    {
        inoutWriter.WriteWord(value);
    }
    if (options.Version >= format::SCENE_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.SceneData);
    }
    if (options.Version >= format::ORDERED_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(format::ABSENT);
        inoutWriter.WriteWord(format::ABSENT);
    }
    if (options.Version >= format::VISIBILITY_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(format::ABSENT);
        inoutWriter.WriteWord(format::ABSENT);
    }
    if (options.Version >= format::ACCUMULATION_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.AccumulationSamples);
    }
    if (options.Version >= format::TONE_MAPPING_PACKAGE_VERSION)
    {
        uint32 exposureBits = 0;
        std::memcpy(&exposureBits, &options.ToneMappingExposure, sizeof(exposureBits));
        inoutWriter.WriteWord(exposureBits);
    }
    if (options.Version >= format::BILINEAR_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.SourceColor);
    }
    if (options.Version >= format::DENOISING_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.DenoisingQuality);
    }
    if (options.Version >= format::SOFTWARE_RAY_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(static_cast<uint32>(options.Traversal));
    }
    if (options.Version >= format::RASTER_TONE_MAPPING_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(static_cast<uint32>(options.ToneMappingCurve));
    }
    if (options.Version >= format::SCENE_WORK_ITEMS_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::STORAGE_TEXTURE_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::IMAGE_LAUNCH_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(0);
    }
    if (options.HasUniforms == false)
    {
        return;
    }
    // Binding: ColorAndDepth fragment slot 0 reads values [0, 4).
    for (const uint32 value : {static_cast<uint32>(format::Technique::ColorAndDepth),
                               0U,
                               static_cast<uint32>(format::Visibility::Fragment),
                               0U,
                               MATERIAL_VALUE_COUNT})
    {
        inoutWriter.WriteWord(value);
    }
    // WGSL packs gain at 12 in 16 bytes; Metal pads tint to 16 bytes, so gain is at 16 of 32.
    for (const uint32 value : {0U,
                               static_cast<uint32>(format::ShaderTarget::Wgsl),
                               WGSL_MATERIAL_BYTES,
                               0U,
                               static_cast<uint32>(format::ShaderTarget::Metal),
                               METAL_MATERIAL_BYTES})
    {
        inoutWriter.WriteWord(value);
    }
    for (const format::ShaderTarget target : {format::ShaderTarget::Wgsl, format::ShaderTarget::Metal})
    {
        for (const uint32 value : {0U, static_cast<uint32>(target), 0U, 3U, 0U})
        {
            inoutWriter.WriteWord(value);
        }
        for (const uint32 value :
             {0U, static_cast<uint32>(target), 3U, 1U, target == format::ShaderTarget::Wgsl ? 12U : 16U})
        {
            inoutWriter.WriteWord(value);
        }
    }
}
/// Words of the one pass and both resources that versions after format::NAMED_PACKAGE_VERSION append.
void WritePassExtensions(PackageWriter& inoutWriter, const PackageOptions& options)
{
    // The one pass reads no shader or additional sampled textures and clears none.
    if (options.Version >= format::SAMPLED_TEXTURES_PACKAGE_VERSION)
    {
        for (uint32 slot = 0; slot < format::MAX_SHADER_TEXTURES; ++slot)
        {
            inoutWriter.WriteWord(format::ABSENT);
        }
        for (uint32 slot = 1; slot < format::MAX_SAMPLED_TEXTURES; ++slot)
        {
            inoutWriter.WriteWord(format::ABSENT);
        }
    }
    if (options.Version >= format::SHADER_TEXTURE_CLEAR_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::PROGRAM_COMPUTE_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::COLOR_ENCODING_PACKAGE_VERSION)
    {
        // Both resources keep their default encoding.
        inoutWriter.WriteWord(0);
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::DRAW_SELECTION_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(0);
    }
    if (options.Version >= format::SPATIAL_ANTIALIASING_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.Antialiasing);
    }
    if (options.Version >= format::SCENE_DOMAIN_PACKAGE_VERSION)
    {
        inoutWriter.WriteWord(options.SceneIntent);
        inoutWriter.WriteWord(options.SceneService);
    }
}
Array<uint8> MakePackageBytes(const PackageOptions& options)
{
    PackageWriter writer;
    WritePlan(writer, options, options.HasDepthStages == true ? 4 : 2);
    WriteStage(writer, format::StageRole::ColorVertex, VERTEX_TEXT, "VertexMain");
    WriteStage(writer, format::StageRole::ColorFragment, FRAGMENT_TEXT, "FragmentMain");
    if (options.HasDepthStages == true)
    {
        WriteStage(writer, format::StageRole::DepthVertex, VERTEX_TEXT, "VertexMain");
        WriteStage(writer, format::StageRole::DepthFragment, FRAGMENT_TEXT, "FragmentMain");
    }
    writer.WriteSceneResources(options.Version, 0, options.CaptureWarmupSamples, options.RecipeCount);
    for (uint32 recipe = 0; recipe < options.RecipeCount; ++recipe)
    {
        writer.WriteWord(static_cast<uint32>(format::Technique::ColorAndDepth));
        writer.WriteWord(static_cast<uint32>(options.RecipeTarget));
        writer.WriteIdentity(0xCD);
    }
    if (options.Version >= format::NAMED_PACKAGE_VERSION)
    {
        writer.WriteWord(static_cast<uint32>(options.PassName.size()));
        writer.WritePadded(options.PassName);
    }
    WritePassExtensions(writer, options);
    return Move(writer.Bytes);
}
/// Encode SPIRV_WORDS little-endian, independently of the decoder under test.
Array<uint8> MakeSpirvBytes()
{
    PackageWriter writer;
    for (const uint32 word : SPIRV_WORDS)
    {
        writer.WriteWord(word);
    }
    return Move(writer.Bytes);
}
std::string_view AsText(const Array<uint8>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.GetData()), bytes.GetSize()};
}
/// Color-only generation carrying every artifact target for both stages, as a cook
/// for Metal, Vulkan and the browser together would write it.
Array<uint8> MakeMultiTargetPackageBytes(std::string_view vertexSpirv, bool hasFragmentSpirv)
{
    const Array<uint8> fragmentSpirv = MakeSpirvBytes();
    PackageWriter writer;
    WritePlan(writer, {}, hasFragmentSpirv == true ? 8 : 7);
    WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::Metal, METAL_TEXT, "vertexMain");
    WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::Spirv, vertexSpirv, "VertexMain");
    WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::Wgsl, VERTEX_TEXT, "VertexMain");
    WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::GlslEs, GLSL_TEXT, "main");
    WriteStage(writer, format::StageRole::ColorFragment, format::ShaderTarget::Metal, METAL_TEXT, "fragmentMain");
    if (hasFragmentSpirv == true)
    {
        WriteStage(writer,
                   format::StageRole::ColorFragment,
                   format::ShaderTarget::Spirv,
                   AsText(fragmentSpirv),
                   "FragmentMain");
    }
    WriteStage(writer, format::StageRole::ColorFragment, format::ShaderTarget::Wgsl, FRAGMENT_TEXT, "FragmentMain");
    WriteStage(writer, format::StageRole::ColorFragment, format::ShaderTarget::GlslEs, GLSL_TEXT, "main");
    writer.WriteSceneResources(format::PACKAGE_VERSION);
    writer.WriteWord(static_cast<uint32>(PackageOptions{}.PassName.size()));
    writer.WritePadded(PackageOptions{}.PassName);
    return Move(writer.Bytes);
}
/// DXIL-like container bytes: binary, with zero and non-UTF-8 bytes, never decoded as text.
/// The literal splits after \x01 because a hex escape would otherwise also consume the 'b'.
constexpr std::string_view DXIL_BYTES{"DXBC\0\xff\x80\x01"
                                      "binary container",
                                      24};
/// A color generation carrying WGSL and DXIL stages; vertexTarget names the DXIL vertex record's target.
Array<uint8> MakeDxilPackageBytes(uint32 vertexTarget)
{
    PackageWriter writer;
    WritePlan(writer, {}, 4);
    WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::Wgsl, VERTEX_TEXT, "VertexMain");
    WriteStage(writer,
               format::StageRole::ColorVertex,
               static_cast<format::ShaderTarget>(vertexTarget),
               DXIL_BYTES,
               "VertexMain");
    WriteStage(writer, format::StageRole::ColorFragment, format::ShaderTarget::Wgsl, FRAGMENT_TEXT, "FragmentMain");
    WriteStage(writer, format::StageRole::ColorFragment, format::ShaderTarget::Dxil, DXIL_BYTES, "FragmentMain");
    writer.WriteSceneResources(format::PACKAGE_VERSION);
    writer.WriteWord(static_cast<uint32>(PackageOptions{}.PassName.size()));
    writer.WritePadded(PackageOptions{}.PassName);
    return Move(writer.Bytes);
}
core::UniquePtr<renderer::RenderGraphPackage> MakePackage(const PackageOptions& options)
{
    const Array<uint8> bytes = MakePackageBytes(options);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}
/// RG4 workload: the single-export generation with two unexported scratch backings.
constexpr uint32 SCRATCH_COUNT = 2;
constexpr usize TEXTURE = static_cast<usize>(rhi::internal::RasterKind::Texture);
core::UniquePtr<renderer::RenderGraphPackage>
MakeScratchPackage(uint8 generation,
                   const ludus::render_graph_scratch::ScratchShape& shape = {SCRATCH_COUNT, WIDTH, HEIGHT})
{
    PackageOptions options;
    options.Generation = generation;
    const Array<uint8> offscreen = MakePackageBytes(options);
    Array<uint8> bytes;
    REQUIRE(ludus::render_graph_scratch::WriteScratchGeneration({offscreen.GetData(), offscreen.GetSize()},
                                                                shape,
                                                                bytes) == true);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
    REQUIRE(package.Get() != nullptr);
    REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    return package;
}
renderer::RenderGraphPackageStatus DecodeBytes(const Array<uint8>& bytes)
{
    renderer::RenderGraphPackage package;
    const renderer::RenderGraphPackageStatus status = package.Decode({bytes.GetData(), bytes.GetSize()});
    CHECK(package.IsLoaded() == (status == renderer::RenderGraphPackageStatus::Ready));
    return status;
}
struct ActivationFixture final
{
    rhi::DeviceHandle Device{};
    rhi::SurfaceHandle Surface{};
    renderer::RenderGraphActivation Activation;
    StaticArray<uint8, format::IDENTITY_BYTES> Interface{};
    StaticArray<rhi::RasterShaderInput, COMPOSITE_INPUT_COUNT> CompositeInputs{{{0, rhi::RasterVertexFormat::Float4}}};
    StaticArray<rhi::RasterBinding, COMPOSITE_BINDING_COUNT> CompositeBindings{
        {{0, rhi::RasterBindingKind::Texture2D, rhi::RasterVisibility::Fragment, 0},
         {1, rhi::RasterBindingKind::Sampler, rhi::RasterVisibility::Fragment, 0}}};
    StaticArray<math::Vector3, VERTEX_COUNT> Positions{{{-.1F, -.1F, .5F}, {.1F, -.1F, .5F}, {0, .1F, .5F}}};
    StaticArray<uint32, INDEX_COUNT> Indices{{0, 1, 2}};
    StaticArray<renderer::RenderGraphMesh, 1> Meshes{};
    StaticArray<renderer::RenderGraphItem, 1> Items{};
    StaticArray<renderer::ViewDescription, 1> Cameras{};
    explicit ActivationFixture(renderer::RenderGraphAllocation allocation = renderer::RenderGraphAllocation::ExactPool)
    {
        rhi::Shutdown();
        rhi::reference::Reset();
        rhi::reference::ProfileAvailable = true;
        rhi::backend::ImmediateError = rhi::StartupError::None;
        rhi::backend::NextFrame = rhi::FrameStatus::Ready;
        rhi::backend::ActiveKind = rhi::Backend::WebGPU;
        rhi::backend::IsSelectionSupported = true;
        REQUIRE(rhi::CreateDevice({}, {}, {}, Device, Surface) == rhi::DeviceStatus::Pending);
        rhi::internal::Complete(rhi::backend::PendingToken, rhi::StartupError::None, {4096, 16384});
        for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
        {
            Interface[i] = HOST_INTERFACE;
        }
        Meshes[0].Geometry.Positions = Positions.GetData();
        Meshes[0].Geometry.VertexCount = Positions.GetSize();
        Meshes[0].Geometry.Indices = Indices.GetData();
        Meshes[0].Geometry.IndexCount = Indices.GetSize();
        Items[0].SourceId = 42;
        Items[0].Material.Color = {1, 1, 1, 1};
        rhi::RasterShaderDescription compositeVertex;
        compositeVertex.Artifact.Stage = rhi::ShaderStage::Vertex;
        compositeVertex.Artifact.Wgsl = "composite vertex fixture";
        compositeVertex.Artifact.WgslEntry = "VertexMain";
        compositeVertex.Inputs = {CompositeInputs.GetData(), CompositeInputs.GetSize()};
        rhi::RasterShaderDescription compositeFragment;
        compositeFragment.Artifact.Stage = rhi::ShaderStage::Fragment;
        compositeFragment.Artifact.Wgsl = "composite fragment fixture";
        compositeFragment.Artifact.WgslEntry = "FragmentMain";
        compositeFragment.Bindings = {CompositeBindings.GetData(), CompositeBindings.GetSize()};
        REQUIRE(Activation.Initialize(Device,
                                      {Interface.GetData(), Interface.GetSize()},
                                      compositeVertex,
                                      compositeFragment,
                                      allocation) == rhi::RasterStatus::Ready);
    }
    ~ActivationFixture()
    {
        Activation.Reset();
        rhi::Shutdown();
    }
    rhi::RasterStatus Update(renderer::RenderGraphReport& outReport, uint64 revision = 1)
    {
        return Activation.Update({Meshes.GetData(), Meshes.GetSize()},
                                 {Items.GetData(), Items.GetSize()},
                                 {Cameras.GetData(), Cameras.GetSize()},
                                 revision,
                                 renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                 outReport);
    }
    /// Activate a first generation, draw revision 1 and complete it.
    void ActivateFirst()
    {
        REQUIRE(Activation.Stage(MakePackage({})) == rhi::RasterStatus::Ready);
        REQUIRE(Activation.Poll() == rhi::RasterStatus::Ready);
        REQUIRE(Activation.GetReport().ActiveGeneration == 1);
        renderer::RenderGraphReport report;
        REQUIRE(Update(report) == rhi::RasterStatus::Ready);
        Render();
        rhi::reference::Completed = rhi::reference::Submitted;
        REQUIRE(Activation.GetActiveOrNull()->GetOutputSceneRevision() == 1);
    }
    void Render()
    {
        renderer::RenderGraph* graphOrNull = Activation.GetActiveOrNull();
        REQUIRE(graphOrNull != nullptr);
        rhi::SubmissionToken completion;
        REQUIRE(graphOrNull->Render(Surface, WIDTH, HEIGHT, completion) == rhi::RasterStatus::Ready);
    }
    /// Stage a generation, prepare it with the next extraction and activate it at a frame boundary.
    void Reload(core::UniquePtr<renderer::RenderGraphPackage> package, uint64 revision)
    {
        const uint64 serial = Activation.GetReport().CandidateGeneration + 1;
        REQUIRE(Activation.Stage(Move(package)) == rhi::RasterStatus::Ready);
        static_cast<void>(Activation.Poll());
        renderer::RenderGraphReport report;
        REQUIRE(Update(report, revision) == rhi::RasterStatus::Ready);
        static_cast<void>(Activation.Poll());
        REQUIRE(Activation.GetReport().ActiveGeneration == serial);
    }
    static void CompletePending(rhi::RasterStatus status)
    {
        for (usize i = 0; i < rhi::reference::PendingCount; ++i)
        {
            rhi::internal::RasterComplete(rhi::reference::PendingRequests[i], status);
        }
        rhi::reference::Next = rhi::RasterStatus::Ready;
    }
};
} // namespace

TEST_CASE("RG3 runtime packages decode plan records and copy caller bytes", "[render-graph][activation]")
{
    Array<uint8> bytes = MakePackageBytes({});
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    // An unloadable module may release or overwrite its buffer immediately.
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        bytes[i] = 0;
    }
    const renderer::RenderGraphPlan plan = package.GetPlan();
    REQUIRE(plan.Resources.GetSize() == 2);
    CHECK(plan.Resources[0].Width == WIDTH);
    CHECK(plan.Resources[1].Kind == format::Aspect::Depth);
    CHECK(plan.Passes[0].Program == format::Technique::ColorAndDepth);
    CHECK(plan.Cameras[0].Target == 0);
    const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
    CHECK(programs.ColorVertex.Artifact.Wgsl == VERTEX_TEXT);
    CHECK(programs.ColorVertex.Artifact.WgslEntry == "VertexMain");
    CHECK(programs.ColorVertex.Inputs.GetSize() == format::STATIC_INPUT_COUNT);
    CHECK(programs.ColorFragment.Inputs.IsEmpty() == true);
    CHECK(programs.DepthFragment.Artifact.Wgsl == FRAGMENT_TEXT);
    CHECK(package.GetInterfaceIdentity()[0] == HOST_INTERFACE);
    CHECK(package.GetGenerationIdentity()[31] == 1);
    CHECK(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::InvalidState);
}

TEST_CASE("RG3 malformed runtime packages reject without a partial generation", "[render-graph][activation]")
{
    const Array<uint8> valid = MakePackageBytes({});
    PackageOptions options;
    // No release reaches the largest version; one past the newest becomes valid
    // whenever a layout is added.
    options.Version = std::numeric_limits<uint32>::max();
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::UnsupportedVersion);
    Array<uint8> truncated = Array<uint8>::FromRange(valid.AsView());
    truncated.RemoveLast();
    CHECK(DecodeBytes(truncated) == renderer::RenderGraphPackageStatus::Malformed);
    Array<uint8> trailing = Array<uint8>::FromRange(valid.AsView());
    for (usize i = 0; i < sizeof(uint32); ++i)
    {
        trailing.Add(0);
    }
    CHECK(DecodeBytes(trailing) == renderer::RenderGraphPackageStatus::Malformed);
    Array<uint8> badMagic = Array<uint8>::FromRange(valid.AsView());
    badMagic[0] = 0;
    CHECK(DecodeBytes(badMagic) == renderer::RenderGraphPackageStatus::UnsupportedVersion);
    Array<uint8> manyResources = Array<uint8>::FromRange(valid.AsView());
    manyResources[8] = static_cast<uint8>(format::MAX_RESOURCES + 1);
    CHECK(DecodeBytes(manyResources) == renderer::RenderGraphPackageStatus::CapacityExceeded);
    // Resource 0's aspect field lies after the header and two record words.
    Array<uint8> badAspect = Array<uint8>::FromRange(valid.AsView());
    badAspect[format::HEADER_BYTES + 2 * sizeof(uint32)] = 7;
    CHECK(DecodeBytes(badAspect) == renderer::RenderGraphPackageStatus::Malformed);
    // The fragment entry "FragmentMain" is 12 bytes; corrupt the vertex entry's zero padding instead.
    const usize firstStage = format::HEADER_BYTES + 2 * format::RESOURCE_RECORD_BYTES + format::CAMERA_RECORD_BYTES +
                             format::PASS_RECORD_BYTES;
    const usize vertexEntryPadding = firstStage + format::STAGE_FIELD_COUNT * sizeof(uint32) +
                                     format::STATIC_INPUT_COUNT * format::INPUT_RECORD_BYTES + 10;
    Array<uint8> badPadding = Array<uint8>::FromRange(valid.AsView());
    badPadding[vertexEntryPadding] = 1;
    CHECK(DecodeBytes(badPadding) == renderer::RenderGraphPackageStatus::Malformed);
    Array<uint8> badInput = Array<uint8>::FromRange(valid.AsView());
    badInput[firstStage + format::STAGE_FIELD_COUNT * sizeof(uint32) + sizeof(uint32)] = 0;
    CHECK(DecodeBytes(badInput) == renderer::RenderGraphPackageStatus::Malformed);
    // A color-only package omits both DepthOnly roles consistently.
    PackageOptions colorOnly;
    colorOnly.HasDepthStages = false;
    CHECK(DecodeBytes(MakePackageBytes(colorOnly)) == renderer::RenderGraphPackageStatus::Ready);
    Array<uint8> duplicate = Array<uint8>::FromRange(valid.AsView());
    // Relabel the DepthVertex stage as a second ColorVertex record.
    const usize stageBytes = format::STAGE_FIELD_COUNT * sizeof(uint32) +
                             format::STATIC_INPUT_COUNT * format::INPUT_RECORD_BYTES + 12 + 20 +
                             format::STAGE_FIELD_COUNT * sizeof(uint32) + 12 + 24;
    duplicate[firstStage + stageBytes] = 0;
    CHECK(DecodeBytes(duplicate) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("Runtime graph recipe keys are bounded, unique and owned by the decoded package",
          "[renderer][render-graph][activation]")
{
    PackageOptions options;
    options.RecipeCount = 1;
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Ready);
    const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
    REQUIRE(programs.RecipeKeys.GetSize() == 1);
    CHECK(programs.RecipeKeys[0].Technique == format::Technique::ColorAndDepth);
    CHECK(programs.RecipeKeys[0].Target == format::ShaderTarget::Wgsl);
    for (const uint8 byte : programs.RecipeKeys[0].Key)
    {
        CHECK(byte == 0xCD);
    }

    renderer::RenderGraphPackage rejected;
    options.RecipeCount = 2;
    CHECK(rejected.Decode(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.RecipeCount = 1;
    options.RecipeTarget = static_cast<format::ShaderTarget>(format::SHADER_TARGET_COUNT);
    CHECK(rejected.Decode(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.RecipeCount = 0;
    options.Version = format::FORWARD_SURFACE_CHART_PACKAGE_VERSION;
    REQUIRE(rejected.Decode(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(rejected.GetPrograms({}, {}).RecipeKeys.GetSize() == 0);
}

TEST_CASE("RG3 runtime packages decode SPIR-V words little-endian beside every text target",
          "[render-graph][activation]")
{
    const Array<uint8> spirv = MakeSpirvBytes();
    const Array<uint8> package = MakeMultiTargetPackageBytes(AsText(spirv), true);
    // Decode from an odd address: words are read field by field, never by host-aligned loads.
    Array<uint8> shifted;
    shifted.Add(0);
    for (const uint8 value : package)
    {
        shifted.Add(value);
    }
    renderer::RenderGraphPackage decoded;
    REQUIRE(decoded.Decode({shifted.GetData() + 1, package.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    for (usize i = 0; i < shifted.GetSize(); ++i)
    {
        shifted[i] = 0;
    }
    const renderer::RenderGraphPrograms programs = decoded.GetPrograms({}, {});
    for (const rhi::RasterShaderDescription* description : {&programs.ColorVertex, &programs.ColorFragment})
    {
        const rhi::ShaderDescription& artifact = description->Artifact;
        REQUIRE(artifact.Spirv.GetSize() == SPIRV_WORD_COUNT);
        for (usize word = 0; word < SPIRV_WORD_COUNT; ++word)
        {
            CHECK(artifact.Spirv[word] == SPIRV_WORDS[word]);
        }
        CHECK(artifact.Msl == METAL_TEXT);
        CHECK(artifact.GlslEs == GLSL_TEXT);
        CHECK(artifact.GlslEsEntry == "main");
    }
    CHECK(programs.ColorVertex.Artifact.SpirvEntry == "VertexMain");
    CHECK(programs.ColorFragment.Artifact.SpirvEntry == "FragmentMain");
    CHECK(programs.ColorVertex.Artifact.MslEntry == "vertexMain");
    CHECK(programs.ColorVertex.Artifact.Wgsl == VERTEX_TEXT);
    CHECK(programs.ColorFragment.Artifact.Wgsl == FRAGMENT_TEXT);
    CHECK(programs.ColorVertex.Artifact.Stage == rhi::ShaderStage::Vertex);
    CHECK(programs.ColorFragment.Artifact.Stage == rhi::ShaderStage::Fragment);
    // A color-only generation leaves both DepthOnly roles empty, like its compiled header.
    CHECK(programs.DepthVertex.Artifact.Spirv.IsEmpty() == true);
    CHECK(programs.DepthVertex.Inputs.IsEmpty() == true);
    CHECK(programs.DepthFragment.Artifact.Stage == rhi::ShaderStage::Vertex);
}

TEST_CASE("Offline Metal libraries replace every Metal stage or none", "[render-graph][activation]")
{
    const Array<uint8> spirv = MakeSpirvBytes();
    const Array<uint8> bytes = MakeMultiTargetPackageBytes(AsText(spirv), true);
    renderer::RenderGraphPackage package;
    const Sha256Digest source = ComputeSha256({reinterpret_cast<const uint8*>(METAL_TEXT.data()), METAL_TEXT.size()});
    constexpr StaticArray<uint8, 2> VERTEX_LIBRARY{{1, 2}};
    constexpr StaticArray<uint8, 2> FRAGMENT_LIBRARY{{3, 4}};
    StaticArray<renderer::RenderGraphMetalLibrary, 2> libraries{{
        {source, "fragmentMain", {FRAGMENT_LIBRARY.GetData(), FRAGMENT_LIBRARY.GetSize()}},
        {source, "vertexMain", {VERTEX_LIBRARY.GetData(), VERTEX_LIBRARY.GetSize()}},
    }};
    CHECK(package.UseMetalLibraries({libraries.GetData(), libraries.GetSize()}) == false);
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);

    // Each rejected table leaves every stage compiling its source.
    CHECK(package.UseMetalLibraries({}) == false);
    CHECK(package.UseMetalLibraries({libraries.GetData(), 1}) == false);
    libraries[1].SourceSha256 = {};
    CHECK(package.UseMetalLibraries({libraries.GetData(), libraries.GetSize()}) == false);
    libraries[1].SourceSha256 = source;
    libraries[1].EntryName = "otherMain";
    CHECK(package.UseMetalLibraries({libraries.GetData(), libraries.GetSize()}) == false);
    libraries[1].EntryName = "vertexMain";
    libraries[1].Bytes = {};
    CHECK(package.UseMetalLibraries({libraries.GetData(), libraries.GetSize()}) == false);
    const renderer::RenderGraphPrograms compiled = package.GetPrograms({}, {});
    CHECK(compiled.ColorVertex.Artifact.MetalLibrary.IsEmpty() == true);
    CHECK(compiled.ColorFragment.Artifact.MetalLibrary.IsEmpty() == true);

    libraries[1].Bytes = {VERTEX_LIBRARY.GetData(), VERTEX_LIBRARY.GetSize()};
    REQUIRE(package.UseMetalLibraries({libraries.GetData(), libraries.GetSize()}) == true);
    const renderer::RenderGraphPrograms loaded = package.GetPrograms({}, {});
    CHECK(loaded.ColorVertex.Artifact.MetalLibrary.GetDataOrNull() == VERTEX_LIBRARY.GetData());
    CHECK(loaded.ColorFragment.Artifact.MetalLibrary.GetDataOrNull() == FRAGMENT_LIBRARY.GetData());
    CHECK(loaded.ColorVertex.Artifact.MslEntry == "vertexMain");
}

TEST_CASE("A device package names exactly the SPIR-V modules its generation carries", "[render-graph][activation]")
{
    const Array<uint8> spirv = MakeSpirvBytes();
    const Array<uint8> bytes = MakeMultiTargetPackageBytes(AsText(spirv), true);
    const Sha256Digest digest = ComputeSha256({spirv.GetData(), spirv.GetSize()});
    renderer::RenderGraphPackage package;
    StaticArray<renderer::RenderGraphSpirvModule, 3> modules{{
        {digest, "FragmentMain"},
        {digest, "VertexMain"},
        {digest, "OtherMain"},
    }};
    CHECK(package.HasOnlySpirvModules({modules.GetData(), 2}) == false);
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(package.HasOnlySpirvModules({modules.GetData(), 2}) == true);
    CHECK(package.HasOnlySpirvModules({}) == false);
    // A stage nobody admitted, a module of another build and one the generation does not carry all differ.
    CHECK(package.HasOnlySpirvModules({modules.GetData(), 1}) == false);
    CHECK(package.HasOnlySpirvModules({modules.GetData(), modules.GetSize()}) == false);
    modules[1].Sha256 = {};
    CHECK(package.HasOnlySpirvModules({modules.GetData(), 2}) == false);
}

TEST_CASE("RG3 runtime packages carry DXIL containers as bytes for Direct3D 12", "[render-graph][activation]")
{
    const Array<uint8> package = MakeDxilPackageBytes(static_cast<uint32>(format::ShaderTarget::Dxil));
    Array<uint8> copy;
    for (const uint8 value : package)
    {
        copy.Add(value);
    }
    renderer::RenderGraphPackage decoded;
    REQUIRE(decoded.Decode({copy.GetData(), copy.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    // The package owns its bytes: the caller's buffer may change after decoding.
    for (usize i = 0; i < copy.GetSize(); ++i)
    {
        copy[i] = 0;
    }
    const renderer::RenderGraphPrograms programs = decoded.GetPrograms({}, {});
    for (const rhi::RasterShaderDescription* description : {&programs.ColorVertex, &programs.ColorFragment})
    {
        const rhi::ShaderDescription& artifact = description->Artifact;
        REQUIRE(artifact.Dxil.GetSize() == DXIL_BYTES.size());
        CHECK(std::memcmp(artifact.Dxil.GetDataOrNull(), DXIL_BYTES.data(), DXIL_BYTES.size()) == 0);
    }
    CHECK(programs.ColorVertex.Artifact.DxilEntry == "VertexMain");
    CHECK(programs.ColorFragment.Artifact.DxilEntry == "FragmentMain");
    CHECK(programs.ColorVertex.Artifact.Wgsl == VERTEX_TEXT);
    // A target past DXIL is not a known representation.
    CHECK(DecodeBytes(MakeDxilPackageBytes(static_cast<uint32>(format::ShaderTarget::Dxil) + 1)) ==
          renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("RG3 SPIR-V artifacts reject partial words and unpaired stages", "[render-graph][activation]")
{
    const Array<uint8> spirv = MakeSpirvBytes();
    CHECK(DecodeBytes(MakeMultiTargetPackageBytes(PARTIAL_WORD, true)) ==
          renderer::RenderGraphPackageStatus::Malformed);
    // Vulkan would find a vertex stage without its fragment stage.
    CHECK(DecodeBytes(MakeMultiTargetPackageBytes(AsText(spirv), false)) ==
          renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("Ray path capture generations decode only through their diagnostic entry point",
          "[render-graph][activation][ray-path]")
{
    const Array<uint8> runtime = MakePackageBytes({});
    Array<uint8> capture = Array<uint8>::FromRange(runtime.AsView());
    // Same layout as a runtime package; only the leading little-endian magic word differs.
    constexpr usize MAGIC_BYTES = 4;
    constexpr uint32 BITS_PER_BYTE = 8;
    for (usize i = 0; i < MAGIC_BYTES; ++i)
    {
        capture[i] = static_cast<uint8>(format::RAY_PATH_CAPTURE_PACKAGE_MAGIC >> (i * BITS_PER_BYTE));
    }
    CHECK(DecodeBytes(capture) == renderer::RenderGraphPackageStatus::UnsupportedVersion);
    renderer::RenderGraphPackage refused;
    CHECK(refused.DecodeRayPathCapture({runtime.GetData(), runtime.GetSize()}) ==
          renderer::RenderGraphPackageStatus::UnsupportedVersion);
    CHECK(refused.IsLoaded() == false);
    renderer::RenderGraphPackage plain;
    REQUIRE(plain.Decode({runtime.GetData(), runtime.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(plain.IsRayPathCapture() == false);
    CHECK(plain.GetPrograms({}, {}).HasRayPathCapture == false);
    renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
    core::UniquePtr<renderer::RenderGraphPackage> diagnostic{allocationOrNull};
    REQUIRE(diagnostic.Get() != nullptr);
    REQUIRE(diagnostic->DecodeRayPathCapture({capture.GetData(), capture.GetSize()}) ==
            renderer::RenderGraphPackageStatus::Ready);
    CHECK(diagnostic->IsRayPathCapture() == true);
    CHECK(diagnostic->GetPrograms({}, {}).HasRayPathCapture == true);
    CHECK(diagnostic->GetPlan().Resources.GetSize() == plain.GetPlan().Resources.GetSize());
    // Activation never stages the diagnostic variant as a drawing generation.
    ActivationFixture fixture;
    CHECK(fixture.Activation.Stage(Move(diagnostic)) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.GetReport().CandidateGeneration == 0);
    CHECK(fixture.Activation.GetActiveOrNull() == nullptr);
}

TEST_CASE("RG3 first generation activates once its pipelines are ready", "[render-graph][activation]")
{
    ActivationFixture fixture;
    CHECK(fixture.Activation.GetActiveOrNull() == nullptr);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    REQUIRE(fixture.Activation.Stage(MakePackage({})) == rhi::RasterStatus::Pending);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Preparing);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Pending);
    CHECK(fixture.Activation.GetActiveOrNull() == nullptr);
    renderer::RenderGraphReport report;
    CHECK(fixture.Update(report) == rhi::RasterStatus::NotReady);
    ActivationFixture::CompletePending(rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::None);
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    CHECK(rhi::reference::Draws == 1);
}

TEST_CASE("RG3 pending replacement keeps drawing the active generation", "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* firstOrNull = fixture.Activation.GetActiveOrNull();
    const usize shaderCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    rhi::reference::Next = rhi::RasterStatus::Pending;
    PackageOptions second;
    second.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(second)) == rhi::RasterStatus::Pending);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] > shaderCreates);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Preparing);
    CHECK(fixture.Activation.GetActiveOrNull() == firstOrNull);
    // Drawing never creates the candidate's pending pipelines.
    const usize pipelineCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)];
    fixture.Render();
    CHECK(rhi::reference::Draws == 2);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Pipeline)] == pipelineCreates);
    ActivationFixture::CompletePending(rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    // Pipelines are ready, but the candidate has not prepared the current extraction.
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::NeedsUpdate);
    CHECK(fixture.Activation.GetActiveOrNull() == firstOrNull);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 2);
    renderer::RenderGraph* secondOrNull = fixture.Activation.GetActiveOrNull();
    REQUIRE(secondOrNull != nullptr);
    // The new generation never relabels the previous generation's pixels.
    CHECK(secondOrNull->GetOutputSceneRevision() == 0);
    CHECK(secondOrNull->GetDrawableSceneRevision() == 1);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(secondOrNull->GetOutputSceneRevision() == 1);
}

TEST_CASE("RG3 failed reload preserves the active generation and its pixels", "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* firstOrNull = fixture.Activation.GetActiveOrNull();
    rhi::reference::Next = rhi::RasterStatus::Pending;
    PackageOptions second;
    second.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(second)) == rhi::RasterStatus::Pending);
    ActivationFixture::CompletePending(rhi::RasterStatus::Failed);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    const renderer::RenderGraphActivationReport failed = fixture.Activation.GetReport();
    CHECK(failed.Candidate == renderer::RenderGraphCandidateState::Failed);
    CHECK(failed.LastFailure == rhi::RasterStatus::Failed);
    CHECK(failed.ActiveGeneration == 1);
    CHECK(fixture.Activation.GetActiveOrNull() == firstOrNull);
    CHECK(firstOrNull->GetOutputSceneRevision() == 1);
    fixture.Render();
    CHECK(rhi::reference::Draws == 2);
    // A plan rejected before GPU setup fails immediately with the same guarantee.
    PackageOptions malformed;
    malformed.Generation = 3;
    malformed.Backing = 31;
    CHECK(fixture.Activation.Stage(MakePackage(malformed)) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed);
    CHECK(fixture.Activation.GetReport().CandidateGeneration == 3);
    CHECK(fixture.Activation.GetActiveOrNull() == firstOrNull);
}

TEST_CASE("RG3 CPU interface mismatch requires a restart and stages nothing", "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    const usize shaderCreates = rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)];
    PackageOptions changed;
    changed.Interface = OTHER_INTERFACE;
    CHECK(fixture.Activation.Stage(MakePackage(changed)) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    CHECK(rhi::reference::Creates[static_cast<usize>(rhi::internal::RasterKind::Shader)] == shaderCreates);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    fixture.Render();
}

TEST_CASE("RG3 packages carry a vertex interface identity from the named uniform version", "[render-graph][activation]")
{
    PackageOptions older;
    older.Interface = OTHER_INTERFACE;
    renderer::RenderGraphPackage legacy;
    const Array<uint8> legacyBytes = MakePackageBytes(older);
    REQUIRE(legacy.Decode({legacyBytes.GetData(), legacyBytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    // Earlier packages name no separate vertex interface.
    CHECK(legacy.GetVertexInterfaceIdentity()[0] == OTHER_INTERFACE);
    PackageOptions named;
    named.Version = format::NAMED_UNIFORM_PACKAGE_VERSION;
    named.Interface = OTHER_INTERFACE;
    named.HasUniforms = true;
    renderer::RenderGraphPackage package;
    const Array<uint8> bytes = MakePackageBytes(named);
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(package.GetInterfaceIdentity()[0] == OTHER_INTERFACE);
    CHECK(package.GetVertexInterfaceIdentity()[0] == HOST_INTERFACE);
    CHECK(package.GetVertexInterfaceIdentity()[format::IDENTITY_BYTES - 1] == HOST_INTERFACE);
    CHECK(package.GetGenerationIdentity()[0] == 1);
    Array<uint8> truncated = Array<uint8>::FromRange(bytes.AsView());
    truncated.RemoveLast();
    CHECK(DecodeBytes(truncated) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("RG3 a host that fills uniforms by name admits generations with other uniform schemas",
          "[render-graph][activation]")
{
    ActivationFixture fixture;
    StaticArray<uint8, format::IDENTITY_BYTES> wrongWidth{};
    renderer::RenderGraphActivation uninitialized;
    CHECK(uninitialized.AdmitNamedUniforms({fixture.Interface.GetData(), fixture.Interface.GetSize()}) ==
          rhi::RasterStatus::InvalidState);
    CHECK(fixture.Activation.AdmitNamedUniforms({wrongWidth.GetData(), wrongWidth.GetSize() - 1}) ==
          rhi::RasterStatus::InvalidDescription);
    fixture.ActivateFirst();
    PackageOptions uniforms;
    uniforms.Version = format::NAMED_UNIFORM_PACKAGE_VERSION;
    uniforms.Generation = 2;
    uniforms.Interface = OTHER_INTERFACE;
    uniforms.HasUniforms = true;
    SECTION("without the opt-in the different interface requires a restart")
    {
        CHECK(fixture.Activation.Stage(MakePackage(uniforms)) == rhi::RasterStatus::Unsupported);
        CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    }
    SECTION("the opt-in admits a matching vertex interface")
    {
        REQUIRE(fixture.Activation.AdmitNamedUniforms({fixture.Interface.GetData(), fixture.Interface.GetSize()}) ==
                rhi::RasterStatus::Ready);
        const rhi::RasterStatus staged = fixture.Activation.Stage(MakePackage(uniforms));
        CHECK((staged == rhi::RasterStatus::Ready || staged == rhi::RasterStatus::Pending));
        CHECK(fixture.Activation.GetReport().Candidate != renderer::RenderGraphCandidateState::RestartRequired);
    }
    SECTION("the opt-in still rejects another vertex interface")
    {
        REQUIRE(fixture.Activation.AdmitNamedUniforms({fixture.Interface.GetData(), fixture.Interface.GetSize()}) ==
                rhi::RasterStatus::Ready);
        uniforms.VertexInterface = OTHER_INTERFACE;
        CHECK(fixture.Activation.Stage(MakePackage(uniforms)) == rhi::RasterStatus::Unsupported);
        CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    }
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
}

TEST_CASE("RG3 a by-name host prepares a candidate with per-draw values while the drawing generation has none",
          "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    REQUIRE(fixture.Activation.AdmitNamedUniforms({fixture.Interface.GetData(), fixture.Interface.GetSize()}) ==
            rhi::RasterStatus::Ready);
    PackageOptions uniforms;
    uniforms.Version = format::NAMED_UNIFORM_PACKAGE_VERSION;
    uniforms.Generation = 2;
    uniforms.Interface = OTHER_INTERFACE;
    uniforms.HasUniforms = true;
    REQUIRE(fixture.Activation.Stage(MakePackage(uniforms)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    StaticArray<float32, MATERIAL_VALUE_COUNT> values{{1, .5F, .25F, 2}};
    StaticArray<renderer::RenderGraphItem, 1> candidateItems{{fixture.Items[0]}};
    candidateItems[0].Uniforms = {values.GetData(), values.GetSize()};
    renderer::RenderGraphReport report;
    const auto update = [&](BorrowedView<const renderer::RenderGraphItem> candidate, uint64 revision) {
        const renderer::RenderGraphGenerationItems items =
        {
            .Active = {fixture.Items.GetData(), fixture.Items.GetSize()},
            .Candidate = candidate,
        };
        return fixture.Activation.Update({fixture.Meshes.GetData(), fixture.Meshes.GetSize()},
                                         items,
                                         {fixture.Cameras.GetData(), fixture.Cameras.GetSize()},
                                         revision,
                                         renderer::RenderGraphCoveragePolicy::RejectIncomplete,
                                         report);
    };
    // Tables that describe different instances are rejected before either generation sees them.
    StaticArray<renderer::RenderGraphItem, 1> otherInstance{{candidateItems[0]}};
    otherInstance[0].SourceId = fixture.Items[0].SourceId + 1;
    CHECK(update({otherInstance.GetData(), otherInstance.GetSize()}, 2) == rhi::RasterStatus::InvalidDescription);
    CHECK(update({}, 2) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::NeedsUpdate);
    // Each generation receives the table packed for its own uniform schemas.
    REQUIRE(update({candidateItems.GetData(), candidateItems.GetSize()}, 2) == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Preparing);
    rhi::reference::Completed = rhi::reference::Submitted;
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 2);
    fixture.Render();
    // Once it draws, the generation with per-draw values takes its own table as the drawing one.
    fixture.Items[0].Uniforms = {values.GetData(), values.GetSize()};
    CHECK(fixture.Update(report, 3) == rhi::RasterStatus::Ready);
}

TEST_CASE("RG3 activation waits for confirmed submission and retires the old generation", "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph& first = *fixture.Activation.GetActiveOrNull();
    PackageOptions second;
    second.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(second)) == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    REQUIRE(rhi::BeginFrame(fixture.Device, fixture.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(first.Encode(fixture.Surface) == rhi::RasterStatus::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(fixture.Device, completion) == rhi::RasterStatus::Ready);
    // The active generation's encoding still needs its actual submission token.
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::InvalidState);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    REQUIRE(first.ConfirmSubmission(completion) == rhi::RasterStatus::Pending);
    const usize textureDestroys = rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Texture)];
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 2);
    // The replaced allocation retires through RHI completion, not at activation.
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Texture)] == textureDestroys);
    rhi::reference::Completed = rhi::reference::Submitted;
    fixture.Render();
    CHECK(rhi::reference::Destroys[static_cast<usize>(rhi::internal::RasterKind::Texture)] > textureDestroys);
}

TEST_CASE("Rejected extractions name their scene-level cause for the drawing graph and the candidate",
          "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* activeOrNull = fixture.Activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    CHECK(activeOrNull->GetLastRejection() == renderer::RenderGraphSceneRejection::None);
    rhi::reference::Next = rhi::RasterStatus::Pending;
    PackageOptions second;
    second.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(second)) == rhi::RasterStatus::Pending);
    ActivationFixture::CompletePending(rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    fixture.Cameras[0].Depth = renderer::DepthConvention::ReverseZ;
    fixture.Cameras[0].InfiniteFar = true;
    CHECK(fixture.Update(report, 3) == rhi::RasterStatus::Unsupported);
    CHECK(activeOrNull->GetLastRejection() == renderer::RenderGraphSceneRejection::CameraDepth);
    CHECK(fixture.Activation.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::CameraDepth);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    // An accepted extraction clears the cause, and a newly staged candidate starts without one.
    fixture.Cameras[0].Depth = renderer::DepthConvention::Conventional;
    fixture.Cameras[0].InfiniteFar = false;
    REQUIRE(fixture.Update(report, 4) == rhi::RasterStatus::Ready);
    CHECK(activeOrNull->GetLastRejection() == renderer::RenderGraphSceneRejection::None);
    CHECK(fixture.Activation.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::None);
    fixture.Cameras[0].InfiniteFar = true;
    fixture.Cameras[0].Depth = renderer::DepthConvention::ReverseZ;
    CHECK(fixture.Update(report, 5) == rhi::RasterStatus::Unsupported);
    PackageOptions third;
    third.Generation = 3;
    REQUIRE(fixture.Activation.Stage(MakePackage(third)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().CandidateRejection == renderer::RenderGraphSceneRejection::None);
}

TEST_CASE("Live pass inputs are admitted only where the plan has the control they replace",
          "[render-graph][activation][pass-inputs]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* activeOrNull = fixture.Activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    // This raster plan neither tone maps nor accumulates.
    CHECK(activeOrNull->SetPassInputs(0, {}) == rhi::RasterStatus::Ready);
    CHECK(activeOrNull->SetPassInputs(0, { .ToneMappingExposure = 2 }) == rhi::RasterStatus::Unsupported);
    CHECK(activeOrNull->SetPassInputs(0, { .AccumulationSamples = 1 }) == rhi::RasterStatus::Unsupported);
    CHECK(activeOrNull->SetPassInputs(static_cast<uint32>(format::MAX_PASSES), {}) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(activeOrNull->SetPassInputs(0, { .ToneMappingExposure = 2 * format::MAX_TONE_MAPPING_EXPOSURE }) ==
          rhi::RasterStatus::InvalidDescription);
    CHECK(activeOrNull->SetPassInputs(0, { .ToneMappingExposure = -1 }) == rhi::RasterStatus::InvalidDescription);
    CHECK(activeOrNull->SetPassInputs(0, { .AccumulationSamples = format::MAX_ACCUMULATION_SAMPLES + 1 }) ==
          rhi::RasterStatus::InvalidDescription);
    renderer::RenderGraph uninitialized;
    CHECK(uninitialized.SetPassInputs(0, {}) == rhi::RasterStatus::InvalidState);
    fixture.Render();
}

TEST_CASE("Rejected generations name the stage that failed, and a newly staged candidate starts without one",
          "[render-graph][activation]")
{
    using Stage = renderer::RenderGraphFailureStage;
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* activeOrNull = fixture.Activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    CHECK(activeOrNull->GetLastFailureStage() == Stage::None);
    // The drawing graph names the step of its own rejected Update and clears it once an Update is accepted.
    renderer::RenderGraphReport report;
    fixture.Cameras[0].RasterExposureStops = 2 * renderer::ViewDescription::MAXIMUM_RASTER_EXPOSURE_STOPS;
    CHECK(fixture.Update(report, 2) == rhi::RasterStatus::InvalidDescription);
    CHECK(activeOrNull->GetLastFailureStage() == Stage::CameraValues);
    fixture.Cameras[0].RasterExposureStops = 0;
    REQUIRE(fixture.Update(report, 3) == rhi::RasterStatus::Ready);
    CHECK(activeOrNull->GetLastFailureStage() == Stage::None);

    // A candidate needing per-draw values that the drawing graph does not fails at its item values, while the
    // drawing graph accepts the same extraction and keeps drawing.
    PackageOptions bound;
    bound.HasUniforms = true;
    bound.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(bound)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Update(report, 4) == rhi::RasterStatus::Ready);
    const renderer::RenderGraphActivationReport itemValues = fixture.Activation.GetReport();
    CHECK(itemValues.Candidate == renderer::RenderGraphCandidateState::Failed);
    CHECK(itemValues.LastFailure == rhi::RasterStatus::InvalidDescription);
    CHECK(itemValues.CandidateFailureStage == Stage::ItemValues);
    CHECK(itemValues.CandidateRejection == renderer::RenderGraphSceneRejection::None);
    CHECK(itemValues.ActiveGeneration == 1);
    CHECK(activeOrNull->GetLastFailureStage() == Stage::None);

    // Asynchronous pipeline preparation that fails names its own stage; staging clears the previous one.
    rhi::reference::Next = rhi::RasterStatus::Pending;
    PackageOptions pending;
    pending.Generation = 3;
    REQUIRE(fixture.Activation.Stage(MakePackage(pending)) == rhi::RasterStatus::Pending);
    CHECK(fixture.Activation.GetReport().CandidateFailureStage == Stage::None);
    ActivationFixture::CompletePending(rhi::RasterStatus::Failed);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed);
    CHECK(fixture.Activation.GetReport().CandidateFailureStage == Stage::PipelinePreparation);

    // A plan rejected before GPU work fails at setup.
    PackageOptions malformed;
    malformed.Generation = 4;
    malformed.Backing = 31;
    CHECK(fixture.Activation.Stage(MakePackage(malformed)) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::Failed);
    CHECK(fixture.Activation.GetReport().CandidateFailureStage == Stage::Setup);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    fixture.Render();
}

TEST_CASE("A graph without clustered deferred programs draws a World with an Atmosphere and reports the omission",
          "[render-graph][activation][world-features]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    renderer::RenderGraph* activeOrNull = fixture.Activation.GetActiveOrNull();
    REQUIRE(activeOrNull != nullptr);
    // The fixture's raster graph has neither clustered deferred programs nor a ray kernel calling a feature function.
    CHECK(activeOrNull->GetWorldFeatureSupport(renderer::WorldFeature::AtmosphereSky) ==
          renderer::WorldFeatureSupport::NotRendered);
    CHECK(activeOrNull->GetWorldFeatureSupport(renderer::WorldFeature::AerialPerspective) ==
          renderer::WorldFeatureSupport::NotRendered);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report, 2) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == 0);
    // It draws the rest of the World rather than rejecting the extraction, and names both missing features.
    fixture.Cameras[0].Atmosphere.IsEnabled = true;
    fixture.Cameras[0].Atmosphere.ShouldLightScene = true;
    REQUIRE(fixture.Update(report, 3) == rhi::RasterStatus::Ready);
    const renderer::WorldFeatureMask both = renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky) |
                                            renderer::GetWorldFeatureBit(renderer::WorldFeature::AerialPerspective);
    CHECK(report.IsAccepted == true);
    CHECK(report.UnrenderedWorldFeatures == both);
    CHECK(activeOrNull->GetLastRejection() == renderer::RenderGraphSceneRejection::None);
    CHECK(activeOrNull->GetReport().UnrenderedWorldFeatures == both);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
    // An Atmosphere that does not light the scene draws no haze, so only its sky is missing.
    fixture.Cameras[0].Atmosphere.ShouldLightScene = false;
    REQUIRE(fixture.Update(report, 4) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky));
    fixture.Cameras[0].Atmosphere.Aurora.IsEnabled = true;
    REQUIRE(fixture.Update(report, 5) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == (renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky) |
                                             renderer::GetWorldFeatureBit(renderer::WorldFeature::Aurora)));
    fixture.Cameras[0].Atmosphere.Aurora.EmissionPerMetre = 0;
    REQUIRE(fixture.Update(report, 6) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky));
    fixture.Cameras[0].Atmosphere.Fog.HeightExtinctionPerMetre = 0.01F;
    fixture.Cameras[0].Atmosphere.Clouds.IsEnabled = true;
    REQUIRE(fixture.Update(report, 7) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == (renderer::GetWorldFeatureBit(renderer::WorldFeature::AtmosphereSky) |
                                             renderer::GetWorldFeatureBit(renderer::WorldFeature::CloudLayer) |
                                             renderer::GetWorldFeatureBit(renderer::WorldFeature::Fog)));
    fixture.Render();
    // Turning the Atmosphere off clears the report on the next accepted extraction.
    fixture.Cameras[0].Atmosphere.IsEnabled = false;
    REQUIRE(fixture.Update(report, 8) == rhi::RasterStatus::Ready);
    CHECK(report.UnrenderedWorldFeatures == 0);
}

TEST_CASE("RG3 a newer candidate supersedes an unactivated one", "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    rhi::reference::Next = rhi::RasterStatus::Pending;
    PackageOptions second;
    second.Generation = 2;
    REQUIRE(fixture.Activation.Stage(MakePackage(second)) == rhi::RasterStatus::Pending);
    ActivationFixture::CompletePending(rhi::RasterStatus::Ready);
    PackageOptions third;
    third.Generation = 3;
    REQUIRE(fixture.Activation.Stage(MakePackage(third)) == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().CandidateGeneration == 3);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 3);
}

TEST_CASE("RG3 runtime packages decode uniform tables and derive stage bindings", "[render-graph][activation]")
{
    PackageOptions options;
    options.HasUniforms = true;
    const Array<uint8> bytes = MakePackageBytes(options);
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    const renderer::RenderGraphPlan plan = package.GetPlan();
    CHECK(plan.Description.UniformValueCount == MATERIAL_VALUE_COUNT);
    REQUIRE(plan.UniformBindings.GetSize() == 1);
    CHECK(plan.UniformBindings[0].Program == format::Technique::ColorAndDepth);
    CHECK(plan.UniformBindings[0].Stages == format::Visibility::Fragment);
    REQUIRE(plan.UniformBlocks.GetSize() == 2);
    CHECK(plan.UniformBlocks[1].Target == format::ShaderTarget::Metal);
    REQUIRE(plan.UniformFields.GetSize() == 4);
    CHECK(plan.UniformFields[1].ByteOffset == 12);
    CHECK(plan.UniformFields[3].ByteOffset == 16);
    const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
    CHECK(programs.ColorVertex.Bindings.IsEmpty() == true);
    CHECK(programs.DepthFragment.Bindings.IsEmpty() == true);
    REQUIRE(programs.ColorFragment.Bindings.GetSize() == 1);
    const rhi::RasterBinding& binding = programs.ColorFragment.Bindings[0];
    CHECK(binding.Binding == 0);
    CHECK(binding.Kind == rhi::RasterBindingKind::UniformBuffer);
    CHECK(binding.Visibility == rhi::RasterVisibility::Fragment);
    // The stage admits the largest carried block, so one layout serves every target.
    CHECK(binding.MinSize == METAL_MATERIAL_BYTES);
}

TEST_CASE("RG3 runtime packages carry GLSL ES block names and reject malformed uniform records",
          "[render-graph][activation]")
{
    PackageOptions options;
    options.HasUniforms = true;
    options.HasDepthStages = false;
    const auto makeBytes = [&options](format::ShaderTarget blockTarget, std::string_view block) {
        PackageWriter writer;
        WritePlan(writer, options, 4);
        WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::GlslEs, GLSL_TEXT, "main");
        WriteStage(writer,
                   format::StageRole::ColorFragment,
                   format::ShaderTarget::GlslEs,
                   GLSL_TEXT,
                   "main",
                   blockTarget == format::ShaderTarget::GlslEs ? block : std::string_view{});
        WriteStage(writer, format::StageRole::ColorVertex, format::ShaderTarget::Wgsl, VERTEX_TEXT, "VertexMain");
        WriteStage(writer,
                   format::StageRole::ColorFragment,
                   format::ShaderTarget::Wgsl,
                   FRAGMENT_TEXT,
                   "FragmentMain",
                   blockTarget == format::ShaderTarget::Wgsl ? block : std::string_view{});
        writer.WriteSceneResources(options.Version);
        writer.WriteWord(static_cast<uint32>(options.PassName.size()));
        writer.WritePadded(options.PassName);
        return Move(writer.Bytes);
    };
    const Array<uint8> valid = makeBytes(format::ShaderTarget::GlslEs, BLOCK_NAME);
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({valid.GetData(), valid.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
    CHECK(programs.ColorFragment.UniformBlocks[0] == BLOCK_NAME);
    CHECK(programs.ColorVertex.UniformBlocks[0].empty() == true);
    // Block names belong to GLSL ES stages only, and must be identifiers.
    CHECK(DecodeBytes(makeBytes(format::ShaderTarget::Wgsl, BLOCK_NAME)) ==
          renderer::RenderGraphPackageStatus::Malformed);
    CHECK(DecodeBytes(makeBytes(format::ShaderTarget::GlslEs, "9block")) ==
          renderer::RenderGraphPackageStatus::Malformed);
    // The binding record follows the pass record; its third word is the stage visibility.
    const usize binding = format::HEADER_BYTES + 2 * format::RESOURCE_RECORD_BYTES + format::CAMERA_RECORD_BYTES +
                          format::PASS_RECORD_BYTES;
    Array<uint8> badVisibility = Array<uint8>::FromRange(valid.AsView());
    badVisibility[binding + 2 * sizeof(uint32)] = 4;
    CHECK(DecodeBytes(badVisibility) == renderer::RenderGraphPackageStatus::Malformed);
    Array<uint8> manyValues = Array<uint8>::FromRange(valid.AsView());
    manyValues[5 * sizeof(uint32)] = static_cast<uint8>(format::MAX_UNIFORM_VALUES + 1);
    CHECK(DecodeBytes(manyValues) == renderer::RenderGraphPackageStatus::CapacityExceeded);
}

TEST_CASE("RG3 bound generations activate and draw per-draw uniform values", "[render-graph][activation]")
{
    ActivationFixture fixture;
    PackageOptions options;
    options.HasUniforms = true;
    REQUIRE(fixture.Activation.Stage(MakePackage(options)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.GetReport().ActiveGeneration == 1);
    renderer::RenderGraphReport report;
    // A bound generation needs the complete logical value table for every drawn item.
    CHECK(fixture.Update(report) == rhi::RasterStatus::InvalidDescription);
    StaticArray<float32, MATERIAL_VALUE_COUNT> values{{1, .5F, .25F, 2}};
    fixture.Items[0].Uniforms = {values.GetData(), values.GetSize()};
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    CHECK(rhi::reference::Draws == 1);
}

TEST_CASE("RG3 a bound generation compiled against another uniform interface requires a restart",
          "[render-graph][activation]")
{
    ActivationFixture fixture;
    fixture.ActivateFirst();
    PackageOptions bound;
    bound.HasUniforms = true;
    bound.Interface = OTHER_INTERFACE;
    bound.Generation = 2;
    CHECK(fixture.Activation.Stage(MakePackage(bound)) == rhi::RasterStatus::Unsupported);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::RestartRequired);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 1);
}

TEST_CASE("RG4 the scratch generation rewrites extents and adds approved unexported backings", "[render-graph][pool]")
{
    const core::UniquePtr<renderer::RenderGraphPackage> package = MakeScratchPackage(1, {SCRATCH_COUNT, HEIGHT, WIDTH});
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.Resources.GetSize() == 2 + 2 * SCRATCH_COUNT);
    REQUIRE(plan.Passes.GetSize() == 1 + SCRATCH_COUNT);
    for (usize i = 0; i < plan.Resources.GetSize(); ++i)
    {
        CHECK(plan.Resources[i].Width == HEIGHT);
        CHECK(plan.Resources[i].Height == WIDTH);
        CHECK(plan.Resources[i].IsExported == (i == 0 ? 1U : 0U));
    }
    for (usize i = 0; i < plan.Passes.GetSize(); ++i)
    {
        CHECK(plan.Passes[i].AllowsRepeatedCoverage == 1);
    }
    CHECK(plan.Resources[3].Backing == 2);
}

TEST_CASE("RG4 generation reloads reuse the retired generation's transients after completion", "[render-graph][pool]")
{
    ActivationFixture fixture;
    constexpr usize RELOADS = 5;
    for (usize generation = 1; generation <= RELOADS; ++generation)
    {
        const usize creates = rhi::reference::Creates[TEXTURE];
        fixture.Reload(MakeScratchPackage(static_cast<uint8>(generation)), generation);
        // The first two generations overlap the active one; later ones reuse the retired set.
        const usize transientCreates = generation <= 2 ? SCRATCH_COUNT : 0;
        CHECK(rhi::reference::Creates[TEXTURE] == creates + 1 + transientCreates);
        CHECK(fixture.Activation.GetActiveOrNull()->GetAllocationReport().ReusedAllocations ==
              SCRATCH_COUNT - transientCreates);
        fixture.Render();
        rhi::reference::Completed = rhi::reference::Submitted;
        CHECK(fixture.Activation.GetActiveOrNull()->GetOutputSceneRevision() == generation);
    }
    const renderer::RenderGraphPoolReport report = fixture.Activation.GetPoolReport();
    CHECK(report.CreatedAllocations == uint64{2} * SCRATCH_COUNT);
    CHECK(report.ReusedAllocations == (RELOADS - 2) * SCRATCH_COUNT);
    CHECK(report.LeasedAllocations == SCRATCH_COUNT);
    CHECK(report.IdleAllocations == SCRATCH_COUNT);
    fixture.Activation.TrimPool();
    CHECK(fixture.Activation.GetPoolReport().IdleAllocations == 0);
}

TEST_CASE("RG4 reload defers reuse while the retired generation's frame is in flight", "[render-graph][pool]")
{
    ActivationFixture fixture;
    fixture.Reload(MakeScratchPackage(1), 1);
    // Submitted and still in flight when the generation is retired.
    fixture.Render();
    fixture.Reload(MakeScratchPackage(2), 2);
    REQUIRE(fixture.Activation.GetPoolReport().IdleAllocations == SCRATCH_COUNT);
    const usize creates = rhi::reference::Creates[TEXTURE];
    REQUIRE(fixture.Activation.Stage(MakeScratchPackage(3)) == rhi::RasterStatus::Ready);
    CHECK(rhi::reference::Creates[TEXTURE] == creates + 1 + SCRATCH_COUNT);
    CHECK(fixture.Activation.GetPoolReport().DeferredAcquisitions == SCRATCH_COUNT);
    CHECK(fixture.Activation.GetPoolReport().ReusedAllocations == 0);
    rhi::reference::Completed = rhi::reference::Submitted;
    // Superseding the unactivated candidate returns its never-submitted transients too.
    fixture.Reload(MakeScratchPackage(4), 3);
    CHECK(fixture.Activation.GetActiveOrNull()->GetAllocationReport().ReusedAllocations == SCRATCH_COUNT);
    CHECK(fixture.Activation.GetPoolReport().IdleAllocations == 2 * SCRATCH_COUNT);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Activation.GetActiveOrNull()->GetOutputSceneRevision() == 3);
}

TEST_CASE("RG4 alternating-extent reloads reuse each extent's own transients", "[render-graph][pool]")
{
    ActivationFixture fixture;
    constexpr usize RELOADS = 6;
    for (usize generation = 1; generation <= RELOADS; ++generation)
    {
        const bool isWide = generation % 2 == 1;
        fixture.Reload(
            MakeScratchPackage(static_cast<uint8>(generation),
                               {SCRATCH_COUNT, isWide == true ? WIDTH : HEIGHT, isWide == true ? HEIGHT : WIDTH}),
            generation);
        fixture.Render();
        rhi::reference::Completed = rhi::reference::Submitted;
    }
    const renderer::RenderGraphPoolReport report = fixture.Activation.GetPoolReport();
    // Generation n reuses generation n - 2's set, which has the same extent.
    CHECK(report.CreatedAllocations == uint64{2} * SCRATCH_COUNT);
    CHECK(report.ReusedAllocations == (RELOADS - 2) * SCRATCH_COUNT);
    CHECK(report.DeferredAcquisitions == 0);
}

TEST_CASE("RG4 serial-control activation creates every generation's attachments", "[render-graph][pool]")
{
    ActivationFixture fixture{renderer::RenderGraphAllocation::SerialControl};
    constexpr usize RELOADS = 4;
    for (usize generation = 1; generation <= RELOADS; ++generation)
    {
        const usize creates = rhi::reference::Creates[TEXTURE];
        fixture.Reload(MakeScratchPackage(static_cast<uint8>(generation)), generation);
        CHECK(rhi::reference::Creates[TEXTURE] == creates + 1 + SCRATCH_COUNT);
        CHECK(fixture.Activation.GetActiveOrNull()->GetAllocationReport().IsPooled == false);
        fixture.Render();
        rhi::reference::Completed = rhi::reference::Submitted;
    }
    const renderer::RenderGraphPoolReport report = fixture.Activation.GetPoolReport();
    CHECK(report.CreatedAllocations == 0);
    CHECK(report.IdleAllocations == 0);
}

TEST_CASE("runtime generation owns validated authored GPU pass names", "[renderer][render-graph][package]")
{
    PackageOptions options;
    options.Version = format::PACKAGE_VERSION;
    options.PassName = "Scene/\"Opaque\"";
    const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
    const renderer::RenderGraphPlan plan = package->GetPlan();
    REQUIRE(plan.PassNames.GetSize() == 1);
    CHECK(std::string_view(plan.PassNames[0].GetDataOrNull(), plan.PassNames[0].GetSize()) == options.PassName);
    for (const std::string_view invalid :
         {std::string_view{}, std::string_view{"a\0b", 3}, std::string_view{"\xC0\xAF", 2}})
    {
        options.PassName = invalid;
        const Array<uint8> bytes = MakePackageBytes(options);
        renderer::RenderGraphPackage rejected;
        CHECK(rejected.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Malformed);
        CHECK(rejected.IsLoaded() == false);
    }
    options.PassName = "Scene";
    Array<uint8> truncated = MakePackageBytes(options);
    renderer::RenderGraphPackage rejected;
    CHECK(rejected.Decode({truncated.GetData(), truncated.GetSize() - 1}) ==
          renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("runtime packages preserve capture warm-up and default older packages to zero",
          "[render-graph][activation][capture]")
{
    constexpr uint32 WARMUP = 128;
    for (const uint32 version : {format::OPAQUE_GBUFFER_PACKAGE_VERSION,
                                 format::LIGHT_TRANSFORMER_PACKAGE_VERSION,
                                 format::CAPTURE_WARMUP_PACKAGE_VERSION})
    {
        PackageOptions options;
        options.Version = version;
        options.CaptureWarmupSamples = WARMUP;
        const Array<uint8> bytes = MakePackageBytes(options);
        renderer::RenderGraphPackage package;
        REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
        CHECK(programs.CaptureWarmupSamples[0] == (version >= format::CAPTURE_WARMUP_PACKAGE_VERSION ? WARMUP : 0));
        CHECK(programs.CaptureWarmupSamples[1] == 0);
    }
}

TEST_CASE("runtime packages preserve relative policies and decode fixed legacy versions",
          "[render-graph][activation][size]")
{
    for (const uint32 version : {format::LEGACY_PACKAGE_VERSION,
                                 format::NAMED_PACKAGE_VERSION,
                                 format::VIEW_PACKAGE_VERSION,
                                 format::SCENE_PACKAGE_VERSION,
                                 format::NATIVE_RAY_PACKAGE_VERSION,
                                 format::INDEPENDENT_PROGRAM_PACKAGE_VERSION,
                                 format::STORAGE_PACKAGE_VERSION,
                                 format::ORDERED_PACKAGE_VERSION,
                                 format::VISIBILITY_PACKAGE_VERSION,
                                 format::FORWARD_PACKAGE_VERSION,
                                 format::ACCUMULATION_PACKAGE_VERSION,
                                 format::TONE_MAPPING_PACKAGE_VERSION,
                                 format::BILINEAR_PACKAGE_VERSION,
                                 format::DENOISING_PACKAGE_VERSION,
                                 format::METALFX_SPATIAL_PACKAGE_VERSION,
                                 format::SOFTWARE_RAY_PACKAGE_VERSION,
                                 format::CUSTOM_RAY_PACKAGE_VERSION,
                                 format::NATIVE_RAY_PIPELINE_PACKAGE_VERSION,
                                 format::RAY_WORKGROUP_PACKAGE_VERSION,
                                 format::COMPUTE_BVH_PACKAGE_VERSION,
                                 format::CLUSTERED_FORWARD_PACKAGE_VERSION,
                                 format::RASTER_MESH_LIGHT_PACKAGE_VERSION,
                                 format::PACKAGE_VERSION})
    {
        PackageOptions options;
        options.Version = version;
        options.ViewNumerator = 1;
        options.ViewDenominator = 2;
        const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
        const format::Resource resource = package->GetPlan().Resources[0];
        CHECK(resource.ViewNumerator == (version >= format::VIEW_PACKAGE_VERSION ? 1U : 0U));
        CHECK(resource.ViewDenominator == (version >= format::VIEW_PACKAGE_VERSION ? 2U : 1U));
        CHECK(package->GetPlan().PassNames.IsEmpty() == (version == format::LEGACY_PACKAGE_VERSION));
    }
    PackageOptions invalid;
    invalid.ViewNumerator = 1;
    invalid.ViewDenominator = 0;
    CHECK(DecodeBytes(MakePackageBytes(invalid)) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("runtime packages carry each pass's antialiasing and reject modes a pass cannot apply",
          "[render-graph][activation][antialiasing]")
{
    PackageOptions options;
    options.Version = format::SPATIAL_ANTIALIASING_PACKAGE_VERSION;
    constexpr uint32 BALANCED = static_cast<uint32>(format::SpatialAntialiasing::Balanced);
    for (uint32 mode = 0; mode <= BALANCED; ++mode)
    {
        options.Antialiasing = mode;
        CHECK(static_cast<uint32>(MakePackage(options)->GetPlan().Passes[0].Antialiasing) == mode);
    }
    options.Antialiasing = BALANCED + 1;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    // Earlier versions have no filter, and the word is part of the version's fixed layout.
    options.Version = format::POINT_SHADOW_FACE_PACKAGE_VERSION;
    options.Antialiasing = BALANCED;
    CHECK(MakePackage(options)->GetPlan().Passes[0].Antialiasing == format::SpatialAntialiasing::Off);
    options.Version = format::SPATIAL_ANTIALIASING_PACKAGE_VERSION;
    Array<uint8> truncated = MakePackageBytes(options);
    renderer::RenderGraphPackage rejected;
    CHECK(rejected.Decode({truncated.GetData(), truncated.GetSize() - sizeof(uint32)}) ==
          renderer::RenderGraphPackageStatus::Malformed);

    format::Pass pass = MakePackage(options)->GetPlan().Passes[0];
    CHECK(format::IsAntialiasingAdmitted(pass) == true);
    // Repeated draws would filter an already filtered image.
    pass.ColorLoad = format::Load::Load;
    CHECK(format::IsAntialiasingAdmitted(pass) == false);
    pass.ColorLoad = format::Load::Clear;
    pass.Program = format::Technique::DepthOnly;
    CHECK(format::IsAntialiasingAdmitted(pass) == false);
}

TEST_CASE("runtime packages carry scene domains and reject words that contradict each other",
          "[render-graph][activation][scene-participation]")
{
    constexpr uint32 OPAQUE_RECEIVER =
        format::GetSceneClassBit(format::SceneRole::Receiver, format::SceneClass::Opaque);
    constexpr uint32 OPAQUE_BLOCKER = format::GetSceneClassBit(format::SceneRole::Blocker, format::SceneClass::Opaque);
    constexpr uint32 DECLARED_RECEIVER = uint32{1} << format::SCENE_ROLE_FLAG_SHIFT;
    PackageOptions options;
    options.Version = format::SCENE_DOMAIN_PACKAGE_VERSION;
    options.SceneIntent = OPAQUE_RECEIVER | DECLARED_RECEIVER;
    options.SceneService = OPAQUE_RECEIVER;
    const format::Pass pass = MakePackage(options)->GetPlan().Passes[0];
    CHECK(pass.SceneIntent == options.SceneIntent);
    CHECK(pass.SceneService == options.SceneService);
    Array<uint8> truncated = MakePackageBytes(options);
    renderer::RenderGraphPackage rejected;
    CHECK(rejected.Decode({truncated.GetData(), truncated.GetSize() - sizeof(uint32)}) ==
          renderer::RenderGraphPackageStatus::Malformed);
    // A class without its declared role, a quality without a served class, and a role without a model.
    options.SceneIntent = OPAQUE_BLOCKER;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.SceneIntent = OPAQUE_RECEIVER | DECLARED_RECEIVER;
    options.SceneService = OPAQUE_RECEIVER | format::GetSceneApproximateBit(format::SceneRole::Blocker);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    // Bounded fields have no edge feature model, so neither word may claim their boundaries.
    options.SceneService = format::GetSceneClassBit(format::SceneRole::Boundary, format::SceneClass::Field);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    // Earlier versions declare nothing, so a query derives the service instead.
    options.Version = format::SPATIAL_ANTIALIASING_PACKAGE_VERSION;
    options.SceneService = OPAQUE_RECEIVER;
    CHECK(MakePackage(options)->GetPlan().Passes[0].SceneIntent == 0);
    CHECK(MakePackage(options)->GetPlan().Passes[0].SceneService == 0);
}

TEST_CASE("a graph without clustered deferred programs rejects an antialiased pass",
          "[render-graph][activation][antialiasing]")
{
    ActivationFixture fixture;
    PackageOptions options;
    options.Version = format::SPATIAL_ANTIALIASING_PACKAGE_VERSION;
    options.Antialiasing = static_cast<uint32>(format::SpatialAntialiasing::Fast);
    static_cast<void>(fixture.Activation.Stage(MakePackage(options)));
    static_cast<void>(fixture.Activation.Poll());
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 0);
}

TEST_CASE("activation resizes a relative generation without staging another shader generation",
          "[render-graph][activation][size]")
{
    ActivationFixture fixture;
    REQUIRE(fixture.Activation.Resize(96, 64) == rhi::RasterStatus::Ready);
    PackageOptions options;
    options.ViewNumerator = 1;
    REQUIRE(fixture.Activation.Stage(MakePackage(options)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;
    const uint64 serial = fixture.Activation.GetReport().ActiveGeneration;
    REQUIRE(fixture.Activation.Resize(193, 129) == rhi::RasterStatus::Pending);
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == serial);
    format::Resource resource{};
    REQUIRE(fixture.Activation.GetActiveOrNull()->GetResourceDescription(0, resource) == true);
    CHECK(resource.Width == 193);
    CHECK(resource.Height == 129);
    CHECK(fixture.Activation.Resize(0, 0) == rhi::RasterStatus::NotReady);
}

TEST_CASE("a candidate can use a smaller reference without resizing the drawing graph or later stages",
          "[render-graph][activation][size]")
{
    ActivationFixture fixture;
    PackageOptions options;
    options.ViewNumerator = 1;
    REQUIRE(fixture.Activation.Resize(WIDTH, HEIGHT) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Stage(MakePackage(options)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;

    REQUIRE(fixture.Activation.StageAtSize(MakePackage(options), WIDTH / 2, HEIGHT / 2) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.GetReport().ActiveGeneration == 1);
    CHECK(fixture.Activation.GetActiveOrNull()->HasPendingResize() == false);
    CHECK(fixture.Activation.GetActiveOrNull()->GetOutputSceneRevision() == 1);
    REQUIRE(fixture.Update(report, 2) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.GetReport().ActiveGeneration == 2);
    format::Resource resource{};
    REQUIRE(fixture.Activation.GetActiveOrNull()->GetResourceDescription(0, resource) == true);
    CHECK(resource.Width == WIDTH / 2);
    CHECK(resource.Height == HEIGHT / 2);

    fixture.Reload(MakePackage(options), 3);
    REQUIRE(fixture.Activation.GetActiveOrNull()->GetResourceDescription(0, resource) == true);
    CHECK(resource.Width == WIDTH);
    CHECK(resource.Height == HEIGHT);
}

TEST_CASE("resizing a staged generation requests its first extraction before activation",
          "[render-graph][activation][size]")
{
    ActivationFixture fixture;
    REQUIRE(fixture.Activation.Resize(96, 64) == rhi::RasterStatus::Ready);
    PackageOptions options;
    options.ViewNumerator = 1;
    REQUIRE(fixture.Activation.Stage(MakePackage(options)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Resize(193, 129) == rhi::RasterStatus::Pending);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Pending);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == 0);
    CHECK(fixture.Activation.GetReport().Candidate == renderer::RenderGraphCandidateState::NeedsUpdate);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.GetActiveOrNull() != nullptr);
    format::Resource resource{};
    REQUIRE(fixture.Activation.GetActiveOrNull()->GetResourceDescription(0, resource) == true);
    CHECK(resource.Width == 193);
}

TEST_CASE("runtime packages preserve scene selection and default legacy packages to full Scene",
          "[render-graph][activation][bundle]")
{
    PackageOptions options;
    options.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY;
    CHECK(MakePackage(options)->GetPlan().Passes[0].SceneData ==
          ::ludus::content::render_graph_format::SCENE_DATA_GEOMETRY);
    options.Version = format::VIEW_PACKAGE_VERSION;
    CHECK(MakePackage(options)->GetPlan().Passes[0].SceneData == ::ludus::content::render_graph_format::SCENE_DATA_ALL);
    options.Version = format::PACKAGE_VERSION;
    options.SceneData = ::ludus::content::render_graph_format::SCENE_DATA_MATERIALS;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.SceneData = ~::ludus::content::render_graph_format::SCENE_DATA_ALL;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("Native stage requirements are distinct from inline ray queries", "[render-graph][activation]")
{
    format::Pass pass{};
    pass.Program = format::Technique::RayTracing;
    pass.Traversal = format::RayTraversal::HardwarePipeline;
    renderer::RenderGraphPlan plan{};
    plan.Passes = {&pass, 1};
    CHECK(renderer::RequiresNativeRayPipeline(plan) == true);
    CHECK(renderer::RequiresHardwareRayTracing(plan) == true);
    pass.Traversal = format::RayTraversal::NativeQuery;
    CHECK(renderer::RequiresNativeRayPipeline(plan) == false);
    CHECK(renderer::RequiresHardwareRayTracing(plan) == true);
    pass.Traversal = format::RayTraversal::Custom;
    CHECK(renderer::RequiresNativeRayPipeline(plan) == false);
    CHECK(renderer::RequiresHardwareRayTracing(plan) == false);
}

TEST_CASE("Runtime packages preserve explicit software traversal and legacy native requirements",
          "[render-graph][activation]")
{
    PackageOptions options;
    options.Program = format::Technique::RayTracing;
    options.Traversal = format::RayTraversal::TriangleLoop;
    const core::UniquePtr<renderer::RenderGraphPackage> software = MakePackage(options);
    CHECK(renderer::UsesRayTracing(software->GetPlan()) == true);
    CHECK(renderer::RequiresHardwareRayTracing(software->GetPlan()) == false);
    CHECK(software->GetPlan().Passes[0].Traversal == format::RayTraversal::TriangleLoop);
    options.Version = format::METALFX_SPATIAL_PACKAGE_VERSION;
    CHECK(renderer::RequiresHardwareRayTracing(MakePackage(options)->GetPlan()) == true);
    options.Version = format::PACKAGE_VERSION;
    options.Traversal = format::RayTraversal::Custom;
    const core::UniquePtr<renderer::RenderGraphPackage> custom = MakePackage(options);
    CHECK(renderer::UsesRayTracing(custom->GetPlan()) == true);
    CHECK(renderer::RequiresHardwareRayTracing(custom->GetPlan()) == false);
    CHECK(custom->GetPlan().Passes[0].Traversal == format::RayTraversal::Custom);
    options.Version = format::SOFTWARE_RAY_PACKAGE_VERSION;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Version = format::PACKAGE_VERSION;
    options.Traversal = static_cast<format::RayTraversal>(static_cast<uint32>(format::RayTraversal::Custom) + 1);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Traversal = format::RayTraversal::ComputeBvh;
    const core::UniquePtr<renderer::RenderGraphPackage> bvh = MakePackage(options);
    CHECK(renderer::RequiresHardwareRayTracing(bvh->GetPlan()) == false);
    CHECK(bvh->GetPlan().Passes[0].Traversal == format::RayTraversal::ComputeBvh);
    // Generations before ComputeBvh, and unknown codes, reject the traversal word.
    options.Version = format::RAY_WORKGROUP_PACKAGE_VERSION;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Version = format::PACKAGE_VERSION;
    options.Traversal = static_cast<format::RayTraversal>(static_cast<uint32>(format::RayTraversal::ComputeBvh) + 1);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    for (format::RayTraversal traversal : {format::RayTraversal::TriangleLoop, format::RayTraversal::ComputeBvh})
    {
        options.Traversal = traversal;
        options.Program = format::Technique::ColorAndDepth;
        CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    }
}

TEST_CASE("Renderer selection chooses raster on a device without native rays", "[render-graph][selection]")
{
    ActivationFixture fixture;
    renderer::RenderGraphRenderer selected = renderer::RenderGraphRenderer::HardwareRayTracing;
    REQUIRE(renderer::SelectRenderGraphRenderer(fixture.Device, renderer::RenderGraphPreference::Automatic, selected) ==
            rhi::RasterStatus::Ready);
    CHECK(selected == renderer::RenderGraphRenderer::Raster);
    REQUIRE(renderer::SelectRenderGraphRenderer(fixture.Device,
                                                renderer::RenderGraphPreference::ForceRaster,
                                                selected) == rhi::RasterStatus::Ready);
    CHECK(selected == renderer::RenderGraphRenderer::Raster);
    selected = renderer::RenderGraphRenderer::HardwareRayTracing;
    CHECK(renderer::SelectRenderGraphRenderer({}, renderer::RenderGraphPreference::Automatic, selected) ==
          rhi::RasterStatus::InvalidHandle);
    CHECK(selected == renderer::RenderGraphRenderer::HardwareRayTracing);
    CHECK(renderer::SelectRenderGraphRenderer(fixture.Device,
                                              static_cast<renderer::RenderGraphPreference>(255),
                                              selected) == rhi::RasterStatus::InvalidDescription);
    CHECK(selected == renderer::RenderGraphRenderer::HardwareRayTracing);
}
TEST_CASE("Selected raster activation preserves the drawable on an invalid selection", "[render-graph][selection]")
{
    ActivationFixture fixture;
    REQUIRE(fixture.Activation.StageSelected(MakePackage({}), {}) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;
    const uint64 active = fixture.Activation.GetReport().ActiveGeneration;
    CHECK(fixture.Activation.StageSelected({}, {}) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.StageSelected(MakePackage({}), MakePackage({})) == rhi::RasterStatus::InvalidDescription);
    CHECK(fixture.Activation.GetReport().ActiveGeneration == active);
    CHECK(fixture.Activation.GetActiveOrNull()->GetOutputSceneRevision() == 1);
    fixture.Render();
}

TEST_CASE("Unsupported native rays select raster without preparing the ray package", "[render-graph][selection]")
{
    ActivationFixture fixture;
    PackageOptions rayOptions;
    rayOptions.Program = format::Technique::RayTracing;
    core::UniquePtr<renderer::RenderGraphPackage> ray = MakePackage(rayOptions);
    REQUIRE(renderer::RequiresHardwareRayTracing(ray->GetPlan()) == true);
    // This decoded candidate deliberately has no native ray shader. Selection must discard it
    // before GPU preparation, rather than reporting a missing ray artifact or tracing in software.
    REQUIRE(fixture.Activation.StageSelected(MakePackage({}), Move(ray)) == rhi::RasterStatus::Ready);
    REQUIRE(fixture.Activation.Poll() == rhi::RasterStatus::Ready);
    CHECK(fixture.Activation.GetReport().ActiveRenderer == renderer::RenderGraphRenderer::Raster);
    renderer::RenderGraphReport report;
    REQUIRE(fixture.Update(report) == rhi::RasterStatus::Ready);
    fixture.Render();
    rhi::reference::Completed = rhi::reference::Submitted;
    CHECK(fixture.Activation.GetActiveOrNull()->GetOutputSceneRevision() == 1);
}

TEST_CASE("runtime independent shader pairs decode with their own stage and binding tables",
          "[render-graph][activation]")
{
    for (const uint32 version : {format::INDEPENDENT_PROGRAM_PACKAGE_VERSION,
                                 format::STORAGE_PACKAGE_VERSION,
                                 format::ORDERED_PACKAGE_VERSION,
                                 format::VISIBILITY_PACKAGE_VERSION,
                                 format::FORWARD_PACKAGE_VERSION,
                                 format::ACCUMULATION_PACKAGE_VERSION,
                                 format::TONE_MAPPING_PACKAGE_VERSION,
                                 format::BILINEAR_PACKAGE_VERSION,
                                 format::DENOISING_PACKAGE_VERSION,
                                 format::METALFX_SPATIAL_PACKAGE_VERSION,
                                 format::SOFTWARE_RAY_PACKAGE_VERSION,
                                 format::CUSTOM_RAY_PACKAGE_VERSION,
                                 format::NATIVE_RAY_PIPELINE_PACKAGE_VERSION,
                                 format::CLUSTERED_FORWARD_PACKAGE_VERSION,
                                 format::RASTER_MESH_LIGHT_PACKAGE_VERSION,
                                 format::PACKAGE_VERSION})
    {
        constexpr format::Technique GBUFFER_PROGRAM = static_cast<format::Technique>(format::LEGACY_TECHNIQUE_COUNT);
        PackageOptions options;
        options.Version = version;
        options.Program = GBUFFER_PROGRAM;
        options.HasDepthStages = false;
        options.HasUniforms = true;
        PackageWriter writer;
        WritePlan(writer, options, 4);
        // WritePlan's uniform fixture starts with the legacy color program. Retarget
        // that serialized binding explicitly; the rest of its layout is unchanged.
        constexpr usize LEGACY_PASS_FIELDS = 10;
        constexpr usize STORAGE_TEXTURE_PASS_FIELDS = format::PASS_FIELD_COUNT - 2;
        constexpr usize SCENE_WORK_ITEM_FIELDS = STORAGE_TEXTURE_PASS_FIELDS - 2;
        const usize passBytes = (version >= format::IMAGE_LAUNCH_PACKAGE_VERSION          ? format::PASS_FIELD_COUNT
                                 : version >= format::STORAGE_TEXTURE_PACKAGE_VERSION     ? STORAGE_TEXTURE_PASS_FIELDS
                                 : version >= format::SCENE_WORK_ITEMS_PACKAGE_VERSION    ? SCENE_WORK_ITEM_FIELDS
                                 : version >= format::RASTER_TONE_MAPPING_PACKAGE_VERSION ? SCENE_WORK_ITEM_FIELDS - 1
                                 : version >= format::SOFTWARE_RAY_PACKAGE_VERSION        ? SCENE_WORK_ITEM_FIELDS - 2
                                 : version >= format::DENOISING_PACKAGE_VERSION           ? SCENE_WORK_ITEM_FIELDS - 3
                                 : version >= format::BILINEAR_PACKAGE_VERSION            ? SCENE_WORK_ITEM_FIELDS - 4
                                 : version >= format::TONE_MAPPING_PACKAGE_VERSION        ? SCENE_WORK_ITEM_FIELDS - 5
                                 : version >= format::ACCUMULATION_PACKAGE_VERSION        ? SCENE_WORK_ITEM_FIELDS - 6
                                 : version >= format::VISIBILITY_PACKAGE_VERSION          ? SCENE_WORK_ITEM_FIELDS - 7
                                 : version >= format::ORDERED_PACKAGE_VERSION             ? SCENE_WORK_ITEM_FIELDS - 9
                                                                                          : LEGACY_PASS_FIELDS) *
                                sizeof(uint32);
        const usize bindingOffset =
            format::HEADER_BYTES +
            2 * (version >= format::PIXEL_BUFFER_PACKAGE_VERSION ? format::RESOURCE_RECORD_BYTES
                                                                 : format::RELATIVE_RESOURCE_RECORD_BYTES) +
            format::CAMERA_RECORD_BYTES + passBytes;
        writer.Bytes[bindingOffset] = static_cast<uint8>(format::LEGACY_TECHNIQUE_COUNT);
        const format::StageRole vertexRole =
            static_cast<format::StageRole>(format::GetRasterStageRole(GBUFFER_PROGRAM, 0));
        const format::StageRole fragmentRole =
            static_cast<format::StageRole>(format::GetRasterStageRole(GBUFFER_PROGRAM, 1));
        for (const format::ShaderTarget target : {format::ShaderTarget::Wgsl, format::ShaderTarget::Metal})
        {
            WriteStage(writer, vertexRole, target, VERTEX_TEXT, "GBufferVertex");
            WriteStage(writer, fragmentRole, target, FRAGMENT_TEXT, "GBufferFragment");
        }
        writer.WriteSceneResources(version);
        writer.WriteWord(static_cast<uint32>(options.PassName.size()));
        writer.WritePadded(options.PassName);
        renderer::RenderGraphPackage package;
        REQUIRE(package.Decode({writer.Bytes.GetData(), writer.Bytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        CHECK(package.GetPlan().Passes[0].Program == GBUFFER_PROGRAM);
        const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
        CHECK(programs.ColorFragment.Artifact.Wgsl.empty() == true);
        CHECK(programs.AdditionalRasterStages[0].Artifact.WgslEntry == "GBufferVertex");
        CHECK(programs.AdditionalRasterStages[1].Artifact.WgslEntry == "GBufferFragment");
        REQUIRE(programs.AdditionalRasterStages[1].Bindings.GetSize() == 1);
        CHECK(programs.AdditionalRasterStages[1].Bindings[0].MinSize == METAL_MATERIAL_BYTES);
        // Old formats must never reinterpret an extended role as a legacy program.
        writer.Bytes[sizeof(uint32)] = static_cast<uint8>(format::NATIVE_RAY_PACKAGE_VERSION);
        renderer::RenderGraphPackage legacy;
        CHECK(legacy.Decode({writer.Bytes.GetData(), writer.Bytes.GetSize()}) ==
              renderer::RenderGraphPackageStatus::Malformed);
        CHECK(legacy.IsLoaded() == false);
    }
}

TEST_CASE("runtime packages validate explicit accumulation and preserve legacy ray defaults",
          "[render-graph][activation][accumulation]")
{
    PackageOptions options;
    options.AccumulationSamples = 2;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Program = format::Technique::RayTracing;
    options.HasDepthStages = false;
    CHECK(MakePackage(options)->GetPlan().Passes[0].AccumulationSamples == 2);
    options.AccumulationSamples = format::MAX_ACCUMULATION_SAMPLES + 1;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Version = format::FORWARD_PACKAGE_VERSION;
    CHECK(MakePackage(options)->GetPlan().Passes[0].AccumulationSamples == format::MAX_ACCUMULATION_SAMPLES);
}

TEST_CASE("runtime packages validate explicit tone mapping and retain the version 13 pass layout",
          "[render-graph][activation][tone-mapping]")
{
    PackageOptions options;
    options.ToneMappingExposure = 2;
    // A raster ToneMap needs version 29's fused deferred resolve.
    options.Version = format::TILED_RAY_PACKAGE_VERSION;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Version = format::PACKAGE_VERSION;
    options.Program = format::Technique::RayTracing;
    options.HasDepthStages = false;
    CHECK(MakePackage(options)->GetPlan().Passes[0].ToneMappingExposure == 2);
    for (const float32 exposure : {0.F, format::MIN_TONE_MAPPING_EXPOSURE, format::MAX_TONE_MAPPING_EXPOSURE})
    {
        options.ToneMappingExposure = exposure;
        CHECK(MakePackage(options)->GetPlan().Passes[0].ToneMappingExposure == exposure);
    }
    for (const float32 exposure : {-1.F,
                                   .001F,
                                   format::MAX_TONE_MAPPING_EXPOSURE + 1,
                                   std::numeric_limits<float32>::infinity(),
                                   std::numeric_limits<float32>::quiet_NaN()})
    {
        options.ToneMappingExposure = exposure;
        CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    }
    options.Version = format::ACCUMULATION_PACKAGE_VERSION;
    options.AccumulationSamples = 2;
    const core::UniquePtr<renderer::RenderGraphPackage> legacy = MakePackage(options);
    CHECK(legacy->GetPlan().Passes[0].AccumulationSamples == 2);
    CHECK(legacy->GetPlan().Passes[0].ToneMappingExposure == 0);
}

TEST_CASE("runtime packages admit a ToneMap curve on ray and raster color passes",
          "[render-graph][activation][tone-mapping]")
{
    PackageOptions options;
    options.ToneMappingExposure = 1.5F;
    options.ToneMappingCurve = format::DisplayCurve::PbrNeutral;
    const core::UniquePtr<renderer::RenderGraphPackage> raster = MakePackage(options);
    CHECK(raster->GetPlan().Passes[0].ToneMappingExposure == 1.5F);
    CHECK(raster->GetPlan().Passes[0].ToneMappingCurve == format::DisplayCurve::PbrNeutral);
    options.Program = format::Technique::RayTracing;
    options.HasDepthStages = false;
    CHECK(MakePackage(options)->GetPlan().Passes[0].ToneMappingCurve == format::DisplayCurve::PbrNeutral);
    // A depth-only pass writes no color to convert.
    options.Program = format::Technique::DepthOnly;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Program = format::Technique::ColorAndDepth;
    // Without a ToneMap the curve word keeps its zero code.
    options.HasDepthStages = true;
    options.ToneMappingExposure = 0;
    options.ToneMappingCurve = format::DisplayCurve::PbrNeutral;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.ToneMappingExposure = 1;
    options.ToneMappingCurve = static_cast<format::DisplayCurve>(2);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("legacy scene-ray packages preserve implicit tone mapping independently of accumulation",
          "[render-graph][activation][tone-mapping]")
{
    for (const uint32 version : {format::FORWARD_PACKAGE_VERSION,
                                 format::ACCUMULATION_PACKAGE_VERSION,
                                 format::TONE_MAPPING_PACKAGE_VERSION,
                                 format::BILINEAR_PACKAGE_VERSION,
                                 format::DENOISING_PACKAGE_VERSION,
                                 format::METALFX_SPATIAL_PACKAGE_VERSION,
                                 format::SOFTWARE_RAY_PACKAGE_VERSION,
                                 format::CUSTOM_RAY_PACKAGE_VERSION,
                                 format::NATIVE_RAY_PIPELINE_PACKAGE_VERSION,
                                 format::CLUSTERED_FORWARD_PACKAGE_VERSION,
                                 format::RASTER_MESH_LIGHT_PACKAGE_VERSION,
                                 format::PACKAGE_VERSION})
    {
        for (const format::StageRole compute : {format::StageRole::RayCompute,
                                                format::StageRole::SceneRayCompute,
                                                format::StageRole::PersistentRayCompute})
        {
            PackageOptions options;
            options.Version = version;
            options.Program = format::Technique::RayTracing;
            options.AccumulationSamples = 2;
            PackageWriter writer;
            WritePlan(writer, options, 3);
            const usize computeStage = writer.Bytes.GetSize();
            constexpr usize STAGES = 3;
            StaticArray<usize, STAGES> stageOffsets{};
            usize stageIndex = 0;
            for (const format::StageRole role :
                 {compute, format::StageRole::RayImageVertex, format::StageRole::RayImageFragment})
            {
                stageOffsets[stageIndex++] = writer.Bytes.GetSize();
                const bool isImageVertex = role == format::StageRole::RayImageVertex;
                writer.WriteWord(static_cast<uint32>(role));
                writer.WriteWord(static_cast<uint32>(format::ShaderTarget::Wgsl));
                writer.WriteWord(isImageVertex == true ? 1 : 0);
                constexpr std::string_view ENTRY = "Main";
                writer.WriteWord(static_cast<uint32>(ENTRY.size()));
                writer.WriteWord(static_cast<uint32>(FRAGMENT_TEXT.size()));
                writer.WriteWord(0);
                if (role == compute && version >= format::RAY_WORKGROUP_PACKAGE_VERSION)
                {
                    writer.WriteWord(8);
                    writer.WriteWord(8);
                    writer.WriteWord(1);
                }
                if (isImageVertex == true)
                {
                    writer.WriteWord(0);
                    writer.WriteWord(static_cast<uint32>(format::InputFormat::Float2));
                }
                writer.WritePadded(ENTRY);
                writer.WritePadded(FRAGMENT_TEXT);
            }
            const usize stagesEnd = writer.Bytes.GetSize();
            writer.WriteSceneResources(version);
            writer.WriteWord(static_cast<uint32>(options.PassName.size()));
            writer.WritePadded(options.PassName);
            renderer::RenderGraphPackage package;
            REQUIRE(package.Decode({writer.Bytes.GetData(), writer.Bytes.GetSize()}) ==
                    renderer::RenderGraphPackageStatus::Ready);
            const renderer::RenderGraphPrograms programs = package.GetPrograms({}, {});
            CHECK(programs.RayCompute.WorkgroupSize[0] ==
                  (version >= format::RAY_WORKGROUP_PACKAGE_VERSION ? 8U : 64U));
            CHECK(programs.RayCompute.WorkgroupSize[1] == (version >= format::RAY_WORKGROUP_PACKAGE_VERSION ? 8U : 1U));
            CHECK(programs.RayCompute.WorkgroupSize[2] == 1);
            if (version >= format::RAY_WORKGROUP_PACKAGE_VERSION)
            {
                const usize dimensions = computeStage + format::STAGE_FIELD_COUNT * sizeof(uint32);
                for (const usize axis : {usize{0}, usize{1}, usize{2}})
                {
                    Array<uint8> invalid = writer.Bytes;
                    invalid[dimensions + axis * sizeof(uint32)] = 0;
                    CHECK(DecodeBytes(invalid) == renderer::RenderGraphPackageStatus::Malformed);
                }
                Array<uint8> invalidDepth = writer.Bytes;
                invalidDepth[dimensions + 2 * sizeof(uint32)] = 2;
                CHECK(DecodeBytes(invalidDepth) == renderer::RenderGraphPackageStatus::Malformed);
                renderer::RenderGraphPackage truncated;
                CHECK(truncated.Decode({writer.Bytes.GetData(), dimensions + 2 * sizeof(uint32)}) ==
                      renderer::RenderGraphPackageStatus::Malformed);
                // A second target of the same role must describe the same workgroup.
                for (const uint8 width : {uint8{8}, uint8{64}})
                {
                    PackageWriter multiple;
                    for (usize byte = 0; byte < stagesEnd; ++byte)
                    {
                        multiple.Bytes.Add(writer.Bytes[byte]);
                    }
                    const usize second = multiple.Bytes.GetSize();
                    for (usize byte = computeStage; byte < stagesEnd; ++byte)
                    {
                        multiple.Bytes.Add(writer.Bytes[byte]);
                    }
                    for (const usize offset : stageOffsets)
                    {
                        multiple.Bytes[second + offset - computeStage + sizeof(uint32)] =
                            static_cast<uint8>(format::ShaderTarget::Metal);
                    }
                    multiple.Bytes[second + format::STAGE_FIELD_COUNT * sizeof(uint32)] = width;
                    for (usize byte = stagesEnd; byte < writer.Bytes.GetSize(); ++byte)
                    {
                        multiple.Bytes.Add(writer.Bytes[byte]);
                    }
                    constexpr usize STAGE_COUNT_OFFSET = 9 * sizeof(uint32);
                    multiple.Bytes[STAGE_COUNT_OFFSET] = STAGES * 2;
                    CHECK(DecodeBytes(multiple.Bytes) == (width == 8 ? renderer::RenderGraphPackageStatus::Ready
                                                                     : renderer::RenderGraphPackageStatus::Malformed));
                }
            }
            CHECK(package.GetPlan().Passes[0].ToneMappingExposure ==
                  (version < format::TONE_MAPPING_PACKAGE_VERSION && compute != format::StageRole::RayCompute ? 1 : 0));
            const uint32 expectedSamples = version >= format::ACCUMULATION_PACKAGE_VERSION ? 2
                                           : compute == format::StageRole::PersistentRayCompute
                                               ? 0
                                               : format::MAX_ACCUMULATION_SAMPLES;
            CHECK(package.GetPlan().Passes[0].AccumulationSamples == expectedSamples);
        }
    }
}

TEST_CASE("runtime packages preserve bilinear source indices without scene uniforms",
          "[render-graph][activation][bilinear]")
{
    PackageOptions options;
    options.Program = format::Technique::BilinearUpscale;
    options.SceneData = 0;
    options.SourceColor = 1;
    const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
    REQUIRE(package->GetPlan().Passes.GetSize() == 1);
    CHECK(package->GetPlan().Passes[0].Program == format::Technique::BilinearUpscale);
    CHECK(package->GetPlan().Passes[0].SourceColor == 1);
    CHECK(package->GetPlan().Passes[0].SceneData == 0);
    options.SceneData = format::SCENE_DATA_ALL;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Program = format::Technique::ColorAndDepth;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Version = format::TONE_MAPPING_PACKAGE_VERSION;
    options.Program = format::Technique::BilinearUpscale;
    options.SceneData = 0;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Program = format::Technique::RayTracing;
    options.SceneData = format::SCENE_DATA_ALL;
    options.HasDepthStages = false;
    options.ToneMappingExposure = 2;
    const core::UniquePtr<renderer::RenderGraphPackage> toneMapped = MakePackage(options);
    CHECK(toneMapped->GetPlan().Passes[0].ToneMappingExposure == 2);
    CHECK(toneMapped->GetPlan().Passes[0].SourceColor == format::ABSENT);
}

TEST_CASE("MetalFX image roles require package version seventeen and preserve bilinear version fifteen",
          "[render-graph][activation][metalfx]")
{
    PackageOptions options;
    options.SceneData = 0;
    options.SourceColor = 1;
    for (const format::Technique technique :
         {format::Technique::MetalFxSpatialUpscale, format::Technique::MetalFxSpatialPerceptualUpscale})
    {
        options.Program = technique;
        options.Version = format::METALFX_SPATIAL_PACKAGE_VERSION;
        const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
        CHECK(package->GetPlan().Passes[0].Program == technique);
        CHECK(package->GetPlan().Passes[0].SourceColor == 1);
        options.Version = format::DENOISING_PACKAGE_VERSION;
        CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
        options.Version = format::BILINEAR_PACKAGE_VERSION;
        CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    }
    options.Program = format::Technique::BilinearUpscale;
    for (const uint32 version : {format::BILINEAR_PACKAGE_VERSION, format::DENOISING_PACKAGE_VERSION})
    {
        options.Version = version;
        const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
        CHECK(package->GetPlan().Passes[0].Program == format::Technique::BilinearUpscale);
        CHECK(package->GetPlan().Passes[0].SourceColor == 1);
    }
}

TEST_CASE("runtime denoising fields preserve modes and reject invalid raster use",
          "[render-graph][activation][denoising]")
{
    PackageOptions options;
    options.DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::Balanced);
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
    options.Program = format::Technique::RayTracing;
    options.HasDepthStages = false;
    for (const format::ProcessingQuality quality :
         {format::ProcessingQuality::Fast, format::ProcessingQuality::Balanced, format::ProcessingQuality::High})
    {
        options.DenoisingQuality = static_cast<uint32>(quality);
        const core::UniquePtr<renderer::RenderGraphPackage> package = MakePackage(options);
        CHECK(package->GetPlan().Passes[0].DenoisingQuality == static_cast<uint32>(quality));
        CHECK(renderer::RequiresDenoising(package->GetPlan()) == true);
        // Bypassing leaves the plan a disabled Denoise node would have cooked.
        package->BypassDenoising();
        CHECK(package->GetPlan().Passes[0].DenoisingQuality == 0);
        CHECK(renderer::RequiresDenoising(package->GetPlan()) == false);
    }
    options.Version = format::BILINEAR_PACKAGE_VERSION;
    const core::UniquePtr<renderer::RenderGraphPackage> legacy = MakePackage(options);
    CHECK(legacy->GetPlan().Passes[0].DenoisingQuality == 0);
    options.Version = format::PACKAGE_VERSION;
    options.DenoisingQuality = static_cast<uint32>(format::ProcessingQuality::High) + 1;
    CHECK(DecodeBytes(MakePackageBytes(options)) == renderer::RenderGraphPackageStatus::Malformed);
}

namespace
{
/// One WGSL ray generation: the given compute role and the ray image pair, then the scene resource word.
/// base supplies the version and any other plan option; the ray program and accumulation are fixed.
Array<uint8> MakeRayPackageBytes(format::StageRole compute, uint32 sceneResources, const PackageOptions& base = {})
{
    PackageOptions options = base;
    options.Program = format::Technique::RayTracing;
    options.AccumulationSamples = 2;
    PackageWriter writer;
    WritePlan(writer, options, 3);
    for (const format::StageRole role :
         {compute, format::StageRole::RayImageVertex, format::StageRole::RayImageFragment})
    {
        const bool isImageVertex = role == format::StageRole::RayImageVertex;
        constexpr std::string_view ENTRY = "Main";
        constexpr uint32 WORKGROUP_WIDTH = 8;
        writer.WriteWord(static_cast<uint32>(role));
        writer.WriteWord(static_cast<uint32>(format::ShaderTarget::Wgsl));
        writer.WriteWord(isImageVertex == true ? 1 : 0);
        writer.WriteWord(static_cast<uint32>(ENTRY.size()));
        writer.WriteWord(static_cast<uint32>(FRAGMENT_TEXT.size()));
        writer.WriteWord(0);
        if (writer.HasProgramNames == true)
        {
            writer.WriteWord(static_cast<uint32>(PROGRAM_NAME.size()));
            writer.WritePadded(PROGRAM_NAME);
        }
        if (role == compute)
        {
            writer.WriteWord(WORKGROUP_WIDTH);
            writer.WriteWord(WORKGROUP_WIDTH);
            writer.WriteWord(1);
        }
        if (isImageVertex == true)
        {
            writer.WriteWord(0);
            writer.WriteWord(static_cast<uint32>(format::InputFormat::Float2));
        }
        writer.WritePadded(ENTRY);
        writer.WritePadded(FRAGMENT_TEXT);
    }
    writer.WriteSceneResources(options.Version, sceneResources);
    writer.WriteWord(static_cast<uint32>(options.PassName.size()));
    writer.WritePadded(options.PassName);
    WritePassExtensions(writer, options);
    return Move(writer.Bytes);
}
} // namespace

namespace
{
struct ExternalInputOptions final
{
    uint32 Version = format::EXTERNAL_INPUT_VERSION;
    uint32 Stride = 48;
    uint32 Capacity = 4;
    uint32 TargetMask = uint32{1} << static_cast<uint32>(format::ShaderTarget::Wgsl);
    uint8 Digest = 0x5A;
    std::string_view Name = "Main/edges";
};
using PassExternalInputs = StaticArray<uint32, format::MAX_PASS_EXTERNAL_INPUTS>;
/// A version 58 scene compute generation whose one pass reads slots of the given external inputs.
Array<uint8> MakeExternalInputPackageBytes(BorrowedView<const ExternalInputOptions> inputs,
                                           const PassExternalInputs& slots,
                                           format::StageRole compute = format::StageRole::PersistentRayCompute,
                                           const PackageOptions& base = {})
{
    PackageOptions options = base;
    options.Version = format::EXTERNAL_INPUT_PACKAGE_VERSION;
    PackageWriter writer;
    writer.Bytes = MakeRayPackageBytes(compute, 0, options);
    writer.WriteWord(static_cast<uint32>(inputs.GetSize()));
    for (const ExternalInputOptions& input : inputs)
    {
        writer.WriteWord(input.Version);
        writer.WriteWord(input.Stride);
        writer.WriteWord(input.Capacity);
        writer.WriteWord(input.TargetMask);
        for (usize target = 0; target < format::SHADER_TARGET_COUNT; ++target)
        {
            if ((input.TargetMask & (uint32{1} << target)) != 0)
            {
                writer.WriteIdentity(input.Digest);
            }
        }
        writer.WriteWord(static_cast<uint32>(input.Name.size()));
        writer.WritePadded(input.Name);
    }
    for (const uint32 slot : slots)
    {
        writer.WriteWord(slot);
    }
    return Move(writer.Bytes);
}
} // namespace

TEST_CASE("runtime packages carry named external inputs and bind them after every other scene compute slot",
          "[render-graph][activation][external-inputs]")
{
    const StaticArray<ExternalInputOptions, 2> inputs{{{}, { .Stride = 16, .Digest = 0x3C, .Name = "Main/samples" }}};
    const Array<uint8> bytes = MakeExternalInputPackageBytes(inputs, {{1, 0}});
    renderer::RenderGraphPackage package;
    REQUIRE(package.Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    const renderer::RenderGraphPlan plan = package.GetPlan();
    REQUIRE(plan.ExternalInputs.GetSize() == 2);
    REQUIRE(plan.ExternalInputNames.GetSize() == 2);
    CHECK(plan.ExternalInputs[0].Stride == 48);
    CHECK(plan.ExternalInputs[1].Count == 4);
    constexpr usize WGSL_TARGET = static_cast<usize>(format::ShaderTarget::Wgsl);
    CHECK(plan.ExternalInputs[1].LayoutDigests[WGSL_TARGET][format::IDENTITY_BYTES - 1] == 0x3C);
    CHECK(std::string_view{plan.ExternalInputNames[1].GetDataOrNull(), plan.ExternalInputNames[1].GetSize()} ==
          "Main/samples");
    // A pass names its inputs in the order of its shader's slots, not of the table.
    CHECK(plan.Passes[0].ExternalInputs[0] == 1);
    CHECK(plan.Passes[0].ExternalInputs[1] == 0);
    const BorrowedView<const rhi::RasterBinding> bindings = package.GetPrograms({}, {}).RayCompute.Bindings;
    for (usize slot = 0; slot < format::MAX_PASS_EXTERNAL_INPUTS; ++slot)
    {
        const rhi::RasterBinding& binding = bindings[bindings.GetSize() - format::MAX_PASS_EXTERNAL_INPUTS + slot];
        CHECK(binding.Binding == format::FIRST_EXTERNAL_INPUT_BINDING + slot);
        CHECK(binding.Kind == rhi::RasterBindingKind::StorageRead);
        CHECK(binding.Visibility == rhi::RasterVisibility::Compute);
        CHECK(binding.MinSize == LUDUS_GPU_PREVIEW_VECTOR_BYTES);
    }
    // A package without the table keeps its version, its bindings and an empty plan table.
    PackageOptions earlier;
    earlier.Version = format::TERRAIN_LAYER_PACKAGE_VERSION;
    const Array<uint8> without = MakeRayPackageBytes(format::StageRole::PersistentRayCompute, 0, earlier);
    renderer::RenderGraphPackage previous;
    REQUIRE(previous.Decode({without.GetData(), without.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
    CHECK(previous.GetPlan().ExternalInputs.IsEmpty() == true);
    CHECK(previous.GetPlan().Passes[0].ExternalInputs[0] == format::ABSENT);
    CHECK(previous.GetPrograms({}, {}).RayCompute.Bindings.GetSize() ==
          bindings.GetSize() - format::MAX_PASS_EXTERNAL_INPUTS);
}

TEST_CASE("runtime packages reject external input records that a pass could not read safely",
          "[render-graph][activation][external-inputs]")
{
    using PackageStatus = renderer::RenderGraphPackageStatus;
    constexpr uint32 ABSENT = format::ABSENT;
    const ExternalInputOptions valid;
    REQUIRE(DecodeBytes(MakeExternalInputPackageBytes({&valid, 1}, {{0, ABSENT}})) == PackageStatus::Ready);
    // Every truncation of the table fails, and so does a trailing word.
    Array<uint8> bytes = MakeExternalInputPackageBytes({&valid, 1}, {{0, ABSENT}});
    PackageOptions earlier;
    earlier.Version = format::TERRAIN_LAYER_PACKAGE_VERSION;
    const usize tableOffset = MakeRayPackageBytes(format::StageRole::PersistentRayCompute, 0, earlier).GetSize();
    for (usize size = tableOffset; size < bytes.GetSize(); size += sizeof(uint32))
    {
        renderer::RenderGraphPackage truncated;
        CHECK(truncated.Decode({bytes.GetData(), size}) == PackageStatus::Malformed);
    }
    for (usize i = 0; i < sizeof(uint32); ++i)
    {
        bytes.Add(0);
    }
    CHECK(DecodeBytes(bytes) == PackageStatus::Malformed);
    const auto decodeRow = [](const ExternalInputOptions& row) {
        return DecodeBytes(MakeExternalInputPackageBytes({&row, 1}, {{0, format::ABSENT}}));
    };
    ExternalInputOptions row = valid;
    row.Version = format::EXTERNAL_INPUT_VERSION + 1;
    CHECK(decodeRow(row) == PackageStatus::UnsupportedVersion);
    // No stride or capacity, a partial word, more bytes than one buffer admits, and an unknown or missing target.
    for (const StaticArray<uint32, 3>& fields : {StaticArray<uint32, 3>{{0, 4, valid.TargetMask}},
                                                 StaticArray<uint32, 3>{{48, 0, valid.TargetMask}},
                                                 StaticArray<uint32, 3>{{46, 4, valid.TargetMask}},
                                                 StaticArray<uint32, 3>{{48, 0x7FFFFFFF, valid.TargetMask}},
                                                 StaticArray<uint32, 3>{{48, 4, 0}},
                                                 StaticArray<uint32, 3>{{48, 4, 0x80000000}}})
    {
        row = valid;
        row.Stride = fields[0];
        row.Capacity = fields[1];
        row.TargetMask = fields[2];
        CHECK(decodeRow(row) == PackageStatus::Malformed);
    }
    for (const std::string_view name : {std::string_view{}, std::string_view{"a\0b", 3}, std::string_view{"\xFF"}})
    {
        row = valid;
        row.Name = name;
        CHECK(decodeRow(row) == PackageStatus::Malformed);
    }
    const StaticArray<ExternalInputOptions, 2> duplicate{};
    CHECK(DecodeBytes(MakeExternalInputPackageBytes(duplicate, {{0, 1}})) == PackageStatus::Malformed);
    CHECK(DecodeBytes(MakeExternalInputPackageBytes({}, {{ABSENT, ABSENT}})) == PackageStatus::Malformed);
    const StaticArray<ExternalInputOptions, format::MAX_EXTERNAL_INPUTS + 1> tooMany{};
    CHECK(DecodeBytes(MakeExternalInputPackageBytes(tooMany, {{0, ABSENT}})) == PackageStatus::CapacityExceeded);
    // A slot outside the table, a gap, and a table that no pass reads.
    CHECK(DecodeBytes(MakeExternalInputPackageBytes({&valid, 1}, {{1, ABSENT}})) == PackageStatus::Malformed);
    CHECK(DecodeBytes(MakeExternalInputPackageBytes({&valid, 1}, {{ABSENT, 0}})) == PackageStatus::Malformed);
    CHECK(DecodeBytes(MakeExternalInputPackageBytes({&valid, 1}, {{ABSENT, ABSENT}})) == PackageStatus::Malformed);
    // A kernel for a target without a layout digest.
    row = valid;
    row.TargetMask = uint32{1} << static_cast<uint32>(format::ShaderTarget::Metal);
    CHECK(decodeRow(row) == PackageStatus::Malformed);
    // Only the scene compute kernel with persistent buffers has the slots.
    CHECK(DecodeBytes(MakeExternalInputPackageBytes({&valid, 1}, {{0, ABSENT}}, format::StageRole::SceneRayCompute)) ==
          PackageStatus::Malformed);
}

TEST_CASE("RG3 version 25 packages append the LTC table binding to each scene compute role",
          "[render-graph][activation][ltc]")
{
    for (const format::StageRole compute :
         {format::StageRole::RayCompute, format::StageRole::SceneRayCompute, format::StageRole::PersistentRayCompute})
    {
        renderer::RenderGraphPackage without;
        const Array<uint8> withoutBytes = MakeRayPackageBytes(compute, 0);
        REQUIRE(without.Decode({withoutBytes.GetData(), withoutBytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms ordinary = without.GetPrograms({}, {});
        CHECK(ordinary.HasLtcTable == false);
        REQUIRE(ordinary.RayCompute.Bindings.IsEmpty() == false);
        CHECK(ordinary.RayCompute.Bindings[ordinary.RayCompute.Bindings.GetSize() - 1].Binding !=
              LUDUS_GRAPH_LTC_TABLE_BINDING);

        renderer::RenderGraphPackage with;
        const Array<uint8> withBytes = MakeRayPackageBytes(compute, format::SCENE_RESOURCE_LTC_TABLE);
        REQUIRE(with.Decode({withBytes.GetData(), withBytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms table = with.GetPrograms({}, {});
        CHECK(table.HasLtcTable == true);
        // The frozen ABI is unchanged; the table slot follows it, as reflection orders it in a header.
        REQUIRE(table.RayCompute.Bindings.GetSize() ==
                ordinary.RayCompute.Bindings.GetSize() + LUDUS_GRAPH_LTC_TABLE_BINDING_COUNT);
        for (usize i = 0; i < ordinary.RayCompute.Bindings.GetSize(); ++i)
        {
            CHECK(table.RayCompute.Bindings[i].Binding == ordinary.RayCompute.Bindings[i].Binding);
            CHECK(table.RayCompute.Bindings[i].Kind == ordinary.RayCompute.Bindings[i].Kind);
        }
        const rhi::RasterBinding& last = table.RayCompute.Bindings[table.RayCompute.Bindings.GetSize() - 1];
        CHECK(last.Binding == LUDUS_GRAPH_LTC_TABLE_BINDING);
        CHECK(last.Kind == rhi::RasterBindingKind::StorageRead);
        CHECK(last.Visibility == rhi::RasterVisibility::Compute);
        CHECK(last.MinSize == LUDUS_GPU_PREVIEW_VECTOR_BYTES);

        // The failure summary follows the table, as its slot orders it in a reflected header.
        renderer::RenderGraphPackage summarized;
        const Array<uint8> summarizedBytes =
            MakeRayPackageBytes(compute, format::SCENE_RESOURCE_LTC_TABLE | format::SCENE_RESOURCE_FAILURE_SUMMARY);
        REQUIRE(summarized.Decode({summarizedBytes.GetData(), summarizedBytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms counted = summarized.GetPrograms({}, {});
        REQUIRE(counted.RayCompute.Bindings.GetSize() ==
                table.RayCompute.Bindings.GetSize() + LUDUS_GRAPH_FAILURE_BINDING_COUNT);
        CHECK(counted.RayCompute.Bindings[table.RayCompute.Bindings.GetSize() - 1].Binding ==
              LUDUS_GRAPH_LTC_TABLE_BINDING);
        const rhi::RasterBinding& failures = counted.RayCompute.Bindings[counted.RayCompute.Bindings.GetSize() - 1];
        CHECK(failures.Binding == LUDUS_GRAPH_FAILURE_BINDING);
        CHECK(failures.Kind == rhi::RasterBindingKind::StorageReadWrite);
        CHECK(failures.Visibility == rhi::RasterVisibility::Compute);
    }
    // Undefined scene resource bits, and a table without a ray kernel to read it, are malformed.
    // Keep reserved bits in the malformed fixture as new resource flags are assigned.
    constexpr uint32 FLAGS_WITH_UNKNOWN_BITS = std::numeric_limits<uint32>::max();
    CHECK(DecodeBytes(MakeRayPackageBytes(format::StageRole::SceneRayCompute, FLAGS_WITH_UNKNOWN_BITS)) ==
          renderer::RenderGraphPackageStatus::Malformed);
    PackageWriter raster;
    PackageOptions options;
    WritePlan(raster, options, 2);
    WriteStage(raster, format::StageRole::ColorVertex, VERTEX_TEXT, "VertexMain");
    WriteStage(raster, format::StageRole::ColorFragment, FRAGMENT_TEXT, "FragmentMain");
    raster.WriteSceneResources(options.Version, format::SCENE_RESOURCE_LTC_TABLE);
    raster.WriteWord(static_cast<uint32>(options.PassName.size()));
    raster.WritePadded(options.PassName);
    CHECK(DecodeBytes(raster.Bytes) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("RG3 version 38 packages append the World-feature tables in slot order",
          "[render-graph][activation][world-features]")
{
    constexpr uint32 ALL_TABLES = format::SCENE_RESOURCE_LTC_TABLE | format::SCENE_RESOURCE_FAILURE_SUMMARY |
                                  format::SCENE_RESOURCE_ATMOSPHERE_SKY | format::SCENE_RESOURCE_AERIAL_PERSPECTIVE;
    for (const format::StageRole compute :
         {format::StageRole::SceneRayCompute, format::StageRole::PersistentRayCompute})
    {
        renderer::RenderGraphPackage plain;
        const Array<uint8> plainBytes = MakeRayPackageBytes(compute, format::SCENE_RESOURCE_FAILURE_SUMMARY);
        REQUIRE(plain.Decode({plainBytes.GetData(), plainBytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms ordinary = plain.GetPrograms({}, {});
        CHECK(ordinary.HasAtmosphereSky == false);
        CHECK(ordinary.HasAerialPerspective == false);
        CHECK(renderer::GetWorldFeatureSupport(ordinary, renderer::WorldFeature::AtmosphereSky) ==
              renderer::WorldFeatureSupport::NotRendered);

        renderer::RenderGraphPackage featured;
        const Array<uint8> featuredBytes = MakeRayPackageBytes(compute, ALL_TABLES);
        REQUIRE(featured.Decode({featuredBytes.GetData(), featuredBytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = featured.GetPrograms({}, {});
        CHECK(programs.HasAtmosphereSky == true);
        CHECK(programs.HasAerialPerspective == true);
        CHECK(renderer::GetWorldFeatureSupport(programs, renderer::WorldFeature::AtmosphereSky) ==
              renderer::WorldFeatureSupport::Approximated);
        CHECK(renderer::GetWorldFeatureSupport(programs, renderer::WorldFeature::AerialPerspective) ==
              renderer::WorldFeatureSupport::Approximated);
        // The renderer-owned slots close the frozen ABI in slot order, as reflection orders them in a header.
        const usize count = programs.RayCompute.Bindings.GetSize();
        constexpr usize RENDERER_SLOTS = 4;
        REQUIRE(count == ordinary.RayCompute.Bindings.GetSize() - LUDUS_GRAPH_FAILURE_BINDING_COUNT + RENDERER_SLOTS);
        const StaticArray<uint32, RENDERER_SLOTS> expected{{LUDUS_GRAPH_AERIAL_PERSPECTIVE_BINDING,
                                                            LUDUS_GRAPH_LTC_TABLE_BINDING,
                                                            LUDUS_GRAPH_FAILURE_BINDING,
                                                            LUDUS_GRAPH_ATMOSPHERE_SKY_BINDING}};
        for (usize i = 0; i < RENDERER_SLOTS; ++i)
        {
            const rhi::RasterBinding& binding = programs.RayCompute.Bindings[count - RENDERER_SLOTS + i];
            CHECK(binding.Binding == expected[i]);
            CHECK(binding.Visibility == rhi::RasterVisibility::Compute);
        }
        CHECK(programs.RayCompute.Bindings[count - 1].Kind == rhi::RasterBindingKind::StorageRead);
        CHECK(programs.RayCompute.Bindings[count - 1].MinSize == LUDUS_GPU_PREVIEW_VECTOR_BYTES);
    }
    // A provider cooked before half-planes or planar masks keeps serving the earlier shapes, and says that it cannot
    // serve the later ones.
    for (const uint32 added : {0U,
                               format::SCENE_RESOURCE_HALF_PLANE_QUERIES,
                               format::SCENE_RESOURCE_HALF_PLANE_QUERIES | format::SCENE_RESOURCE_PLANAR_MASK_QUERIES,
                               format::SCENE_RESOURCE_HALF_PLANE_QUERIES | format::SCENE_RESOURCE_PLANAR_MASK_QUERIES |
                                   format::SCENE_RESOURCE_CONTOUR_QUERIES})
    {
        const uint32 bits = format::SCENE_RESOURCE_ANALYTIC_QUERIES | added;
        renderer::RenderGraphPackage analytic;
        const Array<uint8> analyticBytes = MakeRayPackageBytes(format::StageRole::SceneRayCompute, bits);
        REQUIRE(analytic.Decode({analyticBytes.GetData(), analyticBytes.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = analytic.GetPrograms({}, {});
        CHECK(programs.HasAnalyticQueries == true);
        CHECK(programs.HasHalfPlaneQueries == ((added & format::SCENE_RESOURCE_HALF_PLANE_QUERIES) != 0));
        CHECK(programs.HasPlanarMaskQueries == ((added & format::SCENE_RESOURCE_PLANAR_MASK_QUERIES) != 0));
        CHECK(programs.HasContourQueries == ((added & format::SCENE_RESOURCE_CONTOUR_QUERIES) != 0));
    }
    // Earlier generations never carry the World-feature bits.
    PackageOptions earlier;
    earlier.Version = format::DEFERRED_SURFACE_CHART_GBUFFER_PACKAGE_VERSION;
    CHECK(DecodeBytes(MakeRayPackageBytes(format::StageRole::SceneRayCompute,
                                          format::SCENE_RESOURCE_ATMOSPHERE_SKY,
                                          earlier)) == renderer::RenderGraphPackageStatus::Malformed);
    CHECK(DecodeBytes(MakeRayPackageBytes(format::StageRole::SceneRayCompute,
                                          format::SCENE_RESOURCE_AERIAL_PERSPECTIVE,
                                          earlier)) == renderer::RenderGraphPackageStatus::Malformed);
}

TEST_CASE("deferred runtime roles are complete per target and require the mesh-light binding version",
          "[render-graph][deferred]")
{
    constexpr usize SUPPORT_COUNT = format::FORWARD_STAGE_ROLE_COUNT + 1 + format::DEFERRED_STAGE_ROLE_COUNT + 1;
    const StaticArray<format::StageRole, SUPPORT_COUNT> roles{{format::StageRole::ForwardVertex,
                                                               format::StageRole::ClusteredForwardFragment,
                                                               format::StageRole::ForwardShadow,
                                                               format::StageRole::LightingVertex,
                                                               format::StageRole::LightingFragment,
                                                               format::StageRole::LightingShadow,
                                                               format::StageRole::ForwardDepth,
                                                               format::StageRole::DeferredGBufferFragment,
                                                               format::StageRole::DeferredLightingVertex,
                                                               format::StageRole::DeferredLightingFragment,
                                                               format::StageRole::DeferredDepthCopyFragment,
                                                               format::StageRole::DeferredOpaqueGBufferFragment}};
    // The package version and the omitted stage role are distinct quantities.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters)
    const auto makeDeferred = [&](uint32 version,
                                  uint32 omittedRole,
                                  format::ShaderTarget target = format::ShaderTarget::Wgsl,
                                  format::StageRole blockRole = format::StageRole::DeferredLightingFragment,
                                  bool shouldWriteOpaqueGBuffer = true,
                                  bool shouldWriteProbeGBuffer = false,
                                  bool shouldWriteChartGBuffer = false) {
        // NOLINTEND(bugprone-easily-swappable-parameters)
        // Packages before the opaque G-buffer version are cooked without its role.
        const bool hasOpaqueGBuffer =
            shouldWriteOpaqueGBuffer == true && version >= format::OPAQUE_GBUFFER_PACKAGE_VERSION;
        const uint32 omittedCount = (omittedRole == format::ABSENT ? 0 : 1) + (hasOpaqueGBuffer == true ? 0 : 1);
        const uint32 probeCount = (shouldWriteProbeGBuffer == true ? 1 : 0) + (shouldWriteChartGBuffer == true ? 1 : 0);
        PackageWriter writer;
        PackageOptions options;
        options.Version = version;
        WritePlan(writer, options, static_cast<uint32>(SUPPORT_COUNT + 2 + probeCount - omittedCount));
        WriteStage(writer, format::StageRole::ColorVertex, target, VERTEX_TEXT, "VertexMain");
        WriteStage(writer, format::StageRole::ColorFragment, target, FRAGMENT_TEXT, "FragmentMain");
        // The optional baked-lighting G-buffer roles follow the required ones.
        constexpr usize BAKED_ROLE_COUNT = 2;
        StaticArray<format::StageRole, SUPPORT_COUNT + BAKED_ROLE_COUNT> writtenRoles{};
        for (usize index = 0; index < SUPPORT_COUNT; ++index)
        {
            writtenRoles[index] = roles[index];
        }
        writtenRoles[SUPPORT_COUNT] = format::StageRole::DeferredProbeGBufferFragment;
        writtenRoles[SUPPORT_COUNT + 1] = format::StageRole::DeferredSurfaceChartGBufferFragment;
        for (const format::StageRole role : writtenRoles)
        {
            if (static_cast<uint32>(role) == omittedRole ||
                (role == format::StageRole::DeferredOpaqueGBufferFragment && hasOpaqueGBuffer == false) ||
                (role == format::StageRole::DeferredProbeGBufferFragment && shouldWriteProbeGBuffer == false) ||
                (role == format::StageRole::DeferredSurfaceChartGBufferFragment && shouldWriteChartGBuffer == false))
            {
                continue;
            }
            const bool isGeometry = role == format::StageRole::ForwardVertex;
            const bool isFullscreen =
                role == format::StageRole::LightingVertex || role == format::StageRole::DeferredLightingVertex;
            const uint32 inputCount = isGeometry == true     ? static_cast<uint32>(format::FORWARD_INPUT_COUNT)
                                      : isFullscreen == true ? 1
                                                             : 0;
            constexpr std::string_view ENTRY = "Main";
            writer.WriteWord(static_cast<uint32>(role));
            writer.WriteWord(static_cast<uint32>(target));
            writer.WriteWord(inputCount);
            writer.WriteWord(static_cast<uint32>(ENTRY.size()));
            writer.WriteWord(static_cast<uint32>(FRAGMENT_TEXT.size()));
            const bool hasViewBlock = target == format::ShaderTarget::GlslEs && role == blockRole;
            writer.WriteWord(hasViewBlock == true ? 1 : 0);
            for (uint32 input = 0; input < inputCount; ++input)
            {
                const format::InputFormat shape = isFullscreen == true         ? format::InputFormat::Float4
                                                  : (input == 0 || input == 7) ? format::InputFormat::Float3
                                                  : (input == 6 || input == 13 || input == 15)
                                                      ? format::InputFormat::Float2
                                                      : format::InputFormat::Float4;
                writer.WriteWord(input);
                writer.WriteWord(static_cast<uint32>(shape));
            }
            if (hasViewBlock == true)
            {
                constexpr std::string_view VIEW_BLOCK = "deferred_view";
                writer.WriteWord(15);
                writer.WriteWord(static_cast<uint32>(VIEW_BLOCK.size()));
                writer.WritePadded(VIEW_BLOCK);
            }
            writer.WriteWord(0); // No combined sampler names in this declaration-only fixture.
            writer.WritePadded(ENTRY);
            writer.WritePadded(FRAGMENT_TEXT);
        }
        writer.WriteSceneResources(version);
        writer.WriteWord(static_cast<uint32>(options.PassName.size()));
        writer.WritePadded(options.PassName);
        return Move(writer.Bytes);
    };
    for (const uint32 version : {format::CLUSTERED_FORWARD_PACKAGE_VERSION,
                                 format::CLUSTERED_DEFERRED_PACKAGE_VERSION,
                                 format::LTC_TABLE_PACKAGE_VERSION,
                                 format::RASTER_MESH_LIGHT_PACKAGE_VERSION,
                                 // Polygon records without the bounding-sphere header word.
                                 format::RASTER_MESH_LIGHT_POLYGON_PACKAGE_VERSION,
                                 format::RASTER_TONE_MAPPING_PACKAGE_VERSION,
                                 // Bounded records without the opaque G-buffer role.
                                 format::RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION,
                                 format::SCENE_WORK_ITEMS_PACKAGE_VERSION,
                                 format::PACKAGE_VERSION})
    {
        const Array<uint8> bytes = makeDeferred(version, format::ABSENT);
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        REQUIRE(package.Get() != nullptr);
        const bool isSupported = version >= format::RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION;
        REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) ==
                (isSupported == true ? renderer::RenderGraphPackageStatus::Ready
                                     : renderer::RenderGraphPackageStatus::UnsupportedVersion));
        if (isSupported == true)
        {
            const renderer::RenderGraphPrograms programs = package->GetPrograms({}, {});
            CHECK(programs.HasDirectionalNearCascades == (version >= format::DIRECTIONAL_NEAR_PACKAGE_VERSION));
            CHECK(programs.HasPointShadowFaceRefinement == false);
            CHECK(programs.HasTerrainLayers == (version >= format::TERRAIN_LAYER_PACKAGE_VERSION));
            // Version 30 packages draw every material through the masked G-buffer fragment.
            const bool hasOpaqueGBuffer = version >= format::OPAQUE_GBUFFER_PACKAGE_VERSION;
            CHECK(programs.DeferredOpaqueGBufferFragment.Artifact.Wgsl.empty() == (hasOpaqueGBuffer == false));
            if (hasOpaqueGBuffer == true)
            {
                CHECK(programs.DeferredOpaqueGBufferFragment.Bindings.GetSize() == 11);
            }
        }
        if (version == format::PACKAGE_VERSION)
        {
            const renderer::RenderGraphPrograms programs = package->GetPrograms({}, {});
            CHECK(programs.HasClusteredDeferred == true);
            CHECK(programs.HasClusteredForward == true);
            CHECK(programs.DeferredLightingVertex.Inputs.GetSize() == 1);
            CHECK(programs.DeferredGBufferFragment.Bindings.GetSize() == 11);
            CHECK(programs.DeferredLightingFragment.Bindings.GetSize() == 16);
            CHECK(programs.DeferredDepthCopyFragment.Bindings[0].Kind == rhi::RasterBindingKind::TextureDepth2D);
        }
    }
    {
        const Array<uint8> bytes = makeDeferred(format::PACKAGE_VERSION, format::ABSENT, format::ShaderTarget::GlslEs);
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        REQUIRE(package.Get() != nullptr);
        REQUIRE(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = package->GetPrograms({}, {});
        CHECK(programs.DeferredLightingFragment.UniformBlocks[15] == "deferred_view");
    }
    {
        // A current deferred package must carry the opaque G-buffer role, and an earlier one must not.
        const Array<uint8> missing = makeDeferred(format::PACKAGE_VERSION,
                                                  format::ABSENT,
                                                  format::ShaderTarget::Wgsl,
                                                  format::StageRole::DeferredLightingFragment,
                                                  false);
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        REQUIRE(package.Get() != nullptr);
        CHECK(package->Decode({missing.GetData(), missing.GetSize()}) == renderer::RenderGraphPackageStatus::Malformed);
        // Version 30 cannot name the opaque role. Use the same pass record width before relabelling.
        Array<uint8> early = makeDeferred(format::WORLD_FEATURE_PACKAGE_VERSION, format::ABSENT);
        constexpr usize VERSION_BYTE = sizeof(uint32);
        early[VERSION_BYTE] = static_cast<uint8>(format::RASTER_MESH_LIGHT_BOUND_PACKAGE_VERSION);
        CHECK(package->Decode({early.GetData(), early.GetSize()}) ==
              renderer::RenderGraphPackageStatus::UnsupportedVersion);
    }
    {
        const Array<uint8> bytes = makeDeferred(format::PACKAGE_VERSION,
                                                format::ABSENT,
                                                format::ShaderTarget::GlslEs,
                                                format::StageRole::ClusteredForwardFragment);
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        REQUIRE(package.Get() != nullptr);
        // Earlier role layouts retain their eight-slot uniform-name bounds.
        CHECK(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Malformed);
    }
    {
        // A deferred pass with Baked Lighting connected carries the probe G-buffer; others leave it empty.
        const Array<uint8> realtime = makeDeferred(format::PACKAGE_VERSION, format::ABSENT);
        const Array<uint8> baked = makeDeferred(format::PACKAGE_VERSION,
                                                format::ABSENT,
                                                format::ShaderTarget::Wgsl,
                                                format::StageRole::DeferredLightingFragment,
                                                true,
                                                true);
        renderer::RenderGraphPackage* realtimeOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> realtimePackage{realtimeOrNull};
        REQUIRE(realtimePackage.Get() != nullptr);
        REQUIRE(realtimePackage->Decode({realtime.GetData(), realtime.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        CHECK(realtimePackage->GetPrograms({}, {}).DeferredProbeGBufferFragment.Artifact.Wgsl.empty() == true);
        renderer::RenderGraphPackage* bakedOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{bakedOrNull};
        REQUIRE(package.Get() != nullptr);
        REQUIRE(package->Decode({baked.GetData(), baked.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = package->GetPrograms({}, {});
        CHECK(programs.DeferredProbeGBufferFragment.Artifact.Wgsl.empty() == false);
        CHECK(programs.DeferredProbeGBufferFragment.Bindings.GetSize() == 11);
        // Packages before format::DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION cannot name the probe role.
        Array<uint8> early = makeDeferred(format::WORLD_FEATURE_PACKAGE_VERSION,
                                          format::ABSENT,
                                          format::ShaderTarget::Wgsl,
                                          format::StageRole::DeferredLightingFragment,
                                          true,
                                          true);
        constexpr usize VERSION_BYTE = sizeof(uint32);
        early[VERSION_BYTE] = static_cast<uint8>(format::RECIPE_KEY_PACKAGE_VERSION);
        renderer::RenderGraphPackage* earlyOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> earlyPackage{earlyOrNull};
        REQUIRE(earlyPackage.Get() != nullptr);
        CHECK(earlyPackage->Decode({early.GetData(), early.GetSize()}) ==
              renderer::RenderGraphPackageStatus::UnsupportedVersion);
    }
    {
        // The surface-chart G-buffer accompanies the probe G-buffer in packages that connect Baked Lighting.
        const Array<uint8> baked = makeDeferred(format::PACKAGE_VERSION,
                                                format::ABSENT,
                                                format::ShaderTarget::Wgsl,
                                                format::StageRole::DeferredLightingFragment,
                                                true,
                                                true,
                                                true);
        renderer::RenderGraphPackage* bakedOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{bakedOrNull};
        REQUIRE(package.Get() != nullptr);
        REQUIRE(package->Decode({baked.GetData(), baked.GetSize()}) == renderer::RenderGraphPackageStatus::Ready);
        const renderer::RenderGraphPrograms programs = package->GetPrograms({}, {});
        CHECK(programs.DeferredSurfaceChartGBufferFragment.Artifact.Wgsl.empty() == false);
        CHECK(programs.DeferredSurfaceChartGBufferFragment.Artifact.Stage == rhi::ShaderStage::Fragment);
        // The chart G-buffer keeps the clustered material bindings; the resolve's sixteen are unchanged.
        CHECK(programs.DeferredSurfaceChartGBufferFragment.Bindings.GetSize() ==
              programs.DeferredGBufferFragment.Bindings.GetSize());
        CHECK(programs.DeferredLightingFragment.Bindings.GetSize() == renderer::DEFERRED_BINDING_COUNT);
        CHECK(programs.DeferredProbeGBufferFragment.Artifact.Wgsl.empty() == false);
        // Packages before format::DEFERRED_SURFACE_CHART_GBUFFER_PACKAGE_VERSION cannot name the chart role.
        Array<uint8> early = makeDeferred(format::WORLD_FEATURE_PACKAGE_VERSION,
                                          format::ABSENT,
                                          format::ShaderTarget::Wgsl,
                                          format::StageRole::DeferredLightingFragment,
                                          true,
                                          true,
                                          true);
        constexpr usize VERSION_BYTE = sizeof(uint32);
        early[VERSION_BYTE] = static_cast<uint8>(format::DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION);
        renderer::RenderGraphPackage* earlyOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> earlyPackage{earlyOrNull};
        REQUIRE(earlyPackage.Get() != nullptr);
        CHECK(earlyPackage->Decode({early.GetData(), early.GetSize()}) ==
              renderer::RenderGraphPackageStatus::UnsupportedVersion);
        // Version 36 packages carrying only the probe G-buffer stay accepted.
        Array<uint8> probeOnly = makeDeferred(format::DEFERRED_PROBE_GBUFFER_PACKAGE_VERSION,
                                              format::ABSENT,
                                              format::ShaderTarget::Wgsl,
                                              format::StageRole::DeferredLightingFragment,
                                              true,
                                              true);
        renderer::RenderGraphPackage* probeOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> probePackage{probeOrNull};
        REQUIRE(probePackage.Get() != nullptr);
        REQUIRE(probePackage->Decode({probeOnly.GetData(), probeOnly.GetSize()}) ==
                renderer::RenderGraphPackageStatus::Ready);
        CHECK(probePackage->GetPrograms({}, {}).DeferredSurfaceChartGBufferFragment.Artifact.Wgsl.empty() == true);
    }
    for (usize role = format::DEFERRED_STAGE_ROLE_FIRST; role <= format::DEFERRED_OPAQUE_GBUFFER_STAGE_ROLE; ++role)
    {
        const Array<uint8> bytes = makeDeferred(format::PACKAGE_VERSION, static_cast<uint32>(role));
        renderer::RenderGraphPackage* allocationOrNull = new (std::nothrow) renderer::RenderGraphPackage;
        core::UniquePtr<renderer::RenderGraphPackage> package{allocationOrNull};
        REQUIRE(package.Get() != nullptr);
        CHECK(package->Decode({bytes.GetData(), bytes.GetSize()}) == renderer::RenderGraphPackageStatus::Malformed);
    }
}
