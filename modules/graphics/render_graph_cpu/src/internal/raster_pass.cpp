#include "raster_pass.hpp"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include "kernel_bindings.hpp"
#include "kernel_call.hpp"
#include "parallel.hpp"
#include "store_access.hpp"
#include "texel_codec.hpp"
#include "triangle_setup.hpp"

#include <atomic>
#include <cstring>

namespace ludus::graphics::render_graph_cpu::internal
{
using namespace content::render_graph_format;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::StaticArray;
using foundation::uint16;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using foundation::threading::JobGraph;
using foundation::threading::JobSystem;
using ResourceView = CpuResourceStoreAccess::ResourceView;

namespace
{
constexpr uint32 NO_SCRATCH = static_cast<uint32>(-1);
/// One past the largest vertex number.
constexpr int64 VERTEX_LIMIT = int64{static_cast<uint32>(-1)} + 1;
/// Triangles of one vertex chunk: the bits of the word that the chunk owns in every tile.
constexpr uint32 CHUNK_PRIMITIVE_COUNT = 64;
constexpr uint32 CHUNK_VERTEX_COUNT = CHUNK_PRIMITIVE_COUNT * TRIANGLE_VERTEX_COUNT;
/// Triangles that are set up before their tiles are shaded. It bounds the working storage of a pass.
constexpr uint32 MAX_BATCH_PRIMITIVES = 4096;
constexpr uint32 MAX_BATCH_CHUNKS = MAX_BATCH_PRIMITIVES / CHUNK_PRIMITIVE_COUNT;
/// Tile side in pixels. One worker at a time writes a tile.
constexpr uint32 TILE_EXTENT = 64;
constexpr uint32 TILE_PIXEL_COUNT = TILE_EXTENT * TILE_EXTENT;
constexpr uint32 ALPHA_COMPONENT = 3;
constexpr usize COLOR_BYTES = CPU_COLOR_COMPONENT_COUNT * sizeof(float32);
constexpr float64 PIXEL_CENTER = 0.5;

/// Stage parameters and position of one kernel. StageOutput is null for a fragment kernel without a color.
struct StageLayout final
{
    const CpuParameterRecord* InputOrNull = nullptr;
    const CpuParameterRecord* OutputOrNull = nullptr;
    const CpuParameterRecord* CoverageOrNull = nullptr;

    explicit StageLayout(const CpuKernel& kernel) noexcept
    {
        for (const CpuParameterRecord& parameter : kernel.GetParameters())
        {
            InputOrNull = parameter.Kind == CpuParameterKind::StageInput ? &parameter : InputOrNull;
            OutputOrNull = parameter.Kind == CpuParameterKind::StageOutput ? &parameter : OutputOrNull;
            CoverageOrNull = parameter.Kind == CpuParameterKind::StageCoverage ? &parameter : CoverageOrNull;
        }
    }

    [[nodiscard]] uint32 GetInputStride() const noexcept
    {
        return InputOrNull->ElementStride;
    }
    /// Return the element stride of the stage output, or zero without one.
    [[nodiscard]] uint32 GetOutputStride() const noexcept
    {
        return OutputOrNull == nullptr ? 0 : OutputOrNull->ElementStride;
    }
};

/// One fragment input field and the vertex output that provides it.
struct StageLink final
{
    uint32 VertexOffset = 0;
    uint32 FragmentOffset = 0;
    uint32 ComponentCount = 0;
    CpuInterpolation Interpolation = CpuInterpolation::None;
};

/// One vertex kernel input and the buffer elements that provide it.
struct AttributeSource final
{
    const uint8* DataOrNull = nullptr; ///< First component of element zero.
    uint64 ElementCount = 0;           ///< Elements whose attribute lies completely inside the buffer.
    uint32 Stride = 0;
    uint32 InputOffset = 0;
    uint32 ByteCount = 0;
    bool IsPerInstance = false;
};

/// Encoded attachment storage of the pass.
struct TargetSurface final
{
    CpuTextureDescription Texture;
    uint8* DataOrNull = nullptr;
    uint32 TexelBytes = 0;

    [[nodiscard]] uint8* GetTexel(int32 x, int32 y) const noexcept
    {
        return DataOrNull + (static_cast<usize>(y) * Texture.Width + static_cast<usize>(x)) * TexelBytes;
    }
};

/// Tiles that intersect the viewport.
struct TileGrid final
{
    uint32 FirstColumn = 0;
    uint32 FirstRow = 0;
    uint32 ColumnCount = 0;
    uint32 RowCount = 0;

    explicit TileGrid(const CpuRectangle& viewport) noexcept
        : FirstColumn(viewport.X / TILE_EXTENT), FirstRow(viewport.Y / TILE_EXTENT),
          ColumnCount((viewport.X + viewport.Width - 1) / TILE_EXTENT - FirstColumn + 1),
          RowCount((viewport.Y + viewport.Height - 1) / TILE_EXTENT - FirstRow + 1)
    {
    }

