#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "internal/terrain_device_status.h"
#include "renderer_terrain_static_slots.h"

#include <cstring>

// T2 static terrain adapter (docs/modules/graphics/terrain.md#draw-a-static-revision). A new revision or view is
// a candidate until Poll finds every resource it needs Ready, including the binding sets built for it, so a
// pending or failed load or view update keeps the last drawable state (AGENTS.md "Pending preparation must retain
// the last drawable view"). Browser backends create every object asynchronously, and the RHI rejects a pipeline
// or binding set whose dependencies are still Pending; Poll therefore creates each dependent object a frame later.
namespace ludus::graphics::terrain
{
using namespace foundation;
namespace content_terrain = content::terrain;
namespace slots = ludus::shaders::renderer_terrain_static::slots;
namespace locations = ludus::shaders::renderer_terrain_static::locations;
using internal::DestroyHandle;
using internal::GetBytes;
using internal::IsAccepted;
using internal::ToTerrainStatus;
namespace internal
{
TerrainRenderStatus ToTerrainStatus(rhi::RasterStatus status) noexcept
{
    using Status = rhi::RasterStatus;
    switch (status)
    {
        case Status::Ready:
        case Status::Pending:
            return TerrainRenderStatus::Success;
        case Status::NotReady:
            return TerrainRenderStatus::NotReady;
        case Status::Unsupported:
            return TerrainRenderStatus::Unsupported;
        case Status::InvalidDescription:
            return TerrainRenderStatus::InvalidArgument;
        case Status::CapacityExceeded:
        case Status::IdentityExhausted:
            return TerrainRenderStatus::CapacityExceeded;
        case Status::OutOfMemory:
            return TerrainRenderStatus::AllocationFailed;
        case Status::DeviceLost:
            return TerrainRenderStatus::DeviceLost;
        case Status::Failed:
        case Status::InvalidHandle:
        case Status::InvalidState:
            return TerrainRenderStatus::DeviceFailure;
    }
    return TerrainRenderStatus::DeviceFailure;
}
} // namespace internal
namespace
{
using Status = rhi::RasterStatus;
constexpr usize CHANNELS = content_terrain::TERRAIN_PATCH_MATERIAL_CHANNELS;
constexpr uint32 NO_MATERIAL = ~uint32{0};
constexpr uint32 NO_GROUP = ~uint32{0};
/// Largest page-relative first vertex an indirect command can hold.
constexpr uint32 MAX_BASE_VERTEX = ~uint32{0} >> 1;
constexpr usize ATTRIBUTE_COUNT = 4;
constexpr usize EXPECTED_BINDING_COUNT = 7;
constexpr usize MATRIX_FLOATS = 16;
constexpr usize VECTOR_FLOATS = 4;
/// AnchorToClip, SunDirection, SunColor, AmbientColor and GridAnchorAnchor, as renderer_terrain_static.lusl declares.
constexpr usize VIEW_VECTORS = 4;
constexpr usize VIEW_FLOATS = MATRIX_FLOATS + VIEW_VECTORS * VECTOR_FLOATS;
constexpr usize INDICES_PER_TRIANGLE = 3;
constexpr usize VIEW_BYTES = VIEW_FLOATS * sizeof(float32);
constexpr usize PALETTE_BYTES = VECTOR_FLOATS * sizeof(float32);
constexpr usize FALLBACK_TEXEL_BYTES = 4;
constexpr uint8 FALLBACK_TEXEL_VALUE = 255;
/// Shaders and layout the pipeline waits for.
constexpr usize PIPELINE_DEPENDENCY_COUNT = 3;
/// Pipeline, sampler and fallback view that must be Ready before a revision can publish.
constexpr usize CREATED_OBJECT_COUNT = 3;

/// A status that a later poll may turn Ready.
[[nodiscard]] bool IsPending(Status status) noexcept
{
    return status == Status::Pending || status == Status::NotReady;
}

/// The recipe's expected binding kinds, by generated slot.
struct ExpectedBinding final
{
    uint32 Binding = 0;
    rhi::RasterBindingKind Kind = rhi::RasterBindingKind::UniformBuffer;
};
constexpr StaticArray<ExpectedBinding, EXPECTED_BINDING_COUNT> EXPECTED_BINDINGS{{
    {slots::VIEW, rhi::RasterBindingKind::UniformBuffer},
    {slots::PALETTE, rhi::RasterBindingKind::UniformBuffer},
    {slots::CHANNEL0, rhi::RasterBindingKind::Texture2D},
    {slots::CHANNEL1, rhi::RasterBindingKind::Texture2D},
    {slots::CHANNEL2, rhi::RasterBindingKind::Texture2D},
    {slots::CHANNEL3, rhi::RasterBindingKind::Texture2D},
    {slots::MATERIAL_SAMPLER, rhi::RasterBindingKind::Sampler},
}};
constexpr StaticArray<uint32, CHANNELS> CHANNEL_SLOTS{slots::CHANNEL0,
                                                      slots::CHANNEL1,
                                                      slots::CHANNEL2,
                                                      slots::CHANNEL3};

/// Merge both stages' reflected bindings into one layout, requiring exactly the recipe's slot table.
[[nodiscard]] bool TryMergeBindings(const rhi::RasterShaderDescription& vertex,
                                    const rhi::RasterShaderDescription& fragment,
                                    StaticArray<rhi::RasterBinding, rhi::RASTER_BINDING_COUNT>& outBindings,
                                    usize& outCount) noexcept
{
    // Default member initializers give every element a valid kind and visibility.
    StaticArray<rhi::RasterBinding, rhi::RASTER_BINDING_COUNT> merged;
    StaticArray<bool, rhi::RASTER_BINDING_COUNT> isPresent{};
    const StaticArray<const rhi::RasterShaderDescription*, 2> stages{&vertex, &fragment};
    for (const rhi::RasterShaderDescription* stage : stages)
    {
        for (const rhi::RasterBinding& binding : stage->Bindings)
        {
            if (binding.Binding >= rhi::RASTER_BINDING_COUNT)
            {
                return false;
            }
            rhi::RasterBinding& entry = merged[binding.Binding];
            if (isPresent[binding.Binding] == false)
            {
                entry = binding;
                isPresent[binding.Binding] = true;
                continue;
            }
            if (entry.Kind != binding.Kind || entry.Count != binding.Count)
            {
                return false;
            }
            entry.MinSize = math::Max(entry.MinSize, binding.MinSize);
            entry.Visibility = static_cast<rhi::RasterVisibility>(static_cast<uint8>(entry.Visibility) |
                                                                  static_cast<uint8>(binding.Visibility));
        }
    }
    usize count = 0;
    for (usize slot = 0; slot < rhi::RASTER_BINDING_COUNT; ++slot)
    {
        count += isPresent[slot] == true ? 1 : 0;
    }
    if (count != EXPECTED_BINDING_COUNT)
    {
        return false;
    }
    for (const ExpectedBinding& expected : EXPECTED_BINDINGS)
    {
        if (expected.Binding >= rhi::RASTER_BINDING_COUNT || isPresent[expected.Binding] == false ||
            merged[expected.Binding].Kind != expected.Kind || merged[expected.Binding].Count != 1)
        {
            return false;
        }
    }
    if (merged[slots::VIEW].MinSize > VIEW_BYTES || merged[slots::PALETTE].MinSize > PALETTE_BYTES)
    {
        return false;
    }
    StaticArray<rhi::RasterBinding, rhi::RASTER_BINDING_COUNT> packed;
    usize index = 0;
    for (usize slot = 0; slot < rhi::RASTER_BINDING_COUNT; ++slot)
    {
        if (isPresent[slot] == true)
        {
            packed[index] = merged[slot];
            ++index;
        }
    }
    outBindings = packed;
    outCount = count;
    return true;
}

[[nodiscard]] bool
HasInput(const rhi::RasterShaderDescription& vertex, uint32 location, rhi::RasterVertexFormat format) noexcept
{
    for (const rhi::RasterShaderInput& input : vertex.Inputs)
    {
        if (input.Location == location)
        {
            return input.Format == format;
        }
    }
    return false;
}

[[nodiscard]] bool IsSamePalette(const content_terrain::TerrainPatchPalette& first,
                                 const content_terrain::TerrainPatchPalette& second) noexcept
{
    if (first.Count != second.Count)
    {
        return false;
    }
    for (usize channel = 0; channel < first.Count; ++channel)
    {
        if (first.MaterialIds[channel] != second.MaterialIds[channel])
        {
            return false;
        }
    }
    return true;
}

// Thanks to Stephane Etienne, Large Scale Terrain Rendering in Call of Duty, SIGGRAPH 2023, slide 56
// (https://advances.realtimerendering.com/s2023/index.html). His index and colour samples stay paired.
// Here every nonzero weight must refer to a material in this patch, never the white fallback.
[[nodiscard]] bool HasUnusedChannelWeight(BorrowedView<const content_terrain::TerrainMaterialWeights> weights,
                                          usize activeChannels) noexcept
{
    if (activeChannels == CHANNELS)
    {
        return false;
    }
    for (const content_terrain::TerrainMaterialWeights& sample : weights)
    {
        for (usize channel = activeChannels; channel < CHANNELS; ++channel)
        {
            if (sample.Channels[channel] != 0)
            {
                return true;
            }
        }
    }
    return false;
}

[[nodiscard]] uint32 FindMaterial(BorrowedView<const TerrainMaterialTexture> materials, uint16 materialId) noexcept
{
    for (usize index = 0; index < materials.GetSize(); ++index)
    {
        if (materials[index].MaterialId == materialId)
        {
            return static_cast<uint32>(index);
        }
    }
    return NO_MATERIAL;
}

[[nodiscard]] TerrainRenderStatus ValidateMaterials(BorrowedView<const TerrainMaterialTexture> materials) noexcept
{
    if (materials.IsValid() == false || materials.IsEmpty() == true)
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    if (materials.GetSize() > MAX_TERRAIN_RENDER_MATERIALS)
    {
        return TerrainRenderStatus::CapacityExceeded;
    }
    for (usize index = 0; index < materials.GetSize(); ++index)
    {
        const TerrainMaterialTexture& material = materials[index];
        if (material.MaterialId == content_terrain::TERRAIN_MATERIAL_NONE ||
            math::IsFinite(material.RepeatMetres) == false || material.RepeatMetres <= 0 ||
            FindMaterial(materials, material.MaterialId) != index)
        {
            return TerrainRenderStatus::InvalidArgument;
        }
    }
    return TerrainRenderStatus::Success;
}
/// Most patches one indirect draw may hold, or zero when the device cannot offset indirect draws.
[[nodiscard]] uint32 GetMaximumCommands(rhi::DeviceHandle device) noexcept
{
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready || info.Enabled.IndirectRendering == false ||
        info.Profile.Indirect.HasDrawOffsets == false)
    {
        return 0;
    }
    return info.Profile.Indirect.MaxCommandsPerDraw;
}
} // namespace

