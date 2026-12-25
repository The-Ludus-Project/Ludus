#pragma once

#include "internal/render_graph_defaults.h"
#include "internal/render_scene.h"
#include "internal/viewport_raster_capture.h"

#include <ludus/foundation/base/core.h>
#include <ludus/graphics/renderer/render_graph.hpp>
#include <ludus/graphics/renderer/renderer.hpp>
#include <ludus/graphics/rhi/rhi.h>

#include <QByteArray>
#include <QElapsedTimer>
#include <QFile>
#include <QImage>
#include <QSize>
#include <QString>
#include <QThread>

#include <catch2/catch_test_macros.hpp>

namespace ludus::editor::tests
{
/// Write a new file of a trial's output directory.
inline void WriteFile(const QString& path, const QByteArray& bytes)
{
    QFile file(path);
    REQUIRE(file.open(QIODevice::WriteOnly | QIODevice::NewOnly) == true);
    REQUIRE(file.write(bytes) == bytes.size());
}

/// Create the raster device that trial captures share.
inline void CreateTrialDevice(graphics::rhi::DeviceHandle& outDevice, graphics::rhi::SurfaceHandle& outSurface)
{
    graphics::rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Storage.ResourceBytes = graphics::renderer::RASTER_WORLD_RESOURCE_BYTES;
    description.Storage.HostBytes = graphics::renderer::RASTER_WORLD_HOST_BYTES;
    REQUIRE(graphics::rhi::CreateDevice({},
                                        {
                                            .Width = 1,
                                            .Height = 1,
                                        },
                                        description,
                                        outDevice,
                                        outSurface) == graphics::rhi::DeviceStatus::Ready);
}

/// Draw a terrain World from one camera through the Editor viewport's default graph and save the image.
/// @param outUsageOrNull Receives the device's storage use while the finished frame is still resident.
inline void CaptureTerrain(RenderScene& inoutScene,
                           const PreviewStartView& camera,
                           const QString& path,
                           graphics::rhi::DeviceHandle device,
                           graphics::rhi::SurfaceHandle surface,
                           graphics::rhi::StorageUsage* outUsageOrNull = nullptr)
{
    ViewportRasterSource source;
    source.PackagePath = GetDefaultRenderGraphRuntime();
    ViewportRasterCapture capture;
    QSize size;
    QString error;
    const bool isLoaded = capture.Load(device, surface, source, QSize(640, 480), size, error);
    INFO(error.toStdString());
    REQUIRE(isLoaded == true);
    graphics::renderer::ViewDescription view;
    inoutScene.StartView = camera;
    inoutScene.HasStartView = true;
    REQUIRE(inoutScene.DescribeSavedView(static_cast<foundation::uint32>(size.width()),
                                         static_cast<foundation::uint32>(size.height()),
                                         true,
                                         view,
                                         error) == true);
    REQUIRE(capture.Begin(inoutScene, view, error) == true);
    QElapsedTimer timer;
    timer.start();
    while (capture.Service() == ViewportRasterPhase::Rendering && timer.elapsed() < 60000)
    {
        QThread::usleep(250);
    }
    INFO(capture.GetError().toStdString());
    REQUIRE(capture.GetPhase() == ViewportRasterPhase::Complete);
    REQUIRE(capture.GetImage().save(path) == true);
    if (outUsageOrNull != nullptr)
    {
        REQUIRE(graphics::rhi::GetStorageUsage(device, *outUsageOrNull) == graphics::rhi::RasterStatus::Ready);
    }
}
} // namespace ludus::editor::tests