    [[nodiscard]] uint32 GetTileCount() const noexcept
    {
        return ColumnCount * RowCount;
    }
    [[nodiscard]] PixelBounds GetBounds(uint32 tile) const noexcept
    {
        const int32 x = static_cast<int32>((FirstColumn + tile % ColumnCount) * TILE_EXTENT);
        const int32 y = static_cast<int32>((FirstRow + tile / ColumnCount) * TILE_EXTENT);
        constexpr int32 EXTENT = static_cast<int32>(TILE_EXTENT);
        return { .MinimumX = x, .MinimumY = y, .MaximumX = x + EXTENT, .MaximumY = y + EXTENT };
    }
};

/// Byte offsets of the working storage that one worker owns.
struct WorkerLayout final
{
    usize Inputs = 0;   ///< Vertex or fragment kernel inputs.
    usize Colors = 0;   ///< Fragment colors.
    usize Coverage = 0; ///< Fragment coverage words.
    usize Samples = 0;  ///< Covered samples of one triangle in one tile.
    usize ByteExtent = 0;
};

/// Byte offsets of a pass's working storage: batch data that every worker reads, then one block per worker.
struct ScratchLayout final
{
    usize Setups = 0;   ///< One PrimitiveSetup per batch triangle.
    usize Varyings = 0; ///< Vertex kernel outputs, three per batch triangle.
    usize Bits = 0;     ///< One word per tile and chunk with a bit per triangle.
    usize Tiles = 0;    ///< Tiles that contain a triangle of the batch.
    usize Workers = 0;
    WorkerLayout Worker;
    usize ByteExtent = 0;
    uint32 BatchPrimitiveCount = 0; ///< Largest batch, a multiple of CHUNK_PRIMITIVE_COUNT.
};

/// Append an aligned block to a storage layout. Every operand is bounded, so 64-bit sums cannot overflow.
[[nodiscard]] usize Append(uint64& inoutByteExtent, uint64 elementCount, uint64 elementBytes) noexcept
{
    const uint64 offset = inoutByteExtent;
    const uint64 end = offset + elementCount * elementBytes;
    inoutByteExtent = (end + CPU_BINDING_ALIGNMENT - 1) / CPU_BINDING_ALIGNMENT * CPU_BINDING_ALIGNMENT;
    return static_cast<usize>(offset);
}

[[nodiscard]] uint64 GetPrimitiveCount(const CpuRasterDraw& draw) noexcept
{
    return uint64{draw.VertexCount / TRIANGLE_VERTEX_COUNT} * draw.InstanceCount;
}

[[nodiscard]] CpuGraphStatus
MakeScratchLayout(const CpuRasterPass& pass, uint32 tileCount, uint32 workerCount, ScratchLayout& outLayout) noexcept
{
    uint64 primitiveCount = 1;
    uint32 inputStride = 1;
    uint32 varyingStride = 1;
    for (const CpuRasterDraw& draw : pass.Draws)
    {
        const StageLayout vertex(*draw.VertexOrNull);
        const StageLayout fragment(*draw.FragmentOrNull);
        primitiveCount = foundation::math::Max(primitiveCount, GetPrimitiveCount(draw));
        inputStride = foundation::math::Max(inputStride, vertex.GetInputStride());
        inputStride = foundation::math::Max(inputStride, fragment.GetInputStride());
        varyingStride = foundation::math::Max(varyingStride, vertex.GetOutputStride());
    }
    ScratchLayout layout;
    const uint32 chunkCount =
        static_cast<uint32>(foundation::math::Min((primitiveCount + CHUNK_PRIMITIVE_COUNT - 1) / CHUNK_PRIMITIVE_COUNT,
                                                  uint64{MAX_BATCH_CHUNKS}));
    layout.BatchPrimitiveCount = chunkCount * CHUNK_PRIMITIVE_COUNT;
    uint64 worker = 0;
    layout.Worker.Inputs = Append(worker, TILE_PIXEL_COUNT, inputStride);
    layout.Worker.Colors = Append(worker, TILE_PIXEL_COUNT, COLOR_BYTES);
    layout.Worker.Coverage = Append(worker, TILE_PIXEL_COUNT, sizeof(uint32));
    layout.Worker.Samples = Append(worker, TILE_PIXEL_COUNT, sizeof(CoveredSample));
    layout.Worker.ByteExtent = static_cast<usize>(worker);
    uint64 total = 0;
    layout.Setups = Append(total, layout.BatchPrimitiveCount, sizeof(PrimitiveSetup));
    layout.Varyings = Append(total, uint64{layout.BatchPrimitiveCount} * TRIANGLE_VERTEX_COUNT, varyingStride);
    layout.Bits = Append(total, uint64{tileCount} * chunkCount, sizeof(uint64));
    layout.Tiles = Append(total, tileCount, sizeof(uint32));
    layout.Workers = Append(total, workerCount, worker);
    if (foundation::TryIntegerCast(total, layout.ByteExtent) == false)
    {
        return CpuGraphStatus::BudgetExceeded;
    }
    outLayout = layout;
    return CpuGraphStatus::Success;
}

/// Working storage of a pass inside the store's byte budget.
class ScratchLease final
{
public:
    explicit ScratchLease(CpuResourceStore& inoutStore) noexcept : mStore(inoutStore) {}
    ScratchLease(const ScratchLease&) = delete;
    ScratchLease& operator=(const ScratchLease&) = delete;
    ScratchLease(ScratchLease&&) = delete;
    ScratchLease& operator=(ScratchLease&&) = delete;
    ~ScratchLease() noexcept
    {
        if (mBacking != NO_SCRATCH)
        {
            CpuResourceStoreAccess::ReleaseScratch(mStore, mBacking);
        }
    }

