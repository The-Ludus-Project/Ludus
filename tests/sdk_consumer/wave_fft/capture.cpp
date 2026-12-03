#include "optical_fft_capture_fixture.h"
#include "renderer_composite.h"

#include <ludus/content/content.h>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/renderer/render_graph_activation.hpp>
#include <ludus/graphics/rhi/device.h>

#include <string_view>

namespace
{
using namespace ludus::test::wave_fft;
namespace content = ludus::content;
namespace rhi = ludus::graphics::rhi;

constexpr time::Duration CAPTURE_TIMEOUT = time::Seconds(180);
constexpr usize MAX_PACKAGE_BYTES = 32 * 1024 * 1024;
constexpr uint64 APERTURE_REVISION = 1;
constexpr uint64 REPLACEMENT_REVISION = 2;
constexpr uint64 REJECTED_REVISION = 3;
using Status = rhi::RasterStatus;
using Phase = renderer::RenderGraphCapturePhase;

bool LoadPackage(std::string_view path, renderer::RenderGraphPackage& outPackage)
{
    const usize slash = path.rfind('/');
    if (slash == std::string_view::npos)
    {
        return false;
    }
    content::Bytes bytes;
    return content::ReadFile(path.substr(0, slash), path.substr(slash + 1), MAX_PACKAGE_BYTES, bytes) ==
               content::Status::Ok &&
           outPackage.Decode({bytes.Data().data(), bytes.Data().size()}) == renderer::RenderGraphPackageStatus::Ready;
}

bool IsAccepted(Status status)
{
    return status == Status::Ready || status == Status::Pending;
}

bool RunCapture(renderer::RenderGraphCapture& inoutCapture,
                const renderer::RenderGraphPackage& package,
                rhi::DeviceHandle device,
                rhi::SurfaceHandle surface,
                uint64 revision,
                float32 shiftWorld)
{
    const renderer::RenderGraphPrograms programs = package.GetPrograms(ludus::shaders::renderer_composite::Vertex(),
                                                                       ludus::shaders::renderer_composite::Fragment());
    renderer::RenderGraphCaptureSettings settings;
    settings.TargetSamples = 1;
    if (IsAccepted(inoutCapture.Start(device, surface, package.GetPlan(), programs, EXTENT, EXTENT, settings)) == false)
    {
        return false;
    }
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), CAPTURE_TIMEOUT) != time::TimeStatus::Ok)
    {
        return false;
    }
    renderer::RenderGraphMesh mesh;
    mesh.Geometry.Positions = POSITIONS_WORLD.GetData();
    mesh.Geometry.VertexCount = POSITIONS_WORLD.GetSize();
    mesh.Geometry.Indices = INDICES.GetData();
    mesh.Geometry.IndexCount = INDICES.GetSize();
    renderer::RenderGraphItem item;
    item.SourceId = 1;
    item.MeshToWorld.Translation.X = shiftWorld;
    const renderer::ViewDescription view = MakeView();
    while (deadline.IsExpired(time::Now()) == false)
    {
        const Phase phase = inoutCapture.Service();
        if (phase == Phase::AwaitingScene &&
            IsAccepted(inoutCapture.SubmitScene({&mesh, 1}, {&item, 1}, {&view, 1}, revision)) == false)
        {
            return false;
        }
        if (phase == Phase::Complete || phase == Phase::Failed)
        {
            return inoutCapture.GetInfo().SceneRevision == revision;
        }
        threading::SleepFor(time::Milliseconds(1));
    }
    return false;
}

bool SaveCapture(const renderer::RenderGraphCapture& capture,
                 const filesystem::WriteDirectory& output,
                 std::string_view name)
{
    Array<uint8> bytes;
    return capture.Encode(bytes) == Status::Ready && output.Publish(name, {bytes.GetData(), bytes.GetSize()}).Published;
}

bool HasRejectedOpticalProfile(renderer::RenderGraphCapture& inoutCapture)
{
    if (inoutCapture.GetProblem() != renderer::RenderGraphCaptureProblem::LatchedPixels)
    {
        return false;
    }
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), CAPTURE_TIMEOUT) != time::TimeStatus::Ok)
    {
        return false;
    }
    while (deadline.IsExpired(time::Now()) == false)
    {
        renderer::RenderGraphRayFailures failures;
        const Status status = inoutCapture.PollRayFailures(0, failures);
        if (status == Status::Ready)
        {
            return failures.TotalPixels == CAPTURE_PIXEL_COUNT &&
                   failures.MainReason == static_cast<uint32>(renderer::RenderGraphFailureReason::WaveConnection);
        }
        if (status != Status::Pending && status != Status::NotReady)
        {
            return false;
        }
        threading::SleepFor(time::Milliseconds(1));
    }
    return false;
}
} // namespace

int main(int argumentCount, char** arguments)
{
    if (argumentCount != 2)
    {
        return 1;
    }
    filesystem::WriteDirectory output;
    if (output.Open(arguments[1]).Succeeded() == false)
    {
        return 2;
    }
    rhi::DeviceDescription request;
    request.Required.Compute = true;
    request.Required.PortableRaster = true;
    rhi::DeviceHandle device;
    rhi::SurfaceHandle surface;
    if (rhi::CreateDevice({}, { .Width = EXTENT, .Height = EXTENT }, request, device, surface) !=
        rhi::DeviceStatus::Ready)
    {
        return 3;
    }
    struct Session final
    {
        ~Session() noexcept
        {
            rhi::Shutdown();
        }
    } session;
    rhi::DeviceInfo information;
    if (rhi::GetDeviceInfo(device, information) != rhi::DeviceStatus::Ready ||
        information.Startup.SelectedBackend != rhi::Backend::Metal)
    {
        return 4;
    }
    renderer::RenderGraphPackage admitted;
    renderer::RenderGraphPackage unsupported;
    if (LoadPackage(LUDUS_WAVE_FFT_ADMITTED_PACKAGE, admitted) == false ||
        LoadPackage(LUDUS_WAVE_FFT_UNSUPPORTED_PACKAGE, unsupported) == false)
    {
        return 5;
    }
    renderer::RenderGraphCapture capture;
    if (RunCapture(capture, admitted, device, surface, APERTURE_REVISION, 0) == false ||
        capture.GetPhase() != Phase::Complete || IsCaptureMatched(capture.GetPixels(), APERTURE_FIELD_POWER) == false ||
        SaveCapture(capture, output, "sdk-metal-optical-fft.lurgcap") == false)
    {
        return 6;
    }
    if (RunCapture(capture, admitted, device, surface, REPLACEMENT_REVISION, SCREEN_SHIFT_WORLD) == false ||
        capture.GetPhase() != Phase::Complete || IsCaptureMatched(capture.GetPixels(), OPEN_FIELD_POWER) == false ||
        SaveCapture(capture, output, "sdk-metal-optical-fft-replacement.lurgcap") == false)
    {
        return 7;
    }
    if (RunCapture(capture, unsupported, device, surface, REJECTED_REVISION, 0) == false ||
        HasRejectedOpticalProfile(capture) == false)
    {
        return 8;
    }
    return 0;
}
