#include "kernel_fixture.hpp"

namespace
{
using namespace ludus::graphics::render_graph_cpu;
using namespace ludus::graphics::render_graph_cpu::tests;

void RunNothing(void* /*range*/, void* /*entryParametersOrNull*/, void* /*globals*/) {}

[[nodiscard]] LayoutWriter MakeWriter()
{
    LayoutWriter writer;
    writer.AddBuffer("constants", CpuParameterKind::ConstantBuffer, CpuResourceAccess::Constant, 32)
        .AddBuffer("source", CpuParameterKind::StructuredBuffer, CpuResourceAccess::Read, 16)
        .AddTexture("image", CpuParameterKind::StorageTexture2D, CpuComponentType::Float32, 4)
        .AddSampler("linearClamp");
    return writer;
}

[[nodiscard]] CpuGraphStatus TryPrepare(const LayoutWriter& writer)
{
    CpuKernel kernel;
    const Array<uint8> bytes = writer.Encode();
    return kernel.Prepare({bytes.GetData(), bytes.GetSize()},
                          { .MainOrNull = RunNothing, .TakeAccessFailuresOrNull = TakeTestFailures });
}
} // namespace

TEST_CASE("A kernel layout decodes with named parameters", "[render-graph-cpu][kernel]")
{
    LayoutWriter writer = MakeWriter();
    writer.SetGroupSize({8, 4, 2});
    const CpuKernel kernel = writer.MakeKernel(RunNothing);
    CHECK(kernel.IsPrepared() == true);
    CHECK(kernel.GetHeader().GroupSize[1] == 4);
    REQUIRE(kernel.GetParameters().GetSize() == 4);
    CHECK(kernel.GetParameters()[1].ElementStride == 16);
    uint32 index = 99;
    CHECK(kernel.FindParameter("image", index) == true);
    CHECK(index == 2);
    CHECK(kernel.FindParameter("imag", index) == false);
    CHECK(kernel.FindParameter("images", index) == false);
    CHECK(index == 2);
}

TEST_CASE("Every truncation and trailing byte of a layout is rejected", "[render-graph-cpu][kernel]")
{
    Array<uint8> bytes = MakeWriter().Encode();
    CpuKernel kernel;
    const CpuKernelEntryPoints entryPoints{ .MainOrNull = RunNothing, .TakeAccessFailuresOrNull = TakeTestFailures };
    for (usize size = 0; size < bytes.GetSize(); ++size)
    {
        REQUIRE(kernel.Prepare({bytes.GetData(), size}, entryPoints) == CpuGraphStatus::InvalidLayout);
    }
    CHECK(kernel.IsPrepared() == false);
    REQUIRE(bytes.TryAdd(0) == true);
    CHECK(kernel.Prepare({bytes.GetData(), bytes.GetSize()}, entryPoints) == CpuGraphStatus::InvalidLayout);
    CHECK(kernel.Prepare({bytes.GetData(), bytes.GetSize() - 1}, { .MainOrNull = RunNothing }) ==
          CpuGraphStatus::InvalidArgument);
    CHECK(kernel.Prepare({nullptr, 4}, entryPoints) == CpuGraphStatus::InvalidArgument);
}

