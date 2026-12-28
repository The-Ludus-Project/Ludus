#pragma once

#include "kernel_fixture.hpp"

#include <ludus/foundation/threading/jobs.hpp>

namespace ludus::graphics::render_graph_cpu::tests
{
/// Vertex buffer element: a clip position, a perspective float2 and a flat identity.
struct RasterVertex final
{
    float32 Position[4] = {};
    float32 Uv[2] = {};
    float32 Identity = 0;
};

/// Vertex kernel output, in the order of MakeRasterVertexWriter.
struct RasterVarying final
{
    float32 PositionClip[4];
    float32 Uv[2];
    float32 Identity;
};

/// Fragment kernel input. Its order differs from the vertex output, because stages link by location.
struct RasterFragment final
{
    float32 Identity;
    float32 PositionPixel[4];
    float32 Uv[2];
};

struct FragmentGlobals final
{
    BufferSlot<const RasterFragment> Input;
    BufferSlot<float32[4]> Color;
    BufferSlot<uint32> Coverage;
};

struct VertexGlobals final
{
    BufferSlot<const RasterVertex> Input;
    BufferSlot<RasterVarying> Output;
};

/// Fragment identity that discards the fragment, and one that reports an access failure.
inline constexpr float32 DISCARDED_IDENTITY = 1000;
inline constexpr float32 FAILING_IDENTITY = 2000;

inline void RunRasterVertex(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const VertexGlobals& bound = *static_cast<const VertexGlobals*>(globals);
    for (uint32 index = groups.Start[0]; index < groups.End[0]; ++index)
    {
        std::memcpy(&bound.Output.Data[index], &bound.Input.Data[index], sizeof(RasterVarying));
    }
}

/// Return the interpolated float2, the flat identity and the interpolated one over W.
inline void RunShowVaryings(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const FragmentGlobals& bound = *static_cast<const FragmentGlobals*>(globals);
    for (uint32 index = groups.Start[0]; index < groups.End[0]; ++index)
    {
        const RasterFragment& input = bound.Input.Data[index];
        tAccessFailures += input.Identity == FAILING_IDENTITY ? 1U : 0U;
        bound.Color.Data[index][0] = input.Uv[0];
        bound.Color.Data[index][1] = input.Uv[1];
        bound.Color.Data[index][2] = input.Identity;
        bound.Color.Data[index][3] = input.PositionPixel[3];
        bound.Coverage.Data[index] = input.Identity == DISCARDED_IDENTITY ? 0U : 1U;
    }
}

/// Return the fragment position.
inline void RunShowPosition(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const FragmentGlobals& bound = *static_cast<const FragmentGlobals*>(globals);
    for (uint32 index = groups.Start[0]; index < groups.End[0]; ++index)
    {
        std::memcpy(bound.Color.Data[index], bound.Input.Data[index].PositionPixel, 4 * sizeof(float32));
        bound.Coverage.Data[index] = 1;
    }
}

/// Return one with a zero alpha, so premultiplied blending counts the fragments of a pixel.
inline void RunCountFragments(void* range, void* /*entryParametersOrNull*/, void* globals)
{
    const CpuGroupRange& groups = *static_cast<const CpuGroupRange*>(range);
    const FragmentGlobals& bound = *static_cast<const FragmentGlobals*>(globals);
    for (uint32 index = groups.Start[0]; index < groups.End[0]; ++index)
    {
        const float32 color[] = {1, 0, 0, 0};
        std::memcpy(bound.Color.Data[index], color, sizeof(color));
        bound.Coverage.Data[index] = 1;
    }
}

[[nodiscard]] inline LayoutWriter MakeRasterVertexWriter()
{
    constexpr CpuStageDirection INPUT = CpuStageDirection::Input;
    constexpr CpuStageDirection OUTPUT = CpuStageDirection::Output;
    LayoutWriter writer;
    writer.SetStage(CpuStage::Vertex)
        .AddBuffer("inputValues", CpuParameterKind::StageInput, CpuResourceAccess::Read, sizeof(RasterVertex))
        .AddBuffer("outputValues", CpuParameterKind::StageOutput, CpuResourceAccess::ReadWrite, sizeof(RasterVarying))
        .AddField({ .Direction = INPUT, .ComponentCount = 4 })
        .AddField({ .Direction = INPUT, .Location = 1, .ByteOffset = 16, .ComponentCount = 2 })
        .AddField({ .Direction = INPUT, .Location = 2, .ByteOffset = 24, .ComponentCount = 1 })
        .AddField({ .Direction = OUTPUT, .Interpolation = CpuInterpolation::Position, .ComponentCount = 4 })
        .AddField(
        {
            .Direction = OUTPUT,
            .Interpolation = CpuInterpolation::Perspective,
            .Location = 0,
            .ByteOffset = 16,
            .ComponentCount = 2,
        })
        .AddField(
        {
            .Direction = OUTPUT,
            .Interpolation = CpuInterpolation::Flat,
            .Location = 1,
            .ByteOffset = 24,
            .ComponentCount = 1,
        });
    return writer;
}

[[nodiscard]] inline LayoutWriter MakeRasterFragmentWriter()
{
    LayoutWriter writer;
    writer.SetStage(CpuStage::Fragment)
        .AddBuffer("inputValues", CpuParameterKind::StageInput, CpuResourceAccess::Read, sizeof(RasterFragment))
        .AddBuffer("outputValues", CpuParameterKind::StageOutput, CpuResourceAccess::ReadWrite, 16)
        .AddBuffer("coverageValues", CpuParameterKind::StageCoverage, CpuResourceAccess::ReadWrite, 4)
        .AddField({ .Interpolation = CpuInterpolation::Flat, .Location = 1, .ComponentCount = 1 })
        .AddField({ .Interpolation = CpuInterpolation::Position, .ByteOffset = 4, .ComponentCount = 4 })
        .AddField({ .Interpolation = CpuInterpolation::Perspective, .ByteOffset = 20, .ComponentCount = 2 });
    return writer;
}

/// Store, executor, kernels and a color and depth attachment of one size.
struct RasterFixture final
{
    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    CpuExecutionReport Report;
    CpuKernel Vertex = MakeRasterVertexWriter().MakeKernel(RunRasterVertex);
    CpuKernel ShowVaryings = MakeRasterFragmentWriter().MakeKernel(RunShowVaryings);
    CpuKernel ShowPosition = MakeRasterFragmentWriter().MakeKernel(RunShowPosition);
    CpuKernel CountFragments = MakeRasterFragmentWriter().MakeKernel(RunCountFragments);
    CpuVertexAttribute Attributes[3] = {{ .Location = 0, .Stream = 0, .ByteOffset = 0, .ComponentCount = 4 },
                                        { .Location = 1, .Stream = 0, .ByteOffset = 16, .ComponentCount = 2 },
                                        { .Location = 2, .Stream = 0, .ByteOffset = 24, .ComponentCount = 1 }};
    CpuVertexStream Stream;
    uint32 Width = 0;
    uint32 Height = 0;
    CpuColorAttachment Color;
    CpuRasterPass Pass;
    foundation::threading::JobSystem* JobSystemOrNull = nullptr;