TerrainStaticRenderer::~TerrainStaticRenderer() noexcept
{
    LUDUS_ASSERT(mState.IsCreated == false && mState.Published.Draws.IsEmpty() == true &&
                 mState.Candidate.Draws.IsEmpty() == true);
}

TerrainStaticRenderer::TerrainStaticRenderer(TerrainStaticRenderer&& other) noexcept : mState(Move(other.mState))
{
    other.mState = {};
}

TerrainStaticRenderer& TerrainStaticRenderer::operator=(TerrainStaticRenderer&& other) noexcept
{
    LUDUS_ASSERT(mState.IsCreated == false && mState.Published.Draws.IsEmpty() == true &&
                 mState.Candidate.Draws.IsEmpty() == true);
    if (this != &other)
    {
        mState = Move(other.mState);
        other.mState = {};
    }
    return *this;
}

TerrainRenderStatus TerrainStaticRenderer::TryCreate(rhi::DeviceHandle device,
                                                     const TerrainStaticRendererDescription& description) noexcept
{
    if (mState.IsCreated == true)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    rhi::RasterCapabilities capabilities;
    const Status capabilityStatus = rhi::GetRasterCapabilities(device, capabilities);
    if (capabilityStatus != Status::Ready)
    {
        return ToTerrainStatus(capabilityStatus);
    }
    rhi::FormatCapabilities albedo;
    if (capabilities.DrawsPerFrame == 0 || capabilities.MaxVertexAttributes < ATTRIBUTE_COUNT ||
        rhi::GetFormatCapabilities(device, rhi::RasterFormat::Rgba8Unorm, albedo) != Status::Ready ||
        albedo.Uses.Sampled == false || albedo.Uses.Filterable == false)
    {
        return TerrainRenderStatus::Unsupported;
    }
    StaticArray<rhi::RasterBinding, rhi::RASTER_BINDING_COUNT> bindings;
    usize bindingCount = 0;
    if (HasInput(description.VertexShader, locations::INPUT_POSITION_ANCHOR, rhi::RasterVertexFormat::Float3) ==
            false ||
        HasInput(description.VertexShader, locations::INPUT_NORMAL_WORLD, rhi::RasterVertexFormat::Float3) == false ||
        HasInput(description.VertexShader, locations::INPUT_MATERIAL_METRES, rhi::RasterVertexFormat::Float2) ==
            false ||
        HasInput(description.VertexShader, locations::INPUT_WEIGHTS, rhi::RasterVertexFormat::Float4) == false ||
        description.VertexShader.Inputs.GetSize() != ATTRIBUTE_COUNT ||
        TryMergeBindings(description.VertexShader, description.FragmentShader, bindings, bindingCount) == false)
    {
        return TerrainRenderStatus::InvalidArgument;
    }

    TerrainStaticRenderer candidate;
    State& state = candidate.mState;
    state.IsCreated = true;
    state.Target = description.Target;
    state.DepthCompare = description.DepthCompare;
    state.MaximumCommands = GetMaximumCommands(device);
    const auto fail = [&](TerrainRenderStatus status) noexcept {
        candidate.Destroy(device);
        return status;
    };
    Status status = rhi::CreateRasterShader(device, description.VertexShader, state.VertexShader);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    status = rhi::CreateRasterShader(device, description.FragmentShader, state.FragmentShader);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    status = rhi::CreateBindingLayout(device, {bindings.GetData(), bindingCount}, state.Layout);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    rhi::SamplerDescription sampler;
    sampler.Filter = rhi::RasterFilter::Linear;
    sampler.U = rhi::RasterAddress::Repeat;
    sampler.V = rhi::RasterAddress::Repeat;
    sampler.MipFilter = rhi::RasterMipFilter::Linear;
    status = rhi::CreateSampler(device, sampler, state.Sampler);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    // Unused palette channels have zero weight; a white 1x1 texture keeps every binding populated.
    const StaticArray<uint8, FALLBACK_TEXEL_BYTES> white{FALLBACK_TEXEL_VALUE,
                                                         FALLBACK_TEXEL_VALUE,
                                                         FALLBACK_TEXEL_VALUE,
                                                         FALLBACK_TEXEL_VALUE};
    status = rhi::CreateTexture(device,
                                {1, 1, rhi::RasterFormat::Rgba8Unorm},
                                {{white.GetData(), white.GetSize()}, FALLBACK_TEXEL_BYTES},
                                state.FallbackTexture);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    // The pipeline and fallback view depend on objects that may still be Pending; Poll creates them.
    const TerrainRenderStatus creation = candidate.pollCreation(device);
    if (creation != TerrainRenderStatus::Success && creation != TerrainRenderStatus::NotReady)
    {
        return fail(creation);
    }
    *this = Move(candidate);
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::pollCreation(rhi::DeviceHandle device) noexcept
{
    State& state = mState;
    if (state.HasPipeline == false)
    {
        const StaticArray<Status, PIPELINE_DEPENDENCY_COUNT> dependencies{rhi::GetStatus(device, state.VertexShader),
                                                                          rhi::GetStatus(device, state.FragmentShader),
                                                                          rhi::GetStatus(device, state.Layout)};
        for (const Status dependency : dependencies)
        {
            if (dependency != Status::Ready)
            {
                return IsPending(dependency) == true ? TerrainRenderStatus::NotReady : ToTerrainStatus(dependency);
            }
        }
        const StaticArray<rhi::RasterVertexStream, 1> streams{{{TERRAIN_VERTEX_STRIDE_BYTES, false}}};
        const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{{
            {locations::INPUT_POSITION_ANCHOR, 0, TERRAIN_VERTEX_POSITION_OFFSET, rhi::RasterVertexFormat::Float3},
            {locations::INPUT_NORMAL_WORLD, 0, TERRAIN_VERTEX_NORMAL_OFFSET, rhi::RasterVertexFormat::Float3},
            {locations::INPUT_MATERIAL_METRES, 0, TERRAIN_VERTEX_MATERIAL_OFFSET, rhi::RasterVertexFormat::Float2},
            {locations::INPUT_WEIGHTS, 0, TERRAIN_VERTEX_WEIGHTS_OFFSET, rhi::RasterVertexFormat::Float4},
        }};
        rhi::RasterPipelineDescription pipeline;
        pipeline.Vertex = state.VertexShader;
        pipeline.Fragment = state.FragmentShader;
        pipeline.Layout = state.Layout;
        pipeline.Streams = {streams.GetData(), streams.GetSize()};
        pipeline.Attributes = {attributes.GetData(), attributes.GetSize()};
        pipeline.Depth = true;
        pipeline.DepthWrite = true;
        pipeline.DepthCompare = state.DepthCompare;
        pipeline.Target = state.Target;
        const Status status = rhi::CreateRasterPipeline(device, pipeline, state.Pipeline);
        if (IsAccepted(status) == false)
        {
            return ToTerrainStatus(status);
        }
        state.HasPipeline = true;
    }
    if (state.HasFallbackView == false)
    {
        const Status texture = rhi::GetStatus(device, state.FallbackTexture);
        if (texture != Status::Ready)
        {
            return IsPending(texture) == true ? TerrainRenderStatus::NotReady : ToTerrainStatus(texture);
        }
        const Status status = rhi::CreateTextureView(device, state.FallbackTexture, state.FallbackView);
        if (IsAccepted(status) == false)
        {
            return ToTerrainStatus(status);
        }
        state.HasFallbackView = true;
    }
    const StaticArray<Status, CREATED_OBJECT_COUNT> objects{rhi::GetStatus(device, state.Pipeline),
                                                            rhi::GetStatus(device, state.Sampler),
                                                            rhi::GetStatus(device, state.FallbackView)};
    for (const Status object : objects)
    {
        if (object != Status::Ready)
        {
            return IsPending(object) == true ? TerrainRenderStatus::NotReady : ToTerrainStatus(object);
        }
    }
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::buildCandidateSets(rhi::DeviceHandle device,
                                                              const Revision& revision,
                                                              rhi::BufferHandle viewUniform) noexcept
{
    State& state = mState;
    if (state.CandidateSets.IsEmpty() == false)
    {
        return TerrainRenderStatus::Success;
    }
    Array<rhi::BindingSetHandle> sets;
    if (sets.TryResize(revision.Palettes.GetSize()) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    for (usize index = 0; index < revision.Palettes.GetSize(); ++index)
    {
        const Palette& palette = revision.Palettes[index];
        StaticArray<rhi::RasterBindingResource, EXPECTED_BINDING_COUNT> resources{};
        resources[0] = { .Binding = slots::VIEW, .Buffer = viewUniform, .Size = VIEW_BYTES };
        resources[1] = { .Binding = slots::PALETTE, .Buffer = palette.Uniform, .Size = PALETTE_BYTES };
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const uint32 material = palette.Materials[channel];
            resources[2 + channel] =
            {
                .Binding = CHANNEL_SLOTS[channel],
                .Texture = material == NO_MATERIAL ? state.FallbackView : revision.Materials[material].Albedo,
            };
        }
        resources[EXPECTED_BINDING_COUNT - 1] = { .Binding = slots::MATERIAL_SAMPLER, .Sampler = state.Sampler };
        const Status status =
            rhi::CreateBindingSet(device, state.Layout, {resources.GetData(), resources.GetSize()}, sets[index]);
        if (IsAccepted(status) == false)
        {
            destroySets(device, sets);
            return ToTerrainStatus(status);
        }
    }
    state.CandidateSets = Move(sets);
    return TerrainRenderStatus::Success;
}

void TerrainStaticRenderer::destroySets(rhi::DeviceHandle device, Array<rhi::BindingSetHandle>& inoutSets) noexcept
{
    for (rhi::BindingSetHandle& set : inoutSets)
    {
        DestroyHandle(device, set);
    }
    inoutSets = {};
}

void TerrainStaticRenderer::destroyRevision(rhi::DeviceHandle device, Revision& inoutRevision) noexcept
{
    for (Palette& palette : inoutRevision.Palettes)
    {
        DestroyHandle(device, palette.Bindings);
        DestroyHandle(device, palette.Uniform);
    }
    for (rhi::BufferHandle& buffer : inoutRevision.PageBuffers)
    {
        DestroyHandle(device, buffer);
    }
    DestroyHandle(device, inoutRevision.Indices);
    destroyCut(device, inoutRevision.Cut);
    inoutRevision = {};
}

namespace
{
bool AreStreamedPagesValid(const TerrainRevisionInput& input, const content_terrain::TerrainManifest& manifest) noexcept
{
    const content_terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    if (input.StreamedPages.IsValid() == false || input.PagePackBytes.IsEmpty() == false ||
        input.ShouldSelectDetail == true || input.StreamedPages.GetSize() > manifest.GetPageRecords().GetSize())
    {
        return false;
    }
    for (usize index = 0; index < input.StreamedPages.GetSize(); ++index)
    {
        const content_terrain::TerrainPage* pageOrNull = input.StreamedPages[index];
        if (pageOrNull == nullptr || pageOrNull->IsEmpty() == true)
        {
            return false;
        }
        const content_terrain::TerrainTileDescription tile = pageOrNull->GetTile().GetDescription();
        int64 column = 0;
        int64 row = 0;
        if (tile.Revision != layout.Revision || tile.Codec.Encoding != layout.Codec.Encoding ||
            tile.Codec.OriginMetres != layout.Codec.OriginMetres ||
            tile.Codec.QuantumMetres != layout.Codec.QuantumMetres ||
            TrySubtract(tile.Address.X, layout.FirstPage.X, column) == false ||
            TrySubtract(tile.Address.Z, layout.FirstPage.Z, row) == false || column < 0 || row < 0 ||
            column >= layout.PagesX || row >= layout.PagesZ)
        {
            return false;
        }
        const usize offset = static_cast<usize>(row) * layout.PagesX + static_cast<usize>(column);
        const content_terrain::TerrainPageRecord& expected = manifest.GetPageRecords()[offset];
        const content_terrain::TerrainPageRecord& record = pageOrNull->GetRecord();
        if (expected.PayloadDigest != record.PayloadDigest || expected.ContentRevision != record.ContentRevision)
        {
            return false;
        }
        for (usize previous = 0; previous < index; ++previous)
        {
            const content_terrain::TerrainTileAddress address = input.StreamedPages[previous]->GetRecord().Address;
            if (address.X == tile.Address.X && address.Z == tile.Address.Z)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace

TerrainRenderStatus TerrainStaticRenderer::TryLoadRevision(rhi::DeviceHandle device,
                                                           const TerrainRevisionInput& input) noexcept
{
    if (mState.IsCreated == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    content_terrain::TerrainManifest manifest;
    if (content_terrain::TryReadTerrainManifest(input.ManifestBytes, manifest) !=
        content_terrain::TerrainCookStatus::Success)
    {
        return TerrainRenderStatus::MalformedPage;
    }
    const content_terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    TerrainPatchGrid grid;
    const TerrainRenderStatus gridStatus = TryGetTerrainPatchGrid(layout, input.Mesh, grid);
    if (gridStatus != TerrainRenderStatus::Success)
    {
        return gridStatus;
    }
    const TerrainRenderStatus materialStatus = ValidateMaterials(input.Materials);
    if (materialStatus != TerrainRenderStatus::Success)
    {
        return materialStatus;
    }
    const bool isStreamed = input.StreamedPages.IsEmpty() == false;
    if (isStreamed == true && AreStreamedPagesValid(input, manifest) == false)
    {
        return TerrainRenderStatus::MalformedPage;
    }
    const usize pageCount = isStreamed == true ? input.StreamedPages.GetSize() : manifest.GetPageRecords().GetSize();
    const usize patchesPerPage = static_cast<usize>(grid.PatchesPerPageAxis) * grid.PatchesPerPageAxis;
    const usize patchCount = pageCount * patchesPerPage;
    usize weightCount = 0;
    if (TryMultiply(patchCount, grid.VerticesPerPatch, weightCount) == false || patchCount > ~uint32{0})
    {
        return TerrainRenderStatus::CapacityExceeded;
    }
    if (input.Palettes.IsEmpty() == true)
    {
        if (input.SampleWeights.IsEmpty() == false)
        {
            return TerrainRenderStatus::PaletteMismatch;
        }
    }
    else if (input.Palettes.IsValid() == false || input.SampleWeights.IsValid() == false ||
             input.Palettes.GetSize() != patchCount || input.SampleWeights.GetSize() != weightCount)
    {
        return TerrainRenderStatus::PaletteMismatch;
    }
    rhi::RasterCapabilities capabilities;
    const Status capabilityStatus = rhi::GetRasterCapabilities(device, capabilities);
    if (capabilityStatus != Status::Ready)
    {
        return ToTerrainStatus(capabilityStatus);
    }

    Revision candidate;
    const auto fail = [&](TerrainRenderStatus status) noexcept {
        destroyRevision(device, candidate);
        return status;
    };
    if (candidate.Materials.TryAddRange(input.Materials) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }

    // Distinct palettes and each patch's palette index, in revision patch order.
    Array<uint32> patchPalettes;
    if (patchPalettes.TryResize(patchCount, 0) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    Array<content_terrain::TerrainPatchPalette> distinct;
    for (usize patch = 0; patch < patchCount; ++patch)
    {
        content_terrain::TerrainPatchPalette palette;
        if (input.Palettes.IsEmpty() == true)
        {
            palette.MaterialIds[0] = input.Materials[0].MaterialId;
            palette.Count = 1;
        }
        else
        {
            palette = input.Palettes[patch];
        }
        if (palette.Count == 0 || palette.Count > CHANNELS)
        {
            return TerrainRenderStatus::PaletteMismatch;
        }
        usize found = distinct.GetSize();
        for (usize index = 0; index < distinct.GetSize(); ++index)
        {
            if (IsSamePalette(distinct[index], palette) == true)
            {
                found = index;
                break;
            }
        }
        if (found == distinct.GetSize())
        {
            if (distinct.GetSize() == MAX_TERRAIN_RENDER_PALETTES)
            {
                return TerrainRenderStatus::CapacityExceeded;
            }
            if (distinct.TryAdd(palette) == false)
            {
                return TerrainRenderStatus::AllocationFailed;
            }
        }
        patchPalettes[patch] = static_cast<uint32>(found);
    }
    if (candidate.Palettes.TryResize(distinct.GetSize()) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    for (usize index = 0; index < distinct.GetSize(); ++index)
    {
        const content_terrain::TerrainPatchPalette& source = distinct[index];
        Palette& palette = candidate.Palettes[index];
        StaticArray<float32, VECTOR_FLOATS> inverseRepeat{1, 1, 1, 1};
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            palette.Materials[channel] = NO_MATERIAL;
            if (channel < source.Count)
            {
                const uint32 material = FindMaterial(input.Materials, source.MaterialIds[channel]);
                if (material == NO_MATERIAL)
                {
                    return fail(TerrainRenderStatus::PaletteMismatch);
                }
                palette.Materials[channel] = material;
                inverseRepeat[channel] = 1 / input.Materials[material].RepeatMetres;
            }
        }
        const Status status = rhi::CreateBuffer(device,
                                                {rhi::BufferRole::Uniform, PALETTE_BYTES},
                                                GetBytes(inverseRepeat.GetData(), PALETTE_BYTES),
                                                palette.Uniform);
        if (IsAccepted(status) == false)
        {
            return fail(ToTerrainStatus(status));
        }
    }

    // Fixed detail keeps its single canonical pattern. Adaptive draws cache the
    // stitch patterns once all patches have been measured from these same vertices.
    Array<uint16>& indices = candidate.FixedIndices;
    Array<TerrainLodPatch> measured;
    if (input.ShouldSelectDetail == true)
    {
        if (measured.TryResize(patchCount) == false)
        {
            return fail(TerrainRenderStatus::AllocationFailed);
        }
    }
    else
    {
        if (input.Holes.IsEmpty() == false)
        {
            return fail(TerrainRenderStatus::InvalidArgument);
        }
        if (indices.TryResize(grid.IndicesPerPatch) == false)
        {
            return fail(TerrainRenderStatus::AllocationFailed);
        }
        const TerrainRenderStatus indexStatus = TryBuildTerrainPatchIndices(input.Mesh.CellsPerPatch, indices.AsView());
        if (indexStatus != TerrainRenderStatus::Success)
        {
            return fail(indexStatus);
        }
    }

    // Prepare each page's patches into one vertex buffer.
    const usize patchBytes = grid.VerticesPerPatch * TERRAIN_VERTEX_STRIDE_BYTES;
    usize pageBytes = 0;
    if (TryMultiply(patchesPerPage, patchBytes, pageBytes) == false || pageBytes > capabilities.MaxBufferSize ||
        patchesPerPage * grid.VerticesPerPatch > static_cast<usize>(MAX_BASE_VERTEX))
    {
        return fail(TerrainRenderStatus::CapacityExceeded);
    }
    // Admit the candidate against the caller's World budget before preparing or uploading any page.
    usize vertexBytes = 0;
    usize fixedIndexBytes = 0;
    usize admittedBytes = 0;
    if (TryMultiply(pageBytes, pageCount, vertexBytes) == false ||
        TryMultiply(grid.IndicesPerPatch, sizeof(uint16), fixedIndexBytes) == false ||
        TryAdd(vertexBytes, input.ShouldSelectDetail == true ? usize{0} : fixedIndexBytes, admittedBytes) == false ||
        (input.MaximumGpuBytes != 0 && admittedBytes > input.MaximumGpuBytes))
    {
        return fail(TerrainRenderStatus::CapacityExceeded);
    }
    if (candidate.PageBuffers.TryResize(pageCount) == false || candidate.Draws.TryResize(patchCount) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    // The current page's draw group per palette.
    Array<uint32> pageGroups;
    if (pageGroups.TryResize(distinct.GetSize(), NO_GROUP) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    Array<TerrainVertex> vertices;
    if (vertices.TryResize(patchesPerPage * grid.VerticesPerPatch) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    float32 maximumError = 0;
    for (usize pageIndex = 0; pageIndex < pageCount; ++pageIndex)
    {
        content_terrain::TerrainPage decoded;
        if (isStreamed == false)
        {
            const content_terrain::TerrainPageRecord& range = manifest.GetPageRecords()[pageIndex];
            const usize packSize = input.PagePackBytes.GetSize();
            if (input.PagePackBytes.IsValid() == false || range.ByteOffset > packSize ||
                range.ByteSize > packSize - range.ByteOffset)
            {
                return fail(TerrainRenderStatus::MalformedPage);
            }
            const BorrowedView<const uint8> bytes{input.PagePackBytes.GetDataOrNull() + range.ByteOffset,
                                                  range.ByteSize};
            if (content_terrain::TryReadTerrainPage(manifest, pageIndex, bytes, decoded) !=
                content_terrain::TerrainCookStatus::Success)
            {
                return fail(TerrainRenderStatus::MalformedPage);
            }
        }
        const content_terrain::TerrainPage& page = isStreamed == true ? *input.StreamedPages[pageIndex] : decoded;
        const content_terrain::TerrainPageRecord& record = page.GetRecord();
        maximumError = math::Max(maximumError, record.MaximumErrorMetres);
        const usize pageColumn = static_cast<usize>(record.Address.X - layout.FirstPage.X);
        const usize pageRow = static_cast<usize>(record.Address.Z - layout.FirstPage.Z);
        for (uint32& group : pageGroups)
        {
            group = NO_GROUP;
        }
        for (uint32 patchRow = 0; patchRow < grid.PatchesPerPageAxis; ++patchRow)
        {
            for (uint32 patchColumn = 0; patchColumn < grid.PatchesPerPageAxis; ++patchColumn)
            {
                const usize revisionPatch =
                    isStreamed == true ? pageIndex * patchesPerPage +
                                             static_cast<usize>(patchRow) * grid.PatchesPerPageAxis + patchColumn
                                       : (pageRow * grid.PatchesPerPageAxis + patchRow) * grid.PatchesX +
                                             pageColumn * grid.PatchesPerPageAxis + patchColumn;
                const usize localPatch = static_cast<usize>(patchRow) * grid.PatchesPerPageAxis + patchColumn;
                BorrowedView<const content_terrain::TerrainMaterialWeights> weights;
                if (input.SampleWeights.IsEmpty() == false)
                {
                    weights = {input.SampleWeights.GetDataOrNull() + revisionPatch * grid.VerticesPerPatch,
                               grid.VerticesPerPatch};
                    if (HasUnusedChannelWeight(weights, input.Palettes[revisionPatch].Count) == true)
                    {
                        return fail(TerrainRenderStatus::PaletteMismatch);
                    }
                }
                const TerrainRenderStatus prepared = TryPrepareTerrainPatchVertices(
                    layout,
                    page,
                    patchColumn,
                    patchRow,
                    input.Mesh,
                    input.Anchor,
                    weights,
                    {vertices.GetData() + localPatch * grid.VerticesPerPatch, grid.VerticesPerPatch});
                if (prepared != TerrainRenderStatus::Success)
                {
                    return fail(prepared);
                }
                const uint32 palette = patchPalettes[revisionPatch];
                if (input.ShouldSelectDetail == true)
                {
                    const TerrainRenderStatus detailStatus = TryMeasureTerrainLodPatch(
                        input.Mesh.CellsPerPatch,
                        {vertices.GetData() + localPatch * grid.VerticesPerPatch, grid.VerticesPerPatch},
                        record.MaximumErrorMetres,
                        measured[revisionPatch]);
                    if (detailStatus != TerrainRenderStatus::Success)
                    {
                        return fail(detailStatus);
                    }
                }
                if (pageGroups[palette] == NO_GROUP)
                {
                    pageGroups[palette] = static_cast<uint32>(candidate.Groups.GetSize());
                    if (candidate.Groups.TryAdd(
                    {
                        .Page = static_cast<uint32>(pageIndex),
                        .Palette = palette,
                    }) == false)
                    {
                        return fail(TerrainRenderStatus::AllocationFailed);
                    }
                }
                candidate.Draws[revisionPatch] =
                {
                    .Group = pageGroups[palette],
                    .FirstVertex = static_cast<uint32>(localPatch * grid.VerticesPerPatch),
                };
            }
        }
        const Status status = rhi::CreateBuffer(device,
                                                {rhi::BufferRole::Vertex, pageBytes},
                                                GetBytes(vertices.GetData(), pageBytes),
                                                candidate.PageBuffers[pageIndex]);
        if (IsAccepted(status) == false)
        {
            return fail(ToTerrainStatus(status));
        }
    }
    BorrowedView<const uint16> patterns = indices.AsView();
    if (input.ShouldSelectDetail == true)
    {
        const TerrainRenderStatus built = candidate.Detail.TryBuild(grid.PatchesX, measured.AsView(), input.Holes);
        if (built != TerrainRenderStatus::Success)
        {
            return fail(built);
        }
        patterns = candidate.Detail.GetIndices();
    }
    usize indexBytes = 0;
    if (TryMultiply(patterns.GetSize(), sizeof(uint16), indexBytes) == false ||
        indexBytes > capabilities.MaxBufferSize ||
        (input.MaximumGpuBytes != 0 && indexBytes > input.MaximumGpuBytes - vertexBytes))
    {
        return fail(TerrainRenderStatus::CapacityExceeded);
    }
    const Status indexStatus = rhi::CreateBuffer(device,
                                                 {rhi::BufferRole::Index16, indexBytes},
                                                 GetBytes(patterns.GetDataOrNull(), indexBytes),
                                                 candidate.Indices);
    if (IsAccepted(indexStatus) == false)
    {
        return fail(ToTerrainStatus(indexStatus));
    }
    candidate.IndexCount = static_cast<uint32>(grid.IndicesPerPatch);
    candidate.PatternIndexCount = static_cast<uint32>(patterns.GetSize());
    candidate.VertexCount = static_cast<uint32>(grid.VerticesPerPatch);
    candidate.PageVertexCount = static_cast<uint32>(patchesPerPage * grid.VerticesPerPatch);
    if (input.ShouldSelectDetail == false)
    {
        // Every view draws the same patches, so the draws are part of the revision.
        const TerrainRenderStatus built =
            buildCut(device, candidate, mState.MaximumCommands, mState.Scratch, candidate.Cut);
        if (built != TerrainRenderStatus::Success)
        {
            return fail(built);
        }
    }
    candidate.Statistics =
    {
        .Pages = pageCount,
        .Patches = patchCount,
        .Draws = candidate.Cut.Packets.GetSize(),
        .Palettes = distinct.GetSize(),
        .Triangles = patchCount * (grid.IndicesPerPatch / INDICES_PER_TRIANGLE),
        .VertexBytes = vertexBytes,
        .IndexBytes = indexBytes,
        .DrawBytes = candidate.Cut.Bytes,
        .MaximumHeightErrorMetres = maximumError,
    };
    // The newest candidate wins; sets and draws built for an older candidate no longer match.
    discardCandidateDraws(device);
    destroyRevision(device, mState.Candidate);
    mState.Candidate = Move(candidate);
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::TrySetView(rhi::DeviceHandle device, const TerrainView& view) noexcept
{
    if (mState.IsCreated == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    if (math::IsFinite(view.AnchorToClip) == false || math::IsFinite(view.SunDirectionWorld) == false ||
        math::IsFinite(view.SunColor) == false || math::IsFinite(view.AmbientColor) == false ||
        math::IsFinite(view.GridAnchorAnchor) == false)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    // Column-major matrix storage, as LUSL buffers and FoundationMath share it.
    StaticArray<float32, VIEW_FLOATS> values{};
    usize next = 0;
    for (const math::Vector4& column : view.AnchorToClip.Columns)
    {
        const StaticArray<float32, VECTOR_FLOATS> components{column.X, column.Y, column.Z, column.W};
        for (const float32 value : components)
        {
            values[next] = value;
            ++next;
        }
    }
    const StaticArray<math::Vector3, VIEW_VECTORS> vectors{view.SunDirectionWorld,
                                                           view.SunColor,
                                                           view.AmbientColor,
                                                           view.GridAnchorAnchor};
    for (const math::Vector3& vector : vectors)
    {
        const StaticArray<float32, VECTOR_FLOATS> components{vector.X, vector.Y, vector.Z, 0};
        for (const float32 value : components)
        {
            values[next] = value;
            ++next;
        }
    }
    rhi::BufferHandle uniform;
    const Status status = rhi::CreateBuffer(device,
                                            {rhi::BufferRole::Uniform, VIEW_BYTES},
                                            GetBytes(values.GetData(), VIEW_BYTES),
                                            uniform);
    if (IsAccepted(status) == false)
    {
        return ToTerrainStatus(status);
    }
    discardCandidateDraws(device);
    DestroyHandle(device, mState.CandidateView);
    mState.CandidateView = uniform;
    mState.CandidateCamera = view;
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::Poll(rhi::DeviceHandle device) noexcept
{
    State& state = mState;
    if (state.IsCreated == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    const TerrainRenderStatus creation = pollCreation(device);
    if (creation != TerrainRenderStatus::Success)
    {
        return creation;
    }
    const bool hasCandidateRevision = state.Candidate.Draws.IsEmpty() == false;
    const bool hasCandidateView = state.CandidateView != rhi::BufferHandle{};
    if (hasCandidateRevision == false && hasCandidateView == false)
    {
        return state.Published.Draws.IsEmpty() == false && state.PublishedView != rhi::BufferHandle{}
                   ? TerrainRenderStatus::Success
                   : TerrainRenderStatus::NotReady;
    }
    Revision& revision = hasCandidateRevision == true ? state.Candidate : state.Published;
    const rhi::BufferHandle view = hasCandidateView == true ? state.CandidateView : state.PublishedView;

    // Select before waiting for the uploads, so that the cut's own buffer adds no further frame of latency.
    const bool isAdaptive = revision.Detail.GetIndices().IsEmpty() == false;
    if (isAdaptive == true && view != rhi::BufferHandle{} && state.HasCandidateCut == false)
    {
        const TerrainRenderStatus selected =
            selectCandidateCut(device,
                               revision,
                               hasCandidateView == true ? state.CandidateCamera : state.PublishedCamera);
        if (selected != TerrainRenderStatus::Success)
        {
            discardCandidates(device);
            return selected;
        }
    }

    // Every buffer the next published state reads must be Ready before its binding sets can exist. A failure
    // outranks pending work, which outranks readiness.
    TerrainRenderStatus buffers = TerrainRenderStatus::Success;
    const auto accumulate = [&](Status status) noexcept {
        if (status == Status::Ready)
        {
            return;
        }
        if (IsPending(status) == true)
        {
            buffers = buffers == TerrainRenderStatus::Success ? TerrainRenderStatus::NotReady : buffers;
            return;
        }
        buffers = ToTerrainStatus(status);
    };
    if (hasCandidateRevision == true)
    {
        for (const rhi::BufferHandle buffer : revision.PageBuffers)
        {
            accumulate(rhi::GetStatus(device, buffer));
        }
        accumulate(rhi::GetStatus(device, revision.Indices));
        for (const Palette& palette : revision.Palettes)
        {
            accumulate(rhi::GetStatus(device, palette.Uniform));
        }
        if (revision.Cut.Bytes != 0)
        {
            accumulate(rhi::GetStatus(device, revision.Cut.Buffer));
        }
    }
    if (state.HasCandidateCut == true && state.CandidateCut.Bytes != 0)
    {
        accumulate(rhi::GetStatus(device, state.CandidateCut.Buffer));
    }
    if (hasCandidateView == true)
    {
        accumulate(rhi::GetStatus(device, view));
    }
    if (buffers != TerrainRenderStatus::Success)
    {
        if (buffers != TerrainRenderStatus::NotReady)
        {
            discardCandidates(device);
        }
        return buffers;
    }
    if (view == rhi::BufferHandle{})
    {
        // No view yet: publish the revision alone; the first view's sets are then built for it.
        publish(device);
        return TerrainRenderStatus::NotReady;
    }
    // NotReady here means a caller's material view is still Pending; the next Poll retries.
    TerrainRenderStatus sets = buildCandidateSets(device, revision, view);
    for (usize index = 0; sets == TerrainRenderStatus::Success && index < state.CandidateSets.GetSize(); ++index)
    {
        const Status status = rhi::GetStatus(device, state.CandidateSets[index]);
        sets = status == Status::Ready     ? TerrainRenderStatus::Success
               : IsPending(status) == true ? TerrainRenderStatus::NotReady
                                           : ToTerrainStatus(status);
    }
    if (sets != TerrainRenderStatus::Success)
    {
        if (sets != TerrainRenderStatus::NotReady)
        {
            discardCandidates(device);
        }
        return sets;
    }
    publish(device);
    return state.Published.Draws.IsEmpty() == false ? TerrainRenderStatus::Success : TerrainRenderStatus::NotReady;
}

TerrainRenderStatus TerrainStaticRenderer::selectCandidateCut(rhi::DeviceHandle device,
                                                              Revision& inoutRevision,
                                                              const TerrainView& camera) noexcept
{
    State& state = mState;
    math::Matrix4 anchorToClip = camera.AnchorToClip;
    if (camera.GridAnchorAnchor != math::Vector3{})
    {
        constexpr usize TRANSLATION_COLUMN = 3;
        anchorToClip.Columns[TRANSLATION_COLUMN] = camera.AnchorToClip.Columns[TRANSLATION_COLUMN] -
                                                   camera.AnchorToClip.Columns[0] * camera.GridAnchorAnchor.X -
                                                   camera.AnchorToClip.Columns[1] * camera.GridAnchorAnchor.Y -
                                                   camera.AnchorToClip.Columns[2] * camera.GridAnchorAnchor.Z;
    }
    const TerrainRenderStatus selected = inoutRevision.Detail.TrySelect(anchorToClip, camera.Lod);
    if (selected != TerrainRenderStatus::Success)
    {
        return selected;
    }
    const TerrainRenderStatus built =
        buildCut(device, inoutRevision, state.MaximumCommands, state.Scratch, state.CandidateCut);
    if (built != TerrainRenderStatus::Success)
    {
        return built;
    }
    state.CandidateLod = inoutRevision.Detail.GetStatistics();
    state.HasCandidateCut = true;
    return TerrainRenderStatus::Success;
}

void TerrainStaticRenderer::discardCandidateDraws(rhi::DeviceHandle device) noexcept
{
    destroySets(device, mState.CandidateSets);
    destroyCut(device, mState.CandidateCut);
    mState.HasCandidateCut = false;
}

void TerrainStaticRenderer::discardCandidates(rhi::DeviceHandle device) noexcept
{
    discardCandidateDraws(device);
    destroyRevision(device, mState.Candidate);
    DestroyHandle(device, mState.CandidateView);
}

void TerrainStaticRenderer::publish(rhi::DeviceHandle device) noexcept
{
    State& state = mState;
    if (state.Candidate.Draws.IsEmpty() == false)
    {
        destroyRevision(device, state.Published);
        state.Published = Move(state.Candidate);
        state.Candidate = {};
    }
    if (state.CandidateView != rhi::BufferHandle{})
    {
        DestroyHandle(device, state.PublishedView);
        state.PublishedView = state.CandidateView;
        state.PublishedCamera = state.CandidateCamera;
        state.CandidateView = {};
    }
    if (state.HasCandidateCut == true)
    {
        // Trade the packet storage, so that alternating views reuse both allocations.
        Swap(state.Published.Cut.Packets, state.CandidateCut.Packets);
        const rhi::BufferHandle replaced = state.Published.Cut.Buffer;
        state.Published.Cut.Buffer = state.CandidateCut.Buffer;
        state.Published.Cut.Bytes = state.CandidateCut.Bytes;
        state.CandidateCut.Buffer = replaced;
        TerrainRenderStatistics& statistics = state.Published.Statistics;
        statistics.Lod = state.CandidateLod;
        statistics.Patches = state.CandidateCut.Patches;
        statistics.Triangles = state.CandidateCut.Triangles;
        statistics.Draws = state.Published.Cut.Packets.GetSize();
        statistics.DrawBytes = state.Published.Cut.Bytes;
        destroyCut(device, state.CandidateCut);
        state.HasCandidateCut = false;
    }
    if (state.CandidateSets.IsEmpty() == false)
    {
        for (usize index = 0; index < state.Published.Palettes.GetSize(); ++index)
        {
            DestroyHandle(device, state.Published.Palettes[index].Bindings);
            state.Published.Palettes[index].Bindings = state.CandidateSets[index];
        }
        state.CandidateSets = {};
    }
}

TerrainRenderStatus TerrainStaticRenderer::Record(rhi::DeviceHandle device) const noexcept
{
    const State& state = mState;
    if (state.IsCreated == false || state.Published.Draws.IsEmpty() == true ||
        state.PublishedView == rhi::BufferHandle{} || state.HasPipeline == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    const Revision& revision = state.Published;
    for (const DrawPacket& packet : revision.Cut.Packets)
    {
        const DrawGroup& group = revision.Groups[packet.Group];
        const StaticArray<rhi::RasterVertexSlice, 1> slices{
            {{revision.PageBuffers[group.Page],
              static_cast<usize>(packet.FirstVertex) * TERRAIN_VERTEX_STRIDE_BYTES,
              static_cast<usize>(packet.VertexCount) * TERRAIN_VERTEX_STRIDE_BYTES}}};
        rhi::RasterDraw draw;
        draw.Pipeline = state.Pipeline;
        draw.Bindings = revision.Palettes[group.Palette].Bindings;
        draw.Vertices = {slices.GetData(), slices.GetSize()};
        draw.Indices = packet.IsMerged == true ? revision.Cut.Buffer : revision.Indices;
        draw.IndexOffset = packet.IndexOffset;
        draw.IndexCount = packet.IndexCount;
        draw.VertexCount = packet.VertexCount;
        if (packet.CommandCount != 0)
        {
            draw.Indirect = revision.Cut.Buffer;
            draw.IndirectOffset = packet.CommandOffset;
            draw.IndirectCount = packet.CommandCount;
        }
        const Status status = rhi::DrawIndexed(device, draw);
        if (status != Status::Ready)
        {
            return status == Status::Pending ? TerrainRenderStatus::NotReady : ToTerrainStatus(status);
        }
    }
    return TerrainRenderStatus::Success;
}

void TerrainStaticRenderer::Destroy(rhi::DeviceHandle device) noexcept
{
    State& state = mState;
    discardCandidateDraws(device);
    destroyRevision(device, state.Candidate);
    destroyRevision(device, state.Published);
    DestroyHandle(device, state.CandidateView);
    DestroyHandle(device, state.PublishedView);
    DestroyHandle(device, state.FallbackView);
    DestroyHandle(device, state.FallbackTexture);
    DestroyHandle(device, state.Sampler);
    DestroyHandle(device, state.Pipeline);
    DestroyHandle(device, state.Layout);
    DestroyHandle(device, state.FragmentShader);
    DestroyHandle(device, state.VertexShader);
    state = {};
}
} // namespace ludus::graphics::terrain