TEST_CASE("Malformed layout headers and records are rejected", "[render-graph-cpu][kernel]")
{
    LayoutWriter writer = MakeWriter();
    REQUIRE(TryPrepare(writer) == CpuGraphStatus::Success);
    SECTION("identity")
    {
        writer.Header.Magic ^= 1;
    }
    SECTION("version")
    {
        ++writer.Header.Version;
    }
    SECTION("adapter")
    {
        ++writer.Header.AdapterVersion;
    }
    SECTION("pointer width")
    {
        writer.Header.PointerBytes = 12 - writer.Header.PointerBytes;
    }
    SECTION("group size")
    {
        writer.Header.GroupSize[2] = 0;
    }
    SECTION("stage")
    {
        writer.Header.Stage = static_cast<CpuStage>(3);
    }
    SECTION("compute kernel with stage fields")
    {
        static_cast<void>(writer.AddField({ .ComponentCount = 1 }));
    }
    SECTION("compute kernel with a stage buffer")
    {
        writer.Parameters[1].Kind = CpuParameterKind::StageInput;
        writer.Parameters[1].Access = CpuResourceAccess::Read;
    }
    SECTION("raster kernel without stage buffers")
    {
        writer.Header.Stage = CpuStage::Vertex;
    }
    SECTION("global extent")
    {
        writer.Header.GlobalBytes -= 1;
    }
    SECTION("global limit")
    {
        writer.Header.GlobalBytes = MAX_CPU_GLOBAL_BYTES + 1;
    }
    SECTION("parameter count")
    {
        writer.Header.ParameterCount = MAX_CPU_BINDINGS + 1;
    }
    SECTION("overlapping slots")
    {
        writer.Parameters[3].GlobalOffset = writer.Parameters[2].GlobalOffset;
    }
    SECTION("misaligned slot")
    {
        writer.Parameters[0].GlobalOffset = 4;
    }
    SECTION("wrapping slot")
    {
        writer.Parameters[0].GlobalOffset = static_cast<uint32>(-8);
    }
    SECTION("slot size")
    {
        writer.Parameters[1].GlobalBytes = 8;
    }
    SECTION("kind")
    {
        writer.Parameters[0].Kind = static_cast<CpuParameterKind>(9);
    }
    SECTION("access")
    {
        writer.Parameters[1].Access = CpuResourceAccess::Constant;
    }
    SECTION("stride")
    {
        writer.Parameters[1].ElementStride = 0;
    }
    SECTION("texel component")
    {
        writer.Parameters[2].Component = static_cast<CpuComponentType>(3);
    }
    SECTION("texel component count")
    {
        writer.Parameters[2].ComponentCount = 5;
    }
    SECTION("texel format")
    {
        writer.Parameters[2].Format = static_cast<CpuTextureFormat>(8);
    }
    SECTION("empty name")
    {
        writer.Parameters[3].Name[0] = 0;
    }
    SECTION("unterminated name")
    {
        std::memset(writer.Parameters[3].Name, 'x', CPU_PARAMETER_NAME_BYTES);
    }
    CHECK(TryPrepare(writer) == CpuGraphStatus::InvalidLayout);
}

namespace
{
constexpr uint32 POSITION_BYTES = 16;
constexpr uint32 VARYING_BYTES = 24;

/// A vertex kernel that reads one float3 attribute and writes a position and a flat float2.
[[nodiscard]] LayoutWriter MakeVertexWriter()
{
    LayoutWriter writer;
    writer.SetStage(CpuStage::Vertex)
        .AddBuffer("inputValues", CpuParameterKind::StageInput, CpuResourceAccess::Read, 12)
        .AddBuffer("outputValues", CpuParameterKind::StageOutput, CpuResourceAccess::ReadWrite, VARYING_BYTES)
        .AddField({ .Direction = CpuStageDirection::Input, .ComponentCount = 3 })
        .AddField(
        {
            .Direction = CpuStageDirection::Output,
            .Interpolation = CpuInterpolation::Position,
            .ComponentCount = 4,
        })
        .AddField(
        {
            .Direction = CpuStageDirection::Output,
            .Interpolation = CpuInterpolation::Flat,
            .Location = 1,
            .ByteOffset = POSITION_BYTES,
            .ComponentCount = 2,
        });
    return writer;
}

[[nodiscard]] LayoutWriter MakeFragmentWriter()
{
    LayoutWriter writer;
    writer.SetStage(CpuStage::Fragment)
        .AddBuffer("inputValues", CpuParameterKind::StageInput, CpuResourceAccess::Read, POSITION_BYTES)
        .AddBuffer("outputValues", CpuParameterKind::StageOutput, CpuResourceAccess::ReadWrite, POSITION_BYTES)
        .AddBuffer("coverageValues", CpuParameterKind::StageCoverage, CpuResourceAccess::ReadWrite, 4)
        .AddField(
        {
            .Direction = CpuStageDirection::Input,
            .Interpolation = CpuInterpolation::Position,
            .ComponentCount = 4,
        });
    return writer;
}
} // namespace