    [[nodiscard]] CpuGraphStatus Acquire(usize byteExtent) noexcept
    {
        return CpuResourceStoreAccess::AcquireScratch(mStore, byteExtent, mBacking);
    }
    [[nodiscard]] uint8* GetData() const noexcept
    {
        return CpuResourceStoreAccess::GetScratch(mStore, mBacking);
    }

private:
    CpuResourceStore& mStore;
    uint32 mBacking = NO_SCRATCH;
};

/// Everything the workers of one draw read, and the counters that they share.
struct DrawContext final
{
    const CpuRasterDraw& Draw;
    const CpuRectangle& Viewport;
    const TileGrid& Grid;
    const ScratchLayout& Layout;
    const TargetSurface& Color;
    const TargetSurface& Depth;
    const GlobalBlock& VertexGlobals;
    const GlobalBlock& FragmentGlobals;
    uint8* ScratchOrNull = nullptr;
    StageLayout Vertex;
    StageLayout Fragment;
    StaticArray<AttributeSource, MAX_CPU_STAGE_INTERFACE_FIELDS> Attributes{};
    StaticArray<StageLink, MAX_CPU_STAGE_INTERFACE_FIELDS> Links{};
    uint32 AttributeCount = 0;
    uint32 LinkCount = 0;
    uint32 PositionOffset = 0;
    const uint8* IndicesOrNull = nullptr;
    // Current batch.
    uint64 FirstPrimitive = 0;
    uint32 PrimitiveCount = 0;
    uint32 ChunkCount = 0;
    // Shared results.
    KernelCounters Counters{};
    std::atomic<uint64> NonFinitePrimitiveCount{0};
    std::atomic<uint64> FragmentCount{0};

