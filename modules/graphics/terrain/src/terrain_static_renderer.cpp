#include <ludus/graphics/terrain/terrain_static_renderer.h>

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "renderer_terrain_static_slots.h"

#include <cstring>

// T2 static terrain adapter (docs/modules/graphics/terrain.md#draw-a-static-revision). Candidates are
// built completely before they replace the drawable revision or view, so a failed load or view update
// keeps the last drawable state (AGENTS.md "Pending preparation must retain the last drawable view").
namespace ludus::graphics::terrain
{
using namespace foundation;
namespace content_terrain = content::terrain;
namespace slots = ludus::shaders::renderer_terrain_static::slots;
namespace locations = ludus::shaders::renderer_terrain_static::locations;
namespace
{
using Status = rhi::RasterStatus;
constexpr usize CHANNELS = content_terrain::TERRAIN_PATCH_MATERIAL_CHANNELS;
constexpr uint32 NO_MATERIAL = ~uint32{0};
constexpr usize ATTRIBUTE_COUNT = 4;
constexpr usize EXPECTED_BINDING_COUNT = 7;
constexpr usize MATRIX_FLOATS = 16;
constexpr usize VECTOR_FLOATS = 4;
/// AnchorToClip, SunDirection, SunColor and AmbientColor, as renderer_terrain_static.lusl declares them.
constexpr usize VIEW_VECTORS = 3;
constexpr usize VIEW_FLOATS = MATRIX_FLOATS + VIEW_VECTORS * VECTOR_FLOATS;
constexpr usize INDICES_PER_TRIANGLE = 3;
constexpr usize VIEW_BYTES = VIEW_FLOATS * sizeof(float32);
constexpr usize PALETTE_BYTES = VECTOR_FLOATS * sizeof(float32);
constexpr usize FALLBACK_TEXEL_BYTES = 4;
constexpr uint8 FALLBACK_TEXEL_VALUE = 255;

[[nodiscard]] bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

[[nodiscard]] TerrainRenderStatus ToTerrainStatus(Status status) noexcept
{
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

/// Release a handle; a null handle is rejected as InvalidHandle and left unchanged, which is harmless here.
template <typename HandleType>
void DestroyHandle(rhi::DeviceHandle device, HandleType& inoutHandle) noexcept
{
    static_cast<void>(rhi::Destroy(device, inoutHandle));
    inoutHandle = {};
}

[[nodiscard]] BorrowedView<const uint8> GetBytes(const void* data, usize size) noexcept
{
    return {static_cast<const uint8*>(data), size};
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
} // namespace

TerrainStaticRenderer::~TerrainStaticRenderer() noexcept
{
    LUDUS_ASSERT(mIsCreated == false && mRevision.Draws.IsEmpty() == true);
}

TerrainStaticRenderer::TerrainStaticRenderer(TerrainStaticRenderer&& other) noexcept
    : mIsCreated(other.mIsCreated), mVertexShader(other.mVertexShader), mFragmentShader(other.mFragmentShader),
      mLayout(other.mLayout), mPipeline(other.mPipeline), mSampler(other.mSampler),
      mFallbackTexture(other.mFallbackTexture), mFallbackView(other.mFallbackView), mViewUniform(other.mViewUniform),
      mRevision(Move(other.mRevision))
{
    other.mIsCreated = false;
    other.mVertexShader = {};
    other.mFragmentShader = {};
    other.mLayout = {};
    other.mPipeline = {};
    other.mSampler = {};
    other.mFallbackTexture = {};
    other.mFallbackView = {};
    other.mViewUniform = {};
    other.mRevision = {};
}

TerrainStaticRenderer& TerrainStaticRenderer::operator=(TerrainStaticRenderer&& other) noexcept
{
    LUDUS_ASSERT(mIsCreated == false && mRevision.Draws.IsEmpty() == true);
    if (this != &other)
    {
        mIsCreated = other.mIsCreated;
        mVertexShader = other.mVertexShader;
        mFragmentShader = other.mFragmentShader;
        mLayout = other.mLayout;
        mPipeline = other.mPipeline;
        mSampler = other.mSampler;
        mFallbackTexture = other.mFallbackTexture;
        mFallbackView = other.mFallbackView;
        mViewUniform = other.mViewUniform;
        mRevision = Move(other.mRevision);
        other.mIsCreated = false;
        other.mVertexShader = {};
        other.mFragmentShader = {};
        other.mLayout = {};
        other.mPipeline = {};
        other.mSampler = {};
        other.mFallbackTexture = {};
        other.mFallbackView = {};
        other.mViewUniform = {};
        other.mRevision = {};
    }
    return *this;
}

TerrainRenderStatus TerrainStaticRenderer::TryCreate(rhi::DeviceHandle device,
                                                     const TerrainStaticRendererDescription& description) noexcept
{
    if (mIsCreated == true)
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
    candidate.mIsCreated = true;
    const auto fail = [&](TerrainRenderStatus status) noexcept {
        candidate.Destroy(device);
        return status;
    };
    Status status = rhi::CreateRasterShader(device, description.VertexShader, candidate.mVertexShader);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    status = rhi::CreateRasterShader(device, description.FragmentShader, candidate.mFragmentShader);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    status = rhi::CreateBindingLayout(device, {bindings.GetData(), bindingCount}, candidate.mLayout);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    const StaticArray<rhi::RasterVertexStream, 1> streams{{{TERRAIN_VERTEX_STRIDE_BYTES, false}}};
    const StaticArray<rhi::RasterVertexAttribute, ATTRIBUTE_COUNT> attributes{{
        {locations::INPUT_POSITION_ANCHOR, 0, TERRAIN_VERTEX_POSITION_OFFSET, rhi::RasterVertexFormat::Float3},
        {locations::INPUT_NORMAL_WORLD, 0, TERRAIN_VERTEX_NORMAL_OFFSET, rhi::RasterVertexFormat::Float3},
        {locations::INPUT_MATERIAL_METRES, 0, TERRAIN_VERTEX_MATERIAL_OFFSET, rhi::RasterVertexFormat::Float2},
        {locations::INPUT_WEIGHTS, 0, TERRAIN_VERTEX_WEIGHTS_OFFSET, rhi::RasterVertexFormat::Float4},
    }};
    rhi::RasterPipelineDescription pipeline;
    pipeline.Vertex = candidate.mVertexShader;
    pipeline.Fragment = candidate.mFragmentShader;
    pipeline.Layout = candidate.mLayout;
    pipeline.Streams = {streams.GetData(), streams.GetSize()};
    pipeline.Attributes = {attributes.GetData(), attributes.GetSize()};
    pipeline.Depth = true;
    pipeline.DepthWrite = true;
    pipeline.DepthCompare = description.DepthCompare;
    pipeline.Target = description.Target;
    status = rhi::CreateRasterPipeline(device, pipeline, candidate.mPipeline);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    rhi::SamplerDescription sampler;
    sampler.Filter = rhi::RasterFilter::Linear;
    sampler.U = rhi::RasterAddress::Repeat;
    sampler.V = rhi::RasterAddress::Repeat;
    sampler.MipFilter = rhi::RasterMipFilter::Linear;
    status = rhi::CreateSampler(device, sampler, candidate.mSampler);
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
                                candidate.mFallbackTexture);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    status = rhi::CreateTextureView(device, candidate.mFallbackTexture, candidate.mFallbackView);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }
    *this = Move(candidate);
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::buildBindingSets(rhi::DeviceHandle device,
                                                            rhi::BufferHandle viewUniform,
                                                            Revision& inoutRevision) const noexcept
{
    Array<rhi::BindingSetHandle> sets;
    if (sets.TryResize(inoutRevision.Palettes.GetSize()) == false)
    {
        return TerrainRenderStatus::AllocationFailed;
    }
    for (usize index = 0; index < inoutRevision.Palettes.GetSize(); ++index)
    {
        const Palette& palette = inoutRevision.Palettes[index];
        StaticArray<rhi::RasterBindingResource, EXPECTED_BINDING_COUNT> resources{};
        resources[0] = { .Binding = slots::VIEW, .Buffer = viewUniform, .Size = VIEW_BYTES };
        resources[1] = { .Binding = slots::PALETTE, .Buffer = palette.Uniform, .Size = PALETTE_BYTES };
        for (usize channel = 0; channel < CHANNELS; ++channel)
        {
            const uint32 material = palette.Materials[channel];
            resources[2 + channel] =
            {
                .Binding = CHANNEL_SLOTS[channel],
                .Texture = material == NO_MATERIAL ? mFallbackView : inoutRevision.Materials[material].Albedo,
            };
        }
        resources[EXPECTED_BINDING_COUNT - 1] = { .Binding = slots::MATERIAL_SAMPLER, .Sampler = mSampler };
        const Status status =
            rhi::CreateBindingSet(device, mLayout, {resources.GetData(), resources.GetSize()}, sets[index]);
        if (IsAccepted(status) == false)
        {
            for (rhi::BindingSetHandle& set : sets)
            {
                DestroyHandle(device, set);
            }
            return ToTerrainStatus(status);
        }
    }
    destroyBindingSets(device, inoutRevision);
    for (usize index = 0; index < inoutRevision.Palettes.GetSize(); ++index)
    {
        inoutRevision.Palettes[index].Bindings = sets[index];
    }
    return TerrainRenderStatus::Success;
}

void TerrainStaticRenderer::destroyBindingSets(rhi::DeviceHandle device, Revision& inoutRevision) noexcept
{
    for (Palette& palette : inoutRevision.Palettes)
    {
        DestroyHandle(device, palette.Bindings);
    }
}

void TerrainStaticRenderer::destroyRevision(rhi::DeviceHandle device, Revision& inoutRevision) noexcept
{
    destroyBindingSets(device, inoutRevision);
    for (Palette& palette : inoutRevision.Palettes)
    {
        DestroyHandle(device, palette.Uniform);
    }
    for (rhi::BufferHandle& buffer : inoutRevision.PageBuffers)
    {
        DestroyHandle(device, buffer);
    }
    DestroyHandle(device, inoutRevision.Indices);
    inoutRevision = {};
}

TerrainRenderStatus TerrainStaticRenderer::TryLoadRevision(rhi::DeviceHandle device,
                                                           const TerrainRevisionInput& input) noexcept
{
    if (mIsCreated == false)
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
    const usize patchCount = static_cast<usize>(grid.PatchesX) * grid.PatchesZ;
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

    // One index pattern for every patch.
    Array<uint16> indices;
    if (indices.TryResize(grid.IndicesPerPatch) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    const TerrainRenderStatus indexStatus = TryBuildTerrainPatchIndices(input.Mesh.CellsPerPatch, indices.AsView());
    if (indexStatus != TerrainRenderStatus::Success)
    {
        return fail(indexStatus);
    }
    Status status = rhi::CreateBuffer(device,
                                      {rhi::BufferRole::Index16, indices.GetSize() * sizeof(uint16)},
                                      GetBytes(indices.GetData(), indices.GetSize() * sizeof(uint16)),
                                      candidate.Indices);
    if (IsAccepted(status) == false)
    {
        return fail(ToTerrainStatus(status));
    }

    // Prepare each page's patches into one vertex buffer.
    const BorrowedView<const content_terrain::TerrainPageRecord> records = manifest.GetPageRecords();
    const usize patchesPerPage = static_cast<usize>(grid.PatchesPerPageAxis) * grid.PatchesPerPageAxis;
    const usize patchBytes = grid.VerticesPerPatch * TERRAIN_VERTEX_STRIDE_BYTES;
    usize pageBytes = 0;
    if (TryMultiply(patchesPerPage, patchBytes, pageBytes) == false || pageBytes > capabilities.MaxBufferSize)
    {
        return fail(TerrainRenderStatus::CapacityExceeded);
    }
    if (candidate.PageBuffers.TryResize(records.GetSize()) == false || candidate.Draws.TryResize(patchCount) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    // Counting sort of the draws by palette, so Record binds each palette once.
    Array<usize> nextDraw;
    if (nextDraw.TryResize(distinct.GetSize(), 0) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    for (const uint32 palette : patchPalettes)
    {
        ++nextDraw[palette];
    }
    usize first = 0;
    for (usize& slot : nextDraw)
    {
        const usize count = slot;
        slot = first;
        first += count;
    }
    Array<TerrainVertex> vertices;
    if (vertices.TryResize(patchesPerPage * grid.VerticesPerPatch) == false)
    {
        return fail(TerrainRenderStatus::AllocationFailed);
    }
    float32 maximumError = 0;
    for (usize pageIndex = 0; pageIndex < records.GetSize(); ++pageIndex)
    {
        const content_terrain::TerrainPageRecord& record = records[pageIndex];
        const usize packSize = input.PagePackBytes.GetSize();
        if (input.PagePackBytes.IsValid() == false || record.ByteOffset > packSize ||
            record.ByteSize > packSize - record.ByteOffset)
        {
            return fail(TerrainRenderStatus::MalformedPage);
        }
        content_terrain::TerrainPage page;
        const BorrowedView<const uint8> bytes{input.PagePackBytes.GetDataOrNull() + record.ByteOffset, record.ByteSize};
        if (content_terrain::TryReadTerrainPage(manifest, pageIndex, bytes, page) !=
            content_terrain::TerrainCookStatus::Success)
        {
            return fail(TerrainRenderStatus::MalformedPage);
        }
        maximumError = math::Max(maximumError, record.MaximumErrorMetres);
        const usize pageColumn = static_cast<usize>(record.Address.X - layout.FirstPage.X);
        const usize pageRow = static_cast<usize>(record.Address.Z - layout.FirstPage.Z);
        for (uint32 patchRow = 0; patchRow < grid.PatchesPerPageAxis; ++patchRow)
        {
            for (uint32 patchColumn = 0; patchColumn < grid.PatchesPerPageAxis; ++patchColumn)
            {
                const usize revisionPatch = (pageRow * grid.PatchesPerPageAxis + patchRow) * grid.PatchesX +
                                            pageColumn * grid.PatchesPerPageAxis + patchColumn;
                const usize localPatch = static_cast<usize>(patchRow) * grid.PatchesPerPageAxis + patchColumn;
                BorrowedView<const content_terrain::TerrainMaterialWeights> weights;
                if (input.SampleWeights.IsEmpty() == false)
                {
                    weights = {input.SampleWeights.GetDataOrNull() + revisionPatch * grid.VerticesPerPatch,
                               grid.VerticesPerPatch};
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
                candidate.Draws[nextDraw[palette]] =
                {
                    .Page = static_cast<uint32>(pageIndex),
                    .Palette = palette,
                    .VertexOffset = localPatch * patchBytes,
                };
                ++nextDraw[palette];
            }
        }
        status = rhi::CreateBuffer(device,
                                   {rhi::BufferRole::Vertex, pageBytes},
                                   GetBytes(vertices.GetData(), pageBytes),
                                   candidate.PageBuffers[pageIndex]);
        if (IsAccepted(status) == false)
        {
            return fail(ToTerrainStatus(status));
        }
    }
    candidate.IndexCount = static_cast<uint32>(grid.IndicesPerPatch);
    candidate.VertexCount = static_cast<uint32>(grid.VerticesPerPatch);
    candidate.Statistics =
    {
        .Pages = records.GetSize(),
        .Patches = patchCount,
        .Palettes = distinct.GetSize(),
        .Triangles = patchCount * (grid.IndicesPerPatch / INDICES_PER_TRIANGLE),
        .VertexBytes = pageBytes * records.GetSize(),
        .IndexBytes = indices.GetSize() * sizeof(uint16),
        .MaximumHeightErrorMetres = maximumError,
    };
    if (mHasView == true)
    {
        const TerrainRenderStatus setStatus = buildBindingSets(device, mViewUniform, candidate);
        if (setStatus != TerrainRenderStatus::Success)
        {
            return fail(setStatus);
        }
    }
    destroyRevision(device, mRevision);
    mRevision = Move(candidate);
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::TrySetView(rhi::DeviceHandle device, const TerrainView& view) noexcept
{
    if (mIsCreated == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    if (math::IsFinite(view.AnchorToClip) == false || math::IsFinite(view.SunDirectionWorld) == false ||
        math::IsFinite(view.SunColor) == false || math::IsFinite(view.AmbientColor) == false)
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
    const StaticArray<math::Vector3, VIEW_VECTORS> vectors{view.SunDirectionWorld, view.SunColor, view.AmbientColor};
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
    if (mRevision.Palettes.IsEmpty() == false)
    {
        const TerrainRenderStatus setStatus = buildBindingSets(device, uniform, mRevision);
        if (setStatus != TerrainRenderStatus::Success)
        {
            DestroyHandle(device, uniform);
            return setStatus;
        }
    }
    if (mHasView == true)
    {
        DestroyHandle(device, mViewUniform);
    }
    mViewUniform = uniform;
    mHasView = true;
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TerrainStaticRenderer::Record(rhi::DeviceHandle device) const noexcept
{
    if (mIsCreated == false || mRevision.Draws.IsEmpty() == true || mHasView == false)
    {
        return TerrainRenderStatus::NotReady;
    }
    const usize vertexBytes = static_cast<usize>(mRevision.VertexCount) * TERRAIN_VERTEX_STRIDE_BYTES;
    for (const PatchDraw& patch : mRevision.Draws)
    {
        const StaticArray<rhi::RasterVertexSlice, 1> slices{
            {{mRevision.PageBuffers[patch.Page], patch.VertexOffset, vertexBytes}}};
        rhi::RasterDraw draw;
        draw.Pipeline = mPipeline;
        draw.Bindings = mRevision.Palettes[patch.Palette].Bindings;
        draw.Vertices = {slices.GetData(), slices.GetSize()};
        draw.Indices = mRevision.Indices;
        draw.IndexCount = mRevision.IndexCount;
        draw.VertexCount = mRevision.VertexCount;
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
    destroyRevision(device, mRevision);
    if (mHasView == true)
    {
        DestroyHandle(device, mViewUniform);
        mHasView = false;
    }
    DestroyHandle(device, mFallbackView);
    DestroyHandle(device, mFallbackTexture);
    DestroyHandle(device, mSampler);
    DestroyHandle(device, mPipeline);
    DestroyHandle(device, mLayout);
    DestroyHandle(device, mFragmentShader);
    DestroyHandle(device, mVertexShader);
    mIsCreated = false;
}
} // namespace ludus::graphics::terrain
