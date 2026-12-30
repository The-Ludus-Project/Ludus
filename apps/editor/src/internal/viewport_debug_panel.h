#pragma once

#include <QDialog>
#include <QPointF>
#include <QString>

class QAction;
class QMenu;
class QPlainTextEdit;

namespace ludus::editor
{
class CpuGraphRun;
class RendererWorkspace;
class RenderGraphPreview;

/// One modeless inspector shared by the World viewport and Renderer canvas. It owns no GPU resources.
class ViewportDebugPanel final : public QDialog
{
public:
    ViewportDebugPanel(RendererWorkspace& inoutWorkspace, RenderGraphPreview& inoutPreview);
    void AddActions(QMenu& inoutMenu);
    void InspectPixel(QPointF position);

private:
    void refresh();
    void reveal();
    RendererWorkspace& mWorkspace;
    RenderGraphPreview& mPreview;
    QAction* mPause;
    QAction* mStep;
    QAction* mCpuStep;
    QAction* mCancel;
    CpuGraphRun* mCpu;
    QAction* mResume;
    QAction* mInspect;
    QPlainTextEdit* mValues;
    QString mProblem;
};
} // namespace ludus::editor