    RasterFixture(uint32 width, uint32 height, CpuTextureFormat format = CpuTextureFormat::Rgba32Float)
        : Width(width), Height(height)
    {
        REQUIRE(Store.Initialize({ .MaxRetainedBytes = 0 }) == CpuGraphStatus::Success);
        REQUIRE(Executor.Initialize() == CpuGraphStatus::Success);
        REQUIRE(Store.CreateTexture({ .Format = format, .Width = width, .Height = height }, Color.Resource) ==
                CpuGraphStatus::Success);
        REQUIRE(Store.CreateTexture({ .Format = CpuTextureFormat::Depth32Float, .Width = width, .Height = height },
                                    Pass.Depth.Resource) == CpuGraphStatus::Success);
        Color.WriteVersion = 1;
        Pass.Depth.WriteVersion = 1;
        Pass.ColorOrNull = &Color;
        Pass.Viewport = { .Width = width, .Height = height };
    }
    RasterFixture(const RasterFixture&) = delete;
    RasterFixture& operator=(const RasterFixture&) = delete;
    RasterFixture(RasterFixture&&) = delete;
    RasterFixture& operator=(RasterFixture&&) = delete;
    ~RasterFixture() = default;

    void SetVertices(const Array<RasterVertex>& vertices)
    {
        const CpuResourceVersion version = WriteBuffer(Store, vertices);
        Stream = { .Resource = version.Resource, .ReadVersion = version.Version, .Stride = sizeof(RasterVertex) };
    }

