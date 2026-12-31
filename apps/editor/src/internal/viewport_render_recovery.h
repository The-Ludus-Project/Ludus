#pragma once

#include <ludus/foundation/base/types.h>

#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QBoxLayout;
class QLabel;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class FlowLayout;
class RendererWorkspace;

enum class ViewportRenderAction : foundation::uint8
{
    ShowDiagnostics,
    OpenShader,
    ShowGraphNode,
    RebuildGraph,
    UseProjectRenderer,
    RestartPreview,
    RestartRasterPreview,
    AddUniformValues, ///< Confirm and add the per-draw values World objects lack
                      ///< (RendererWorkspace::MakeUniformRepair).
};

/// Copied notice for the current viewport failure. The diagnostic row is scoped to its build request.
struct ViewportRenderRecovery final
{
    QString Message;
    QString Guidance;
    QString Diagnostics;
    ViewportRenderAction Action = ViewportRenderAction::ShowDiagnostics;
    foundation::uint64 Request = 0;
    foundation::int32 DiagnosticRow = -1;
    bool CanUseRaster = false;
};

/// Keyboard-accessible controls beside the viewport image. Qt owns this widget via its viewport parent.
/// The actions sit beside the message, or under it in a viewport too narrow for that to be the shorter arrangement.
class ViewportRenderRecoveryNotice final : public QWidget
{
    Q_OBJECT
public:
    ViewportRenderRecoveryNotice(RendererWorkspace& inoutWorkspace, QWidget* parent);
    [[nodiscard]] bool HasProblem() const;

Q_SIGNALS:
    void ProblemVisibilityChanged(bool hasProblem);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    void refresh();
    /// Put the actions beside or under the message, whichever makes the notice shorter at its current width.
    void arrangeActions();
    void activatePrimary();
    void showDiagnostics();
    RendererWorkspace& mWorkspace;
    QLabel* mMessage;
    QLabel* mActionProblem;
    QPushButton* mPrimary;
    QPushButton* mDetails;
    QPushButton* mRaster;
    QBoxLayout* mRow;
    FlowLayout* mActions;
    ViewportRenderRecovery mRecovery;
};
} // namespace ludus::editor
