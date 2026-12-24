#pragma once

#include "internal/render_graph_capture_profile.h"
#include "internal/render_graph_defaults.h"
#include "internal/render_graph_extraction.h"
#include "internal/render_graph_preview.h"
#include "internal/render_preview.h"
#include "internal/renderer_workspace.h"

#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/renderer.hpp>

#include <QByteArray>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTest>

namespace ludus::editor::tests
{
/// A cooked render graph drawing a preview's World on its device, as a World viewport's project graph does. Pass
/// GetWorkspace to ReferenceCaptureWindow::SetProjectGraph for its Render graph source and comparison. Destroy the
/// window first, and this before the preview stops its device.
class ViewportProjectGraph final
{
public:
    ViewportProjectGraph() : mWorkspace({})
    {
        // No tools compile a capture profile here, so the runtime package is the capture package.
        RenderGraphCaptureProfile* profileOrNull = mWorkspace.GetCaptureProfileOrNull();
        if (profileOrNull != nullptr)
        {
            QObject::disconnect(profileOrNull, &RenderGraphCaptureProfile::BuildRequested, nullptr, nullptr);
            QObject::connect(profileOrNull,
                             &RenderGraphCaptureProfile::BuildRequested,
                             profileOrNull,
                             [profileOrNull](const QByteArray& identity) { profileOrNull->AcceptBuild(identity, {}); });
        }
    }

    ~ViewportProjectGraph()
    {
        mWorkspace.GetPreviewOrNull()->Detach();
    }

    ViewportProjectGraph(const ViewportProjectGraph&) = delete;
    ViewportProjectGraph& operator=(const ViewportProjectGraph&) = delete;

    /// Stage packagePath with the preview's scene and camera as revision 1. Tick the graph to draw it, or to have it
    /// refuse the scene.
    /// @param shouldForceRaster Draw the raster fallback, which a window comparison captures as one frame.
    [[nodiscard]] bool TryStage(const RenderPreview& preview,
                                const QString& packagePath,
                                bool shouldForceRaster,
                                const QSize& extent,
                                QString& outError)
    {
        RenderGraphPreview& graph = *mWorkspace.GetPreviewOrNull();
        graph.SetForceRaster(shouldForceRaster);
        graphics::renderer::ViewDescription view;
        RenderGraphExtraction extraction;
        if (graph.Attach(preview.GetDevice(), preview.GetSurface()) == false ||
            graph.Load(packagePath, GetDefaultRenderGraphRuntime()) != RenderGraphPreviewLoad::Staged)
        {
            outError = graph.GetDisplayStatus();
            return false;
        }
        graph.SetReferenceSize(extent);
        if (preview.DescribeConventionalView(static_cast<foundation::uint32>(extent.width()),
                                             static_cast<foundation::uint32>(extent.height()),
                                             view,
                                             outError) == false ||
            MakeRenderGraphExtraction(preview.Scene(), view, 1, extraction, outError) == false)
        {
            return false;
        }
        graph.SetExtraction(extraction);
        return true;
    }

    /// Stage packagePath and wait until it presented the preview's scene from its camera.
    /// @param shouldForceRaster Draw the raster fallback, which a window comparison captures as one frame.
    [[nodiscard]] bool Present(const RenderPreview& preview,
                               const QString& packagePath,
                               bool shouldForceRaster,
                               const QSize& extent,
                               foundation::int32 timeoutMilliseconds,
                               QString& outError)
    {
        if (TryStage(preview, packagePath, shouldForceRaster, extent, outError) == false)
        {
            return false;
        }
        RenderGraphPreview& graph = *mWorkspace.GetPreviewOrNull();
        const bool hasPresented = QTest::qWaitFor(
            [&graph]() {
                graph.Tick();
                return graph.GetPresentedRevision() == 1;
            },
            timeoutMilliseconds);
        outError = graph.GetDisplayStatus();
        return hasPresented;
    }

    [[nodiscard]] RendererWorkspace& GetWorkspace() noexcept
    {
        return mWorkspace;
    }

private:
    RendererWorkspace mWorkspace;
};
} // namespace ludus::editor::tests
