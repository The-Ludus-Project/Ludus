#include "internal/graphics_capture.h"
#include "test_files.hpp"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/strings/static_string.hpp>
#include <ludus/foundation/strings/string.hpp>
#include <ludus/graphics/rhi/adapter.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graphics_capture.h>
#include <ludus/graphics/rhi/measurement.h>

#include <cstdlib>
#include <string>
#include <string_view>

#include <catch2/catch_test_macros.hpp>
#include <volk.h>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::rhi;
namespace files = ludus::test_support;

// The actual Vulkan backend provides the GPU record. This adapter supplies a test
// artifact so the ordinary capture owner can publish its manifest without RenderDoc.
class ManifestCaptureAdapter final : public internal::GraphicsCaptureAdapter
{
public:
    String Destination;

    [[nodiscard]] GraphicsCaptureTool GetTool() const noexcept override
    {
        return GraphicsCaptureTool::RenderDoc;
    }

    [[nodiscard]] internal::GraphicsCaptureAdapterState QueryState() noexcept override
    {
        return { .IsToolAttached = true, .CanCaptureOffscreen = true };
    }

    [[nodiscard]] GraphicsCaptureError BeginFrameCapture(const internal::GraphicsCaptureStart& start) noexcept override
    {
        return mArtifact.TryAssign(start.ArtifactStem) == StringStatus::Ok &&
                       mArtifact.TryAppend(".testcapture") == StringStatus::Ok
                   ? GraphicsCaptureError::None
                   : GraphicsCaptureError::NativeCaptureFailed;
    }

    [[nodiscard]] GraphicsCaptureError EndFrameCapture(GraphicsCaptureIdentity identity) noexcept override
    {
        String path;
        constexpr std::string_view ARTIFACT = "Vulkan driver manifest test";
        if (path.TryAssign(Destination.GetView()) != StringStatus::Ok || path.TryAppend("/") != StringStatus::Ok ||
            path.TryAppend(mArtifact.GetView()) != StringStatus::Ok ||
            files::WriteFile(path.GetView(), {reinterpret_cast<const uint8*>(ARTIFACT.data()), ARTIFACT.size()}) ==
                false)
        {
            return GraphicsCaptureError::NativeCaptureFailed;
        }
        internal::ReportGraphicsCaptureFinalization(
            identity,
            { .ArtifactOrNull = mArtifact.GetData(), .IsArtifactVerified = true });
        return GraphicsCaptureError::None;
    }

    void PollFinalization(GraphicsCaptureIdentity) noexcept override {}
    void Abandon(GraphicsCaptureIdentity, internal::GraphicsCaptureCleanup& outCleanup) noexcept override
    {
        outCleanup = {};
    }

private:
    StaticString<GRAPHICS_CAPTURE_NAME_BYTES> mArtifact;
};

struct DriverTestSession final
{
    ManifestCaptureAdapter Capture;
    DeviceHandle Device;
    SurfaceHandle Surface;

    ~DriverTestSession() noexcept
    {
        Shutdown();
        if (Capture.Destination.IsEmpty() == false)
        {
            static_cast<void>(files::RemoveTree(Capture.Destination.GetView()));
        }
    }

    void Start(const AdapterIdentity& identity)
    {
        DeviceDescription description;
        description.Adapter = identity;
        REQUIRE(CreateDevice({}, { .Width = 16, .Height = 16 }, description, Device, Surface) == DeviceStatus::Ready);
    }
};

void CheckReportedDriver(DeviceHandle device, const AdapterInfo& adapter)
{
    INFO(adapter.Name.GetView());
    INFO(adapter.Driver.Name.GetView());
    DeviceInfo selected;
    REQUIRE(GetDeviceInfo(device, selected) == DeviceStatus::Ready);
    CHECK(selected.Adapter.Identity == adapter.Identity);
    MeasurementAdapter measurement;
    REQUIRE(GetMeasurementAdapter(device, measurement) == RasterStatus::Ready);
    CHECK(measurement.DriverVersion == adapter.DriverVersion);
    CHECK(measurement.Driver.Kind == adapter.Driver.Kind);
    CHECK(measurement.Driver.NativeId == adapter.Identity.DriverId);
    CHECK(measurement.Driver.Name.GetView() == adapter.Driver.Name.GetView());
    CHECK(measurement.Driver.Info.GetView() == adapter.Driver.Info.GetView());
    CHECK(measurement.Driver.ConformanceVersion.Major == adapter.Driver.ConformanceVersion.Major);
    CHECK(measurement.Driver.ConformanceVersion.Minor == adapter.Driver.ConformanceVersion.Minor);
    CHECK(measurement.Driver.ConformanceVersion.Subminor == adapter.Driver.ConformanceVersion.Subminor);
    CHECK(measurement.Driver.ConformanceVersion.Patch == adapter.Driver.ConformanceVersion.Patch);
}

