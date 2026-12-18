#pragma once

#include "internal/render_graph_preview.h"

#include <QLabel>
#include <QPointer>
#include <QTimer>

namespace ludus::editor
{
class RendererWorkspace;

/// Per-viewport caption. Job and candidate changes can update the first line only.
/// The second line follows the image accepted by this viewport, including a retained frame.
class RenderingWorkspaceStatus final : public QLabel
{
public:
    RenderingWorkspaceStatus(RendererWorkspace& inoutWorkspace, QWidget* parent);

    /// Called on the GUI thread, including inside Qt Quick synchronization. Defer widget
    /// changes until after painting. An empty origin means the image was cleared.
    void SetPresentedFrame(const GraphFrameOrigin& frame);
    /// An empty World or a debug view uses its own image instead of the graph.
    void SetBuiltInView(bool isShowing, bool isEmptyWorld);

private:
    void refresh();
    void refreshDraft();

    QPointer<RendererWorkspace> mWorkspaceOrNull;
    QTimer mRefresh;
    GraphFrameOrigin mFrame;
    QByteArray mDraftIdentity;
    bool mIsDirty = false;
    bool mIsShowingBuiltInView = false;
    bool mIsEmptyWorld = false;
};
} // namespace ludus::editor