    [[nodiscard]] PrimitiveSetup* GetSetups() const noexcept
    {
        return reinterpret_cast<PrimitiveSetup*>(ScratchOrNull + Layout.Setups);
    }
    [[nodiscard]] uint8* GetVaryings(uint32 primitive) const noexcept
    {
        return ScratchOrNull + Layout.Varyings + usize{primitive} * TRIANGLE_VERTEX_COUNT * Vertex.GetOutputStride();
    }
    [[nodiscard]] uint64& GetTileBits(uint32 tile, uint32 chunk) const noexcept
    {
        return reinterpret_cast<uint64*>(ScratchOrNull + Layout.Bits)[usize{tile} * ChunkCount + chunk];
    }
    [[nodiscard]] uint32* GetTiles() const noexcept
    {
        return reinterpret_cast<uint32*>(ScratchOrNull + Layout.Tiles);
    }
    [[nodiscard]] uint8* GetWorkerData(uint32 worker) const noexcept
    {
        return ScratchOrNull + Layout.Workers + usize{worker} * Layout.Worker.ByteExtent;
    }
};

[[nodiscard]] float32 LoadFloat(const uint8* source) noexcept
{
    float32 value = 0;
    std::memcpy(&value, source, sizeof(value));
    return value;
}

void StoreFloat(uint8* destination, float32 value) noexcept
{
    std::memcpy(destination, &value, sizeof(value));
}

/// Bind the fixed-function side of a draw: buffers, attribute sources and stage links.
void ConnectDraw(const CpuResourceStore& store, DrawContext& inoutContext) noexcept
{
    const CpuRasterDraw& draw = inoutContext.Draw;
    for (const CpuStageFieldRecord& field : draw.VertexOrNull->GetStageFields())
    {
        if (field.Direction == CpuStageDirection::Output)
        {
            inoutContext.PositionOffset =
                field.Interpolation == CpuInterpolation::Position ? field.ByteOffset : inoutContext.PositionOffset;
            continue;
        }
        for (const CpuVertexAttribute& attribute : draw.Attributes)
        {
            if (attribute.Location != field.Location)
            {
                continue;
            }
            const CpuVertexStream& stream = draw.Streams[attribute.Stream];
            ResourceView view;
            LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(store, stream.Resource, view) == true);
            AttributeSource& source = inoutContext.Attributes[inoutContext.AttributeCount++];
            source.DataOrNull =
                CpuResourceStoreAccess::GetData(store, { .Resource = stream.Resource, .Version = stream.ReadVersion }) +
                stream.ByteOffset + attribute.ByteOffset;
            source.Stride = stream.Stride;
            source.InputOffset = field.ByteOffset;
            source.ByteCount = field.ComponentCount * static_cast<uint32>(sizeof(float32));
            source.IsPerInstance = stream.IsPerInstance;
            const usize available = view.ByteExtent - stream.ByteOffset;
            const usize elementEnd = usize{attribute.ByteOffset} + source.ByteCount;
            source.ElementCount = available < elementEnd ? 0 : (available - elementEnd) / stream.Stride + 1;
        }
    }
    for (const CpuStageFieldRecord& input : draw.FragmentOrNull->GetStageFields())
    {
        StageLink& link = inoutContext.Links[inoutContext.LinkCount++];
        link.FragmentOffset = input.ByteOffset;
        link.ComponentCount = input.ComponentCount;
        link.Interpolation = input.Interpolation;
        for (const CpuStageFieldRecord& output : draw.VertexOrNull->GetStageFields())
        {
            const bool isSource = output.Direction == CpuStageDirection::Output && output.Location == input.Location &&
                                  output.Interpolation == input.Interpolation;
            link.VertexOffset = isSource == true ? output.ByteOffset : link.VertexOffset;
        }
    }
    if (draw.Indices.Resource != CpuResource{})
    {
        inoutContext.IndicesOrNull = CpuResourceStoreAccess::GetData(store,
                                                                     {
                                                                         .Resource = draw.Indices.Resource,
                                                                         .Version = draw.Indices.ReadVersion,
                                                                     }) +
                                     draw.Indices.ByteOffset;
    }
}

/// Resolve the vertex number of one corner. The index range was validated, but its values were not.
/// @return Whether the number fits an unsigned 32-bit vertex index.
[[nodiscard]] bool TryGetVertexNumber(const DrawContext& context, uint32 corner, uint64& outNumber) noexcept
{
    const CpuRasterDraw& draw = context.Draw;
    const usize element = usize{draw.FirstVertex} + corner;
    if (context.IndicesOrNull == nullptr)
    {
        outNumber = element;
        return true;
    }
    int64 number = 0;
    if (draw.Indices.Format == CpuIndexFormat::Uint32)
    {
        uint32 index = 0;
        std::memcpy(&index, context.IndicesOrNull + element * sizeof(index), sizeof(index));
        number = index;
    }
    else
    {
        uint16 index = 0;
        std::memcpy(&index, context.IndicesOrNull + element * sizeof(index), sizeof(index));
        number = index;
    }
    number += draw.BaseVertex;
    if (number < 0 || number >= VERTEX_LIMIT)
    {
        return false;
    }
    outNumber = static_cast<uint64>(number);
    return true;
}

/// Copy the attributes of one vertex into its kernel input.
[[nodiscard]] bool
FetchVertex(const DrawContext& context, uint64 primitive, uint32 corner, uint8* inputElement) noexcept
{
    const uint32 instancePrimitiveCount = context.Draw.VertexCount / TRIANGLE_VERTEX_COUNT;
    const uint64 instance = primitive / instancePrimitiveCount + context.Draw.FirstInstance;
    const uint32 drawCorner = static_cast<uint32>(primitive % instancePrimitiveCount) * TRIANGLE_VERTEX_COUNT + corner;
    uint64 vertex = 0;
    if (TryGetVertexNumber(context, drawCorner, vertex) == false)
    {
        return false;
    }
    for (uint32 index = 0; index < context.AttributeCount; ++index)
    {
        const AttributeSource& source = context.Attributes[index];
        const uint64 element = source.IsPerInstance == true ? instance : vertex;
        if (element >= source.ElementCount)
        {
            return false;
        }
        std::memcpy(inputElement + source.InputOffset, source.DataOrNull + element * source.Stride, source.ByteCount);
    }
    return true;
}

/// Mark a prepared triangle in every tile that its bounds touch. Only the chunk's owner writes its words.
void BinPrimitive(const DrawContext& context, const PixelBounds& bounds, uint32 chunk, uint32 bit) noexcept
{
    const TileGrid& grid = context.Grid;
    const uint32 firstColumn = static_cast<uint32>(bounds.MinimumX) / TILE_EXTENT - grid.FirstColumn;
    const uint32 lastColumn = static_cast<uint32>(bounds.MaximumX - 1) / TILE_EXTENT - grid.FirstColumn;
    const uint32 firstRow = static_cast<uint32>(bounds.MinimumY) / TILE_EXTENT - grid.FirstRow;
    const uint32 lastRow = static_cast<uint32>(bounds.MaximumY - 1) / TILE_EXTENT - grid.FirstRow;
    for (uint32 row = firstRow; row <= lastRow; ++row)
    {
        for (uint32 column = firstColumn; column <= lastColumn; ++column)
        {
            context.GetTileBits(row * grid.ColumnCount + column, chunk) |= uint64{1} << bit;
        }
    }
}

[[nodiscard]] StaticArray<ClipPosition, TRIANGLE_VERTEX_COUNT> LoadPositions(const DrawContext& context,
                                                                             uint32 primitive) noexcept
{
    StaticArray<ClipPosition, TRIANGLE_VERTEX_COUNT> positions{};
    const uint8* varyings = context.GetVaryings(primitive) + context.PositionOffset;
    for (uint32 corner = 0; corner < TRIANGLE_VERTEX_COUNT; ++corner)
    {
        for (uint32 component = 0; component < CLIP_COMPONENT_COUNT; ++component)
        {
            positions[corner][component] =
                LoadFloat(varyings + usize{corner} * context.Vertex.GetOutputStride() + component * sizeof(float32));
        }
    }
    return positions;
}

/// Evaluate the vertices of one chunk, then clip, set up and bin its triangles.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) - fixed ParallelWork callback signature
[[nodiscard]] CpuGraphStatus RunVertexChunk(void* contextOrNull, uint64 item, uint32 worker) noexcept
{
    DrawContext& context = *static_cast<DrawContext*>(contextOrNull);
    const uint32 chunk = static_cast<uint32>(item);
    const uint32 first = chunk * CHUNK_PRIMITIVE_COUNT;
    const uint32 count = foundation::math::Min(CHUNK_PRIMITIVE_COUNT, context.PrimitiveCount - first);
    const uint32 vertexCount = count * TRIANGLE_VERTEX_COUNT;
    static_assert(CHUNK_VERTEX_COUNT <= TILE_PIXEL_COUNT, "Vertex inputs share the fragment input storage.");
    uint8* inputs = context.GetWorkerData(worker) + context.Layout.Worker.Inputs;
    const uint32 inputStride = context.Vertex.GetInputStride();
    for (uint32 vertex = 0; vertex < vertexCount; ++vertex)
    {
        const uint64 primitive = context.FirstPrimitive + first + vertex / TRIANGLE_VERTEX_COUNT;
        if (FetchVertex(context, primitive, vertex % TRIANGLE_VERTEX_COUNT, inputs + usize{vertex} * inputStride) ==
            false)
        {
            context.Counters.AccessFailureCount.fetch_add(1, std::memory_order_relaxed);
            return CpuGraphStatus::AccessViolation;
        }
    }
    alignas(CPU_BINDING_ALIGNMENT) GlobalBlock globals = context.VertexGlobals;
    StoreGlobalSlot(globals, *context.Vertex.InputOrNull, inputs, vertexCount);
    StoreGlobalSlot(globals, *context.Vertex.OutputOrNull, context.GetVaryings(first), vertexCount);
    CpuGroupRange groups;
    groups.End[0] = vertexCount;
    groups.End[1] = 1;
    groups.End[2] = 1;
    const CpuGraphStatus status =
        CallKernel(context.Draw.VertexOrNull->GetEntryPoints(), groups, globals.GetData(), context.Counters);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    uint32 nonFiniteCount = 0;
    for (uint32 index = 0; index < count; ++index)
    {
        PrimitiveSetup& setup = context.GetSetups()[first + index];
        const SetupOutcome outcome =
            PrepareTriangle(LoadPositions(context, first + index), context.Viewport, context.Draw.State, setup);
        nonFiniteCount += outcome == SetupOutcome::NonFinite ? 1U : 0U;
        if (outcome == SetupOutcome::Ready)
        {
            BinPrimitive(context, setup.Bounds, chunk, index);
        }
    }
    if (nonFiniteCount != 0)
    {
        context.NonFinitePrimitiveCount.fetch_add(nonFiniteCount, std::memory_order_relaxed);
    }
    return CpuGraphStatus::Success;
}

[[nodiscard]] bool IsDepthAccepted(CpuDepthCompare compare, float32 fragment, float32 stored) noexcept
{
    switch (compare)
    {
        case CpuDepthCompare::Never:
            return false;
        case CpuDepthCompare::Less:
            return fragment < stored;
        case CpuDepthCompare::LessEqual:
            return fragment <= stored;
        case CpuDepthCompare::Equal:
            return fragment == stored;
        case CpuDepthCompare::Greater:
            return fragment > stored;
        case CpuDepthCompare::GreaterEqual:
            return fragment >= stored;
        case CpuDepthCompare::Always:
            return true;
    }
    return false;
}

/// Keep the samples that pass the depth test. No fragment kernel can change its depth, so testing before shading is
/// equivalent to testing after it.
[[nodiscard]] uint32 FilterByDepth(const DrawContext& context, CoveredSample* samples, uint32 sampleCount) noexcept
{
    uint32 acceptedCount = 0;
    for (uint32 index = 0; index < sampleCount; ++index)
    {
        const CoveredSample sample = samples[index];
        const float32 stored = LoadFloat(context.Depth.GetTexel(sample.X, sample.Y));
        if (IsDepthAccepted(context.Draw.State.DepthCompare, sample.Depth, stored) == true)
        {
            samples[acceptedCount++] = sample;
        }
    }
    return acceptedCount;
}

/// Interpolate every linked field of one fragment.
void AssembleFragment(const DrawContext& context,
                      const PrimitiveSetup& setup,
                      const uint8* varyings,
                      const CoveredSample& sample,
                      uint8* inputElement) noexcept
{
    const PerspectiveWeights weights = GetPerspectiveWeights(setup, sample);
    const usize vertexStride = context.Vertex.GetOutputStride();
    for (uint32 index = 0; index < context.LinkCount; ++index)
    {
        const StageLink& link = context.Links[index];
        uint8* destination = inputElement + link.FragmentOffset;
        if (link.Interpolation == CpuInterpolation::Position)
        {
            // GraphicsRhi fragments receive 1/W on Vulkan, Metal and WebGPU.
            const StaticArray<float32, CLIP_COMPONENT_COUNT> position{{static_cast<float32>(sample.X + PIXEL_CENTER),
                                                                       static_cast<float32>(sample.Y + PIXEL_CENTER),
                                                                       sample.Depth,
                                                                       static_cast<float32>(weights.InverseW)}};
            std::memcpy(destination, position.GetData(), sizeof(position));
            continue;
        }
        const uint8* source = varyings + link.VertexOffset;
        if (link.Interpolation == CpuInterpolation::Flat)
        {
            std::memcpy(destination, source, link.ComponentCount * sizeof(float32));
            continue;
        }
        for (uint32 component = 0; component < link.ComponentCount; ++component)
        {
            const usize offset = component * sizeof(float32);
            const float64 first = static_cast<float64>(LoadFloat(source + offset));
            const float64 second = static_cast<float64>(LoadFloat(source + vertexStride + offset));
            const float64 third = static_cast<float64>(LoadFloat(source + 2 * vertexStride + offset));
            // Differences from the first vertex reproduce a constant attribute exactly.
            const float64 value = first + weights.Second * (second - first) + weights.Third * (third - first);
            StoreFloat(destination + offset, static_cast<float32>(value));
        }
    }
}

/// Convert, optionally blend and store one fragment color.
void WriteColor(const DrawContext& context, const CoveredSample& sample, const uint8* color) noexcept
{
    const TargetSurface& target = context.Color;
    uint8* destination = target.GetTexel(sample.X, sample.Y);
    TexelWords texel{};
    std::memcpy(texel.GetData(), color, COLOR_BYTES);
    if (context.Draw.State.Blend == CpuBlendMode::Premultiplied)
    {
        const bool isNormalized = target.Texture.Format == CpuTextureFormat::Rgba8Unorm;
        const TexelWords stored = DecodeTexel(target.Texture.Format, destination);
        StaticArray<float32, CPU_COLOR_COMPONENT_COUNT> source{};
        for (uint32 component = 0; component < CPU_COLOR_COMPONENT_COUNT; ++component)
        {
            const float32 value = GetFloat(texel[component]);
            // A normalized attachment clamps the source before it blends. The first comparison sends NaN to zero.
            const float32 clamped = (value > 0) == false ? 0.0F : foundation::math::Min(value, 1.0F);
            source[component] = isNormalized == true ? clamped : value;
        }
        const float32 storedScale = 1.0F - source[ALPHA_COMPONENT];
        for (uint32 component = 0; component < CPU_COLOR_COMPONENT_COUNT; ++component)
        {
            texel[component] = GetBits(source[component] + GetFloat(stored[component]) * storedScale);
        }
    }
    EncodeTexel(target.Texture.Format, texel, destination);
}

/// Shade the pixels of one triangle in one tile and store the covered results.
[[nodiscard]] CpuGraphStatus ShadePrimitive(DrawContext& inoutContext,
                                            uint32 primitive,
                                            const PixelBounds& bounds,
                                            uint8* workerData,
                                            GlobalBlock& inoutGlobals) noexcept
{
    const PrimitiveSetup& setup = inoutContext.GetSetups()[primitive];
    const WorkerLayout& layout = inoutContext.Layout.Worker;
    CoveredSample* samples = reinterpret_cast<CoveredSample*>(workerData + layout.Samples);
    const uint32 coveredCount = CollectCoverage(setup, bounds, {samples, TILE_PIXEL_COUNT});
    const uint32 fragmentCount = FilterByDepth(inoutContext, samples, coveredCount);
    if (fragmentCount == 0)
    {
        return CpuGraphStatus::Success;
    }
    const StageLayout& stage = inoutContext.Fragment;
    uint8* inputs = workerData + layout.Inputs;
    uint8* colors = workerData + layout.Colors;
    uint8* coverage = workerData + layout.Coverage;
    const uint8* varyings = inoutContext.GetVaryings(primitive);
    for (uint32 index = 0; index < fragmentCount; ++index)
    {
        AssembleFragment(inoutContext, setup, varyings, samples[index], inputs + usize{index} * stage.GetInputStride());
    }
    StoreGlobalSlot(inoutGlobals, *stage.InputOrNull, inputs, fragmentCount);
    StoreGlobalSlot(inoutGlobals, *stage.CoverageOrNull, coverage, fragmentCount);
    if (stage.OutputOrNull != nullptr)
    {
        StoreGlobalSlot(inoutGlobals, *stage.OutputOrNull, colors, fragmentCount);
    }
    CpuGroupRange groups;
    groups.End[0] = fragmentCount;
    groups.End[1] = 1;
    groups.End[2] = 1;
    const CpuGraphStatus status = CallKernel(inoutContext.Draw.FragmentOrNull->GetEntryPoints(),
                                             groups,
                                             inoutGlobals.GetData(),
                                             inoutContext.Counters);
    inoutContext.FragmentCount.fetch_add(fragmentCount, std::memory_order_relaxed);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    for (uint32 index = 0; index < fragmentCount; ++index)
    {
        uint32 isCovered = 0;
        std::memcpy(&isCovered, coverage + index * sizeof(isCovered), sizeof(isCovered));
        if (isCovered == 0)
        {
            continue;
        }
        const CoveredSample& sample = samples[index];
        if (inoutContext.Draw.State.ShouldWriteDepth == true)
        {
            StoreFloat(inoutContext.Depth.GetTexel(sample.X, sample.Y), sample.Depth);
        }
        if (inoutContext.Color.DataOrNull != nullptr)
        {
            WriteColor(inoutContext, sample, colors + index * COLOR_BYTES);
        }
    }
    return CpuGraphStatus::Success;
}

/// Shade every triangle of one tile in draw order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters) - fixed ParallelWork callback signature
[[nodiscard]] CpuGraphStatus RunTile(void* contextOrNull, uint64 item, uint32 worker) noexcept
{
    DrawContext& context = *static_cast<DrawContext*>(contextOrNull);
    const uint32 tile = context.GetTiles()[item];
    const PixelBounds bounds = context.Grid.GetBounds(tile);
    uint8* workerData = context.GetWorkerData(worker);
    alignas(CPU_BINDING_ALIGNMENT) GlobalBlock globals = context.FragmentGlobals;
    for (uint32 chunk = 0; chunk < context.ChunkCount; ++chunk)
    {
        uint64 bits = context.GetTileBits(tile, chunk);
        for (uint32 bit = 0; bits != 0; ++bit, bits >>= 1)
        {
            if (bits % 2U == 0)
            {
                continue;
            }
            const CpuGraphStatus status =
                ShadePrimitive(context, chunk * CHUNK_PRIMITIVE_COUNT + bit, bounds, workerData, globals);
            if (status != CpuGraphStatus::Success)
            {
                return status;
            }
        }
    }
    return CpuGraphStatus::Success;
}

/// List the tiles that contain a triangle of the current batch.
[[nodiscard]] uint32 CollectTiles(const DrawContext& context) noexcept
{
    uint32 count = 0;
    for (uint32 tile = 0; tile < context.Grid.GetTileCount(); ++tile)
    {
        uint64 bits = 0;
        for (uint32 chunk = 0; chunk < context.ChunkCount; ++chunk)
        {
            bits |= context.GetTileBits(tile, chunk);
        }
        if (bits != 0)
        {
            context.GetTiles()[count++] = tile;
        }
    }
    return count;
}

/// Workers and cancellation of one pass.
struct PassRunner final
{
    const CpuCancellation& Cancellation;
    JobGraph& Graph;
    JobSystem* JobSystemOrNull = nullptr;
    CpuExecutionReport& Report;