void CheckLlvmPipeCapture(DriverTestSession& inoutSession, const AdapterInfo& adapter)
{
    CHECK(adapter.Driver.Kind == AdapterDriverKind::MesaLlvmPipe);
    CHECK(adapter.Driver.NativeId == VK_DRIVER_ID_MESA_LLVMPIPE);
    REQUIRE(adapter.Driver.Name.IsEmpty() == false);
    REQUIRE(adapter.Driver.Info.IsEmpty() == false);

    String& destination = inoutSession.Capture.Destination;
    REQUIRE(files::CreateScratchDirectory("ludus-driver-capture", destination) == true);
    internal::SetGraphicsCaptureAdapter(&inoutSession.Capture);
    REQUIRE(BeginFrame(inoutSession.Device, inoutSession.Surface) == DeviceStatus::Ready);
    REQUIRE(EndFrame(inoutSession.Device) == DeviceStatus::Ready);
    GraphicsCaptureRequest request;
    request.Destination = {destination.GetData(), destination.GetSize()};
    GraphicsCaptureIdentity identity;
    REQUIRE(RequestGraphicsCapture(inoutSession.Device, request, identity) == GraphicsCaptureError::None);
    REQUIRE(BeginFrame(inoutSession.Device, inoutSession.Surface) == DeviceStatus::Ready);
    REQUIRE(EndFrame(inoutSession.Device) == DeviceStatus::Ready);

    GraphicsCaptureReport report;
    REQUIRE(GetGraphicsCaptureReport(identity, report) == GraphicsCaptureError::None);
    REQUIRE(report.IsManifestPublished == true);
    String manifest;
    REQUIRE(files::ReadFile(std::string(destination.GetView()) + "/" + report.Manifest.GetData(), manifest) == true);
    CHECK(manifest.GetView().contains("\"driverKind\": 13"));
    CHECK(manifest.GetView().contains("\"driverId\": 13"));
    CHECK(manifest.GetView().contains("\"driverName\": \"" + std::string(adapter.Driver.Name.GetView()) + "\""));
    CHECK(manifest.GetView().contains("\"driverInfo\": \"" + std::string(adapter.Driver.Info.GetView()) + "\""));
    CHECK(manifest.GetView().contains("\"driverConformanceVersion\": \"1."));
    SUCCEED("llvmpipe driver ID, name, info and conformance version reach the catalog, measurement and manifest");
}
} // namespace

TEST_CASE("Vulkan driver records agree across the catalog, session and capture", "[rhi][adapter][driver-records]")
{
    const bool shouldRequireLlvmPipe = std::getenv("LUDUS_TEST_VULKAN_LLVMPIPE") != nullptr;
    AdapterCatalog catalog;
    if (GetAdapterCatalog(catalog) != AdapterStatus::Ready || catalog.Count == 0)
    {
        INFO("The Linux Development batch requires Lavapipe. Check VK_DRIVER_FILES and mesa-vulkan-drivers.");
        REQUIRE(shouldRequireLlvmPipe == false);
        SKIP("No Vulkan adapter on this host");
    }
    bool hasBaseline = false;
    bool hasLlvmPipe = false;
    for (usize index = 0; index < catalog.Count; ++index)
    {
        const AdapterInfo& adapter = catalog.Adapters[index];
        if (adapter.HasBackendBaseline == false)
        {
            continue;
        }
        hasBaseline = true;
        DriverTestSession session;
        session.Start(adapter.Identity);
        CheckReportedDriver(session.Device, adapter);
        if (adapter.Name.GetView().starts_with("llvmpipe") == true)
        {
            CheckLlvmPipeCapture(session, adapter);
            hasLlvmPipe = true;
        }
    }
    if (shouldRequireLlvmPipe == true)
    {
        INFO(
            "The Linux Development batch requires an llvmpipe adapter. Check VK_DRIVER_FILES and mesa-vulkan-drivers.");
        REQUIRE(hasLlvmPipe == true);
    }
    if (hasBaseline == false)
    {
        SKIP("No Vulkan adapter meets the backend baseline");
    }
}

TEST_CASE("Vulkan explicitly selects both drivers of one physical adapter", "[rhi][dual-driver-selection]")
{
    AdapterCatalog catalog;
    if (GetAdapterCatalog(catalog) == AdapterStatus::Ready)
    {
        for (usize index = 0; index < catalog.Count; ++index)
        {
            const AdapterInfo& first = catalog.Adapters[index];
            if (first.HasBackendBaseline == false || first.Identity.DriverId == 0 ||
                (first.Kind != AdapterKind::Integrated && first.Kind != AdapterKind::Discrete))
            {
                continue;
            }
            for (usize next = index + 1; next < catalog.Count; ++next)
            {
                const AdapterInfo& second = catalog.Adapters[next];
                if (second.HasBackendBaseline == true && second.Identity.DriverId != 0 &&
                    second.Identity.DriverId != first.Identity.DriverId &&
                    first.Identity.Bytes == second.Identity.Bytes &&
                    (second.Kind == AdapterKind::Integrated || second.Kind == AdapterKind::Discrete))
                {
                    for (const AdapterInfo* adapter : {&first, &second})
                    {
                        DriverTestSession session;
                        session.Start(adapter->Identity);
                        REQUIRE(adapter->Driver.Name.IsEmpty() == false);
                        CheckReportedDriver(session.Device, *adapter);
                    }
                    return;
                }
            }
        }
    }
    SKIP("[capability-unavailable:dual-driver-selection] No physical Vulkan adapter is exposed by two drivers");
}
