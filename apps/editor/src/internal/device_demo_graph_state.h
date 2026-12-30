#pragma once

// Lightweight active render-graph state snapshot shared between RendererWorkspace and Play on Device (#3613),
// keeping RendererWorkspace and render-graph test targets free of SceneCook / device capture headers.

#include "internal/render_graph_build_settings.h"

#include <ludus/foundation/base/types.h>

#include <QByteArray>
#include <QString>

namespace ludus::editor
{
/// Maximum bytes read from a .lushader.json manifest when summarizing graph settings for Play on Device;
/// mirrors MAX_REQUEST_BYTES in ludus_tools/device_package.py.
inline constexpr qint64 MAX_DEVICE_DEMO_MANIFEST_BYTES = qint64{64} * 1024;

/// Active graph state captured from RendererWorkspace for Play on Device.
struct DeviceDemoGraphState final
{
    bool IsLoaded = false;
    bool IsBuiltIn = false;
    bool IsDirty = false;
    bool IsJobActive = false;
    bool IsBuildPending = false;
    bool IsPreviewPresented = false;
    bool IsPreviewCurrent = false;
    bool IsPreviewFallback = false;
    foundation::uint64 PresentedGeneration = 0;
    foundation::uint64 PresentedSourceRevision = 0;
    QByteArray PresentedInputIdentity;
    QString GraphManifestPath;
    QString RootGraphPath;
    QString Configuration;
    QString PresentedBuildTreePath;
    QString BuildProblem;
    QString SettingsSummary;
    RenderGraphBuildSettings BuildSettings;
};
} // namespace ludus::editor