    [[nodiscard]] CpuGraphStatus
    Run(CpuGraphStatus (*runItem)(void*, uint64, uint32) noexcept, DrawContext& inoutContext, uint32 itemCount) noexcept
    {
        const ParallelWork work
        {
            .RunItem = runItem,
            .ContextOrNull = &inoutContext,
            .ItemCount = itemCount,
            .Cancellation = Cancellation,
        };
        const ParallelResult result = RunParallel(work, Graph, JobSystemOrNull);
        Report.RangeCount += result.CompletedItemCount;
        Report.MaxJobCount = foundation::math::Max(Report.MaxJobCount, result.JobCount);
        return result.Status;
    }
};

/// Run a bound draw in batches of bounded size.
[[nodiscard]] CpuGraphStatus RunBatches(DrawContext& inoutContext, PassRunner& inoutRunner) noexcept
{
    const uint64 drawPrimitiveCount = GetPrimitiveCount(inoutContext.Draw);
    CpuGraphStatus status = CpuGraphStatus::Success;
    while (inoutContext.FirstPrimitive < drawPrimitiveCount && status == CpuGraphStatus::Success)
    {
        inoutContext.PrimitiveCount =
            static_cast<uint32>(foundation::math::Min(drawPrimitiveCount - inoutContext.FirstPrimitive,
                                                      uint64{inoutContext.Layout.BatchPrimitiveCount}));
        inoutContext.ChunkCount = (inoutContext.PrimitiveCount + CHUNK_PRIMITIVE_COUNT - 1) / CHUNK_PRIMITIVE_COUNT;
        std::memset(&inoutContext.GetTileBits(0, 0),
                    0,
                    usize{inoutContext.Grid.GetTileCount()} * inoutContext.ChunkCount * sizeof(uint64));
        status = inoutRunner.Run(RunVertexChunk, inoutContext, inoutContext.ChunkCount);
        if (status != CpuGraphStatus::Success)
        {
            break;
        }
        inoutRunner.Report.PrimitiveCount += inoutContext.PrimitiveCount;
        const uint32 tileCount = CollectTiles(inoutContext);
        if (tileCount != 0)
        {
            status = inoutRunner.Run(RunTile, inoutContext, tileCount);
        }
        inoutContext.FirstPrimitive += inoutContext.PrimitiveCount;
    }
    return status;
}

/// Versions that a color or depth attachment loads and produces.
struct AttachmentVersions final
{
    CpuResource Resource = {};
    uint32 Read = CPU_NO_VERSION;
    uint32 Write = CPU_NO_VERSION;
};

/// Give an attachment its storage. A cleared attachment holds the encoded clear value in every texel.
[[nodiscard]] CpuGraphStatus BeginTarget(CpuResourceStore& inoutStore,
                                         const AttachmentVersions& versions,
                                         const TexelWords& clear,
                                         TargetSurface& outSurface) noexcept
{
    ResourceView view;
    LUDUS_REQUIRE(CpuResourceStoreAccess::FindResource(inoutStore, versions.Resource, view) == true);
    outSurface.Texture = view.Texture;
    outSurface.TexelBytes = GetCpuTexelBytes(view.Texture.Format);
    if (versions.Write == CPU_NO_VERSION)
    {
        // A read-only attachment. PlanRasterPass rejected every draw that would write it.
        outSurface.DataOrNull =
            CpuResourceStoreAccess::GetData(inoutStore, { .Resource = versions.Resource, .Version = versions.Read });
        return CpuGraphStatus::Success;
    }
    const CpuResourceVersion version{ .Resource = versions.Resource, .Version = versions.Write };
    const CpuGraphStatus status = CpuResourceStoreAccess::BeginWrite(inoutStore, version, versions.Read);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    outSurface.DataOrNull = CpuResourceStoreAccess::GetData(inoutStore, version);
    if (versions.Read == CPU_NO_VERSION)
    {
        const usize rowBytes = usize{view.Texture.Width} * outSurface.TexelBytes;
        for (uint32 x = 0; x < view.Texture.Width; ++x)
        {
            EncodeTexel(view.Texture.Format, clear, outSurface.DataOrNull + usize{x} * outSurface.TexelBytes);
        }
        for (uint32 y = 1; y < view.Texture.Height; ++y)
        {
            std::memcpy(outSurface.DataOrNull + y * rowBytes, outSurface.DataOrNull, rowBytes);
        }
    }
    return CpuGraphStatus::Success;
}

/// End the use of an optional version.
void EndVersion(CpuResourceStore& inoutStore, CpuResource resource, uint32 version) noexcept
{
    if (version != CPU_NO_VERSION)
    {
        CpuResourceStoreAccess::EndUse(inoutStore, { .Resource = resource, .Version = version });
    }
}

void EndRasterUses(CpuResourceStore& inoutStore, const CpuRasterPass& pass) noexcept
{
    for (const CpuRasterDraw& draw : pass.Draws)
    {
        EndKernelUses(inoutStore, draw.VertexBindings);
        EndKernelUses(inoutStore, draw.FragmentBindings);
        for (const CpuVertexStream& stream : draw.Streams)
        {
            EndVersion(inoutStore, stream.Resource, stream.ReadVersion);
        }
        if (draw.Indices.Resource != CpuResource{})
        {
            EndVersion(inoutStore, draw.Indices.Resource, draw.Indices.ReadVersion);
        }
    }
    if (pass.ColorOrNull != nullptr)
    {
        EndVersion(inoutStore, pass.ColorOrNull->Resource, pass.ColorOrNull->ReadVersion);
        EndVersion(inoutStore, pass.ColorOrNull->Resource, pass.ColorOrNull->WriteVersion);
    }
    EndVersion(inoutStore, pass.Depth.Resource, pass.Depth.ReadVersion);
    EndVersion(inoutStore, pass.Depth.Resource, pass.Depth.WriteVersion);
}

/// Attachments and working storage that every draw of the pass shares.
struct PassStorage final
{
    TileGrid Grid;
    ScratchLayout Layout{};
    TargetSurface Color{};
    TargetSurface Depth{};
    uint8* ScratchOrNull = nullptr;
};

[[nodiscard]] CpuGraphStatus RunDraw(CpuResourceStore& inoutStore,
                                     const CpuRasterPass& pass,
                                     const CpuRasterDraw& draw,
                                     const PassStorage& storage,
                                     PassRunner& inoutRunner) noexcept
{
    CpuExecutionReport& report = inoutRunner.Report;
    BoundKernel vertex(inoutStore);
    CpuGraphStatus status = vertex.Bind(*draw.VertexOrNull, draw.VertexBindings, report.FailedBinding);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    BoundKernel fragment(inoutStore);
    status = fragment.Bind(*draw.FragmentOrNull, draw.FragmentBindings, report.FailedBinding);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    DrawContext context
    {
        .Draw = draw,
        .Viewport = pass.Viewport,
        .Grid = storage.Grid,
        .Layout = storage.Layout,
        .Color = storage.Color,
        .Depth = storage.Depth,
        .VertexGlobals = vertex.GetGlobals(),
        .FragmentGlobals = fragment.GetGlobals(),
        .ScratchOrNull = storage.ScratchOrNull,
        .Vertex = StageLayout(*draw.VertexOrNull),
        .Fragment = StageLayout(*draw.FragmentOrNull),
    };
    ConnectDraw(inoutStore, context);
    status = RunBatches(context, inoutRunner);
    ReportKernelCounters(context.Counters, report);
    report.NonFinitePrimitiveCount += context.NonFinitePrimitiveCount.load(std::memory_order_relaxed);
    report.FragmentCount += context.FragmentCount.load(std::memory_order_relaxed);
    return status;
}
} // namespace