    [[nodiscard]] CpuRasterDraw MakeDraw(const CpuKernel& fragment, uint32 vertexCount) const
    {
        return
        {
            .VertexOrNull = &Vertex,
            .FragmentOrNull = &fragment,
            .Streams = {&Stream, 1},
            .Attributes = Attributes,
            .VertexCount = vertexCount,
        };
    }

    /// Run the draws as one pass and export the attachments that it writes.
    [[nodiscard]] CpuGraphStatus Run(BorrowedView<const CpuRasterDraw> draws)
    {
        Pass.Draws = draws;
        CpuPass pass;
        pass.RasterOrNull = &Pass;
        const CpuResourceVersion exports[] = {{Pass.Depth.Resource, Pass.Depth.WriteVersion},
                                              {Color.Resource, Color.WriteVersion}};
        const bool hasDepth = Pass.Depth.WriteVersion != CPU_NO_VERSION;
        const bool hasColor = Pass.ColorOrNull != nullptr;
        const usize count = (hasDepth == true ? 1U : 0U) + (hasColor == true ? 1U : 0U);
        return Executor.Execute(Store,
                                {
                                    .Passes = {&pass, 1},
                                    .Exports = {exports + (hasDepth == true ? 0 : 1), count},
                                    .JobSystemOrNull = JobSystemOrNull,
                                },
                                Report);
    }

    [[nodiscard]] Array<float32> ReadColors() const
    {
        return ReadVersion<float32>(Store, {Color.Resource, Color.WriteVersion}, usize{Width} * Height * 4);
    }

    [[nodiscard]] Array<float32> ReadDepths() const
    {
        return ReadVersion<float32>(Store, {Pass.Depth.Resource, Pass.Depth.WriteVersion}, usize{Width} * Height);
    }

    /// Clip position of a pixel-space point with the given depth and W.
    // NOLINTBEGIN(bugprone-easily-swappable-parameters) - conventional X, Y, depth, W order
    [[nodiscard]] RasterVertex
    MakeVertex(float32 x, float32 y, float32 depth = 0.5F, float32 w = 1, float32 identity = 1) const
    {
        const float32 u = (x - static_cast<float32>(Pass.Viewport.X)) / static_cast<float32>(Pass.Viewport.Width);
        const float32 v = (y - static_cast<float32>(Pass.Viewport.Y)) / static_cast<float32>(Pass.Viewport.Height);
        RasterVertex vertex;
        vertex.Position[0] = (2 * u - 1) * w;
        vertex.Position[1] = (1 - 2 * v) * w;
        vertex.Position[2] = depth * w;
        vertex.Position[3] = w;
        vertex.Uv[0] = x;
        vertex.Uv[1] = y;
        vertex.Identity = identity;
        return vertex;
    }
    // NOLINTEND(bugprone-easily-swappable-parameters)
};

inline void AddTriangle(Array<RasterVertex>& inoutVertices, const RasterVertex (&vertices)[3])
{
    for (const RasterVertex& vertex : vertices)
    {
        REQUIRE(inoutVertices.TryAdd(vertex) == true);
    }
}

/// Add a pixel-space rectangle as two triangles that turn counterclockwise with Y up.
inline void AddRectangle(Array<RasterVertex>& inoutVertices,
                         const RasterFixture& fixture,
                         const float32 (&bounds)[4],
                         float32 depth,
                         float32 identity)
{
    const RasterVertex topLeft = fixture.MakeVertex(bounds[0], bounds[1], depth, 1, identity);
    const RasterVertex topRight = fixture.MakeVertex(bounds[2], bounds[1], depth, 1, identity);
    const RasterVertex bottomLeft = fixture.MakeVertex(bounds[0], bounds[3], depth, 1, identity);
    const RasterVertex bottomRight = fixture.MakeVertex(bounds[2], bounds[3], depth, 1, identity);
    AddTriangle(inoutVertices, {topLeft, bottomLeft, bottomRight});
    AddTriangle(inoutVertices, {topLeft, bottomRight, topRight});
}

/// Small deterministic generator for test geometry.
class TestRandom final
{
public:
    [[nodiscard]] float32 GetFloat(float32 minimum, float32 maximum)
    {
        mState = mState * 1664525U + 1013904223U;
        return minimum + (maximum - minimum) * static_cast<float32>(mState >> 8U) / 16777216.0F;
    }

private:
    uint32 mState = 1;
};
} // namespace ludus::graphics::render_graph_cpu::tests
