// Exercise the same graph activation and raw accumulation readback as the installed World input tests.
#include "../external_inputs/consumer.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>

#include <bit>
#include <string_view>

namespace
{
using namespace external_inputs;
constexpr int SKIPPED = 77;
constexpr float32 ABSOLUTE_TOLERANCE = 2e-6F;

bool CheckGenerationReuse(Consumer& inoutView) noexcept
{
    const uint64 generation = inoutView.Activation.GetReport().ActiveGeneration;
    inoutView.View.CameraPosition.X += 1;
    if (inoutView.Draw(2) == false || inoutView.Activation.GetReport().ActiveGeneration != generation)
    {
        return false;
    }
    renderer::AnalyticSurface surface;
    surface.SourceId = 1;
    surface.Kind = renderer::AnalyticSurfaceKind::Sphere;
    renderer::SceneShaderInputs scene;
    scene.AnalyticSurfaces = {&surface, 1};
    inoutView.SceneOrNull = &scene;
    ++inoutView.ContentRevision;
    constexpr uint64 POPULATED_REVISION = 3;
    const bool hasDrawn = inoutView.Draw(POPULATED_REVISION);
    inoutView.SceneOrNull = nullptr;
    ++inoutView.ContentRevision;
    return hasDrawn == true && inoutView.Activation.GetReport().ActiveGeneration == generation &&
           inoutView.Draw(POPULATED_REVISION + 1) == true &&
           inoutView.Activation.GetReport().ActiveGeneration == generation;
}

bool CheckProposal(Consumer& inoutView, std::string_view path, bool isCosine) noexcept
{
    rhi::BufferHandle buffer;
    PixelSums sums{};
    if (inoutView.Load(path) == false || inoutView.Draw(1) == false ||
        inoutView.Activation.GetActiveOrNull()->GetAccumulation(0, buffer) != RasterStatus::Ready ||
        inoutView.Read(buffer, sums) == false)
    {
        return false;
    }
    // The integrand is cos(theta) / pi. Half the importance weight is 1 - u for the
    // uniform draw and exactly one half for the cosine draw. Both integrate to one.
    float32 maximumError = 0;
    for (usize pixel = 0; pixel < PIXEL_COUNT; ++pixel)
    {
        const float32 u = (static_cast<float32>(pixel % WIDTH) + 0.5F) / WIDTH;
        const float32 weight = isCosine == true ? 0.5F : 1 - u;
        const float32 density = (isCosine == true ? math::Sqrt(1 - u) : 0.5F) / math::kPiF;
        const math::Vector4 sum = sums[pixel * renderer::RENDER_GRAPH_ACCUMULATION_WORDS];
        if (std::bit_cast<uint32>(sum.W) != 1 || math::IsFinite(sum.X) == false || math::IsFinite(sum.Y) == false ||
            math::IsFinite(sum.Z) == false)
        {
            return false;
        }
        maximumError = math::Max(maximumError, math::Abs(sum.X - weight));
        maximumError = math::Max(maximumError, math::Abs(sum.Y - density));
        maximumError = math::Max(maximumError, math::Abs(sum.Z - density));
    }
    LUDUS_LOG_INFO(LOG_INPUTS, "{} samples, maximum absolute error {} for {}", PIXEL_COUNT, maximumError, path);
    return maximumError <= ABSOLUTE_TOLERANCE && CheckGenerationReuse(inoutView) == true;
}

int RunProposals(std::string_view uniform, std::string_view cosine) noexcept
{
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    rhi::StartupInfo failure;
    if (rhi::CreateDevice({}, { .Width = WIDTH, .Height = HEIGHT }, description, device, surface, &failure) !=
        rhi::DeviceStatus::Ready)
    {
        if (failure.Error == rhi::StartupError::AdapterUnavailable)
        {
            LUDUS_LOG_INFO(LOG_INPUTS, "[capability-unavailable:compute-storage] No graphics adapter");
            return SKIPPED;
        }
        return 1;
    }
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return 1;
    }
    LUDUS_LOG_INFO(LOG_INPUTS, "Adapter {}", info.Adapter.Name.GetData());
    Consumer first{device, surface, {}};
    Consumer second{device, surface, {}};
    return CheckProposal(first, uniform, false) == true && CheckProposal(second, cosine, true) == true ? 0 : 1;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    constexpr int WITH_BOTH_PACKAGES = 3;
    if (argumentCount != WITH_BOTH_PACKAGES)
    {
        return 1;
    }
    static_cast<void>(logging::LogSystem::Initialize({ .EnableFile = false, .Directory = {} }));
    const int result = RunProposals(arguments[1], arguments[2]);
    rhi::Shutdown();
    static_cast<void>(logging::LogSystem::Shutdown());
    return result;
}
