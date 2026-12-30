#include "skinning_profile.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <ludus/graphics/rhi/rhi.h>

#include <span>

namespace ludus::character_demo
{
namespace
{
using foundation::parsing::JsonWriter;
constexpr usize REPORT_BYTES = 64 * 1024;
constexpr usize LIT_AND_PRESENTATION = 2;

bool IsUsable(const rhi::GpuTiming& timing) noexcept
{
    return timing.State == rhi::GpuTimingState::Available &&
           foundation::math::IsFinite(timing.DurationNanoseconds) == true && timing.DurationNanoseconds >= 0;
}

void WriteSample(JsonWriter& inoutWriter, const SkinningSample& sample, bool hasShadow) noexcept
{
    inoutWriter.Raw(R"({"frameNs":)");
    inoutWriter.Number(sample.Frame);
    if (sample.Deformation > 0)
    {
        inoutWriter.Raw(R"(,"deformationNs":)");
        inoutWriter.Number(sample.Deformation);
    }
    inoutWriter.Raw(R"(,"litNs":)");
    inoutWriter.Number(sample.Lit);
    inoutWriter.Raw(R"(,"presentationNs":)");
    inoutWriter.Number(sample.Presentation);
    if (sample.HasLitVertices == true)
    {
        inoutWriter.Raw(R"(,"litVertexInvocations":)");
        inoutWriter.Integer(sample.LitVertices);
    }
    if (hasShadow == true)
    {
        inoutWriter.Raw(R"(,"shadowNs":)");
        inoutWriter.Number(sample.Shadow);
        if (sample.HasShadowVertices == true)
        {
            inoutWriter.Raw(R"(,"shadowVertexInvocations":)");
            inoutWriter.Integer(sample.ShadowVertices);
        }
    }
    inoutWriter.Raw("}");
}

void WritePairs(JsonWriter& inoutWriter,
                const foundation::StaticArray<SkinningPair, PROFILE_PAIRS>& pairs,
                bool hasShadow,
                bool hasCompute) noexcept
{
    inoutWriter.Raw("[");
    for (usize i = 0; i < pairs.GetSize(); ++i)
    {
        inoutWriter.Raw(i == 0 ? R"({"raster":)" : R"(,{"raster":)");
        WriteSample(inoutWriter, pairs[i].Raster, hasShadow);
        inoutWriter.Raw(hasCompute == true ? R"(,"compute":)" : R"(,"baked":)");
        WriteSample(inoutWriter, pairs[i].Control, hasShadow);
        inoutWriter.Raw("}");
    }
    inoutWriter.Raw("]");
}
} // namespace

bool TryReadSample(const rhi::GpuTiming& frame,
                   const rhi::GpuPassTimings& passes,
                   bool hasShadow,
                   usize dispatches,
                   SkinningSample& outSample) noexcept
{
    const usize lit = dispatches + (hasShadow == true ? 1 : 0);
    float64 deformation = 0;
    if (IsUsable(frame) == false || frame.DurationNanoseconds == 0 || passes.State != rhi::GpuTimingState::Available ||
        passes.Count != LIT_AND_PRESENTATION + lit || passes.DroppedPasses != 0)
    {
        return false;
    }
    for (usize i = 0; i < passes.Count; ++i)
    {
        const rhi::GpuPassTiming& pass = passes.Passes[i];
        if (pass.Scope.Identity != PROFILE_SCOPE || pass.ScopePassIndex != i ||
            pass.Kind != (i < dispatches ? rhi::GpuPassKind::Compute : rhi::GpuPassKind::Raster) ||
            IsUsable(pass.Timing) == false)
        {
            return false;
        }
        if (i < dispatches)
        {
            deformation += pass.Timing.DurationNanoseconds;
        }
    }
    const rhi::GpuPassTiming& first = passes.Passes[dispatches];
    const rhi::GpuPassTiming& color = passes.Passes[lit];
    outSample =
    {
        .Frame = frame.DurationNanoseconds,
        .Deformation = deformation,
        .Shadow = hasShadow == true ? first.Timing.DurationNanoseconds : 0,
        .Lit = color.Timing.DurationNanoseconds,
        .Presentation = passes.Passes[lit + 1].Timing.DurationNanoseconds,
        .ShadowVertices = hasShadow == true ? first.Statistics.VertexInvocations : 0,
        .LitVertices = color.Statistics.VertexInvocations,
        .HasShadowVertices = hasShadow == true && first.Statistics.HasVertexInvocations == true,
        .HasLitVertices = color.Statistics.HasVertexInvocations,
    };
    return true;
}

bool TryPublishProfile(const foundation::filesystem::WriteDirectory& directory,
                       const rhi::MeasurementAdapter& adapter,
                       usize vertices,
                       const SkinningProfile& profile) noexcept
{
    foundation::StaticArray<uint8, REPORT_BYTES> storage{};
    JsonWriter writer({storage.GetData(), storage.GetSize()});
    writer.Raw(R"({"adapter":)");
    writer.String(adapter.Name);
    writer.Raw(R"(,"driverVersion":)");
    writer.Integer(adapter.DriverVersion);
    writer.Raw(R"(,"linuxX64Release":)");
#if defined(LUDUS_PLATFORM_LINUX) && defined(LUDUS_ARCH_X86_64) && defined(LUDUS_BUILD_RELEASE)
    writer.Boolean(true);
#else
    writer.Boolean(false);
#endif
    writer.Raw(R"(,"vulkan":)");
    writer.Boolean(rhi::GetStartup().SelectedBackend == rhi::Backend::Vulkan);
    writer.Raw(R"(,"software":)");
    if (adapter.SoftwareKnown == true)
    {
        writer.Boolean(adapter.Software);
    }
    else
    {
        writer.Raw("null");
    }
    writer.Raw(R"(,"tick":)");
    writer.Integer(PROFILE_TICK);
    writer.Raw(R"(,"characterVertices":)");
    writer.Integer(vertices);
    writer.Raw(R"(,"formation":)");
    writer.Boolean(profile.HasFormation);
    if (profile.HasCompute == true)
    {
        // Presented plus its predecessor. The candidate overlaps both up to publication.
        constexpr usize RESIDENT_OUTPUTS = 2;
        constexpr usize PEAK_OUTPUTS = RESIDENT_OUTPUTS + 1;
        writer.Raw(R"(,"posedBytes":)");
        writer.Integer(profile.OutputBytes);
        writer.Raw(R"(,"residentVertexHistoryBytes":)");
        writer.Integer(RESIDENT_OUTPUTS * profile.OutputBytes);
        writer.Raw(R"(,"peakVertexHistoryBytes":)");
        writer.Integer(PEAK_OUTPUTS * profile.OutputBytes);
    }
    writer.Raw(R"(,"warmupPairs":)");
    writer.Integer(PROFILE_WARMUP_PAIRS);
    writer.Raw(R"(,"single":)");
    WritePairs(writer, profile.Single, false, profile.HasCompute);
    writer.Raw(R"(,"multiple":)");
    WritePairs(writer, profile.Multiple, true, profile.HasCompute);
    writer.Raw("}");
    std::span<const uint8> bytes;
    return writer.Finish(bytes) == foundation::parsing::ParseStatus::Ok &&
           directory.Publish("skinning.json", {bytes.data(), bytes.size()}).Published == true;
}
} // namespace ludus::character_demo