CpuGraphStatus RunRasterPass(CpuResourceStore& inoutStore,
                             const CpuRasterPass& pass,
                             const CpuCancellation& cancellation,
                             JobGraph& inoutJobGraph,
                             JobSystem* jobSystemOrNull,
                             CpuExecutionReport& inoutReport) noexcept
{
    PassStorage storage{ .Grid = TileGrid(pass.Viewport) };
    if (pass.ColorOrNull != nullptr)
    {
        const CpuColorAttachment& color = *pass.ColorOrNull;
        TexelWords clear{};
        for (uint32 component = 0; component < CPU_COLOR_COMPONENT_COUNT; ++component)
        {
            clear[component] = GetBits(color.ClearColor[component]);
        }
        const CpuGraphStatus status =
            BeginTarget(inoutStore, {color.Resource, color.ReadVersion, color.WriteVersion}, clear, storage.Color);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    const TexelWords clearDepth{{GetBits(pass.Depth.ClearDepth)}};
    CpuGraphStatus status = BeginTarget(inoutStore,
                                        {pass.Depth.Resource, pass.Depth.ReadVersion, pass.Depth.WriteVersion},
                                        clearDepth,
                                        storage.Depth);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    ScratchLease scratch(inoutStore);
    if (pass.Draws.GetSize() != 0)
    {
        const uint32 workerCount = GetParallelJobCount(jobSystemOrNull, MAX_PARALLEL_JOBS);
        status = MakeScratchLayout(pass, storage.Grid.GetTileCount(), workerCount, storage.Layout);
        if (status == CpuGraphStatus::Success)
        {
            status = scratch.Acquire(storage.Layout.ByteExtent);
        }
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
        storage.ScratchOrNull = scratch.GetData();
    }
    PassRunner runner
    {
        .Cancellation = cancellation,
        .Graph = inoutJobGraph,
        .JobSystemOrNull = jobSystemOrNull,
        .Report = inoutReport,
    };
    for (uint32 index = 0; index < pass.Draws.GetSize(); ++index)
    {
        status = RunDraw(inoutStore, pass, pass.Draws[index], storage, runner);
        if (status != CpuGraphStatus::Success)
        {
            inoutReport.FailedDraw = index;
            return status;
        }
    }
    EndRasterUses(inoutStore, pass);
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::render_graph_cpu::internal
