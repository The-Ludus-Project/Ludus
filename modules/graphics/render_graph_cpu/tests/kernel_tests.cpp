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
    SECTION("reserved")
    {
        writer.Header.Reserved = 1;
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
        writer.Parameters[0].Kind = static_cast<CpuParameterKind>(6);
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