TEST_CASE("Raster stage layouts expose their fields", "[render-graph-cpu][kernel]")
{
    const LayoutWriter writer = MakeVertexWriter();
    const CpuKernel kernel = writer.MakeKernel(RunNothing);
    CHECK(kernel.GetHeader().Stage == CpuStage::Vertex);
    REQUIRE(kernel.GetStageFields().GetSize() == 3);
    CHECK(kernel.GetStageFields()[0].Direction == CpuStageDirection::Input);
    CHECK(kernel.GetStageFields()[2].Interpolation == CpuInterpolation::Flat);
    CHECK(kernel.GetStageFields()[2].ByteOffset == POSITION_BYTES);
    CHECK(MakeFragmentWriter().MakeKernel(RunNothing).GetHeader().Stage == CpuStage::Fragment);
}

TEST_CASE("Malformed vertex layouts are rejected", "[render-graph-cpu][kernel]")
{
    LayoutWriter writer = MakeVertexWriter();
    REQUIRE(TryPrepare(writer) == CpuGraphStatus::Success);
    SECTION("position missing")
    {
        writer.Fields[1].Interpolation = CpuInterpolation::Perspective;
    }
    SECTION("position size")
    {
        writer.Fields[1].ComponentCount = 3;
    }
    SECTION("interpolated attribute")
    {
        writer.Fields[0].Interpolation = CpuInterpolation::Flat;
    }
    SECTION("output without interpolation")
    {
        writer.Fields[2].Interpolation = CpuInterpolation::None;
    }
    SECTION("field outside its element")
    {
        writer.Fields[2].ByteOffset = VARYING_BYTES - 4;
    }
    SECTION("overlapping fields")
    {
        writer.Fields[2].ByteOffset = POSITION_BYTES - 4;
    }
    SECTION("misaligned field")
    {
        writer.Fields[2].ByteOffset = POSITION_BYTES - 2;
    }
    SECTION("wrapping offset")
    {
        writer.Fields[2].ByteOffset = static_cast<uint32>(-4);
    }
    SECTION("location")
    {
        writer.Fields[2].Location = MAX_CPU_STAGE_LOCATIONS;
    }
    SECTION("input after an output")
    {
        writer.Fields[2].Direction = CpuStageDirection::Input;
        writer.Fields[2].Interpolation = CpuInterpolation::None;
        writer.Fields[2].ByteOffset = 0;
    }
    SECTION("truncated fields")
    {
        ++writer.Header.FieldCount;
    }
    SECTION("field count")
    {
        writer.Header.FieldCount = MAX_CPU_STAGE_FIELDS + 1;
    }
    SECTION("stage stride")
    {
        writer.Parameters[1].ElementStride = MAX_CPU_STAGE_STRIDE + 4;
    }
    SECTION("second stage output")
    {
        writer.Parameters[0].Kind = CpuParameterKind::StageOutput;
        writer.Parameters[0].Access = CpuResourceAccess::ReadWrite;
    }
    SECTION("coverage in a vertex stage")
    {
        static_cast<void>(
            writer.AddBuffer("coverageValues", CpuParameterKind::StageCoverage, CpuResourceAccess::ReadWrite, 4));
    }
    SECTION("writable resource")
    {
        static_cast<void>(
            writer.AddBuffer("counters", CpuParameterKind::StructuredBuffer, CpuResourceAccess::ReadWrite, 4));
    }
    CHECK(TryPrepare(writer) == CpuGraphStatus::InvalidLayout);
}

TEST_CASE("Malformed fragment layouts are rejected", "[render-graph-cpu][kernel]")
{
    LayoutWriter writer = MakeFragmentWriter();
    REQUIRE(TryPrepare(writer) == CpuGraphStatus::Success);
    SECTION("color size")
    {
        writer.Parameters[1].ElementStride = 12;
    }
    SECTION("coverage size")
    {
        writer.Parameters[2].ElementStride = 8;
    }
    SECTION("coverage missing")
    {
        writer.Parameters[2].Kind = CpuParameterKind::StructuredBuffer;
        writer.Parameters[2].Access = CpuResourceAccess::Read;
    }
    SECTION("output field")
    {
        writer.Fields[0].Direction = CpuStageDirection::Output;
    }
    CHECK(TryPrepare(writer) == CpuGraphStatus::InvalidLayout);
}
