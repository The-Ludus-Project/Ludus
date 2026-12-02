#pragma once

#include "internal/render_graph_light_transport.h"

#include <QString>
#include <QStringList>
#include <QWidget>

class QComboBox;
class QLabel;

namespace ludus::editor
{
/// Shared RGB/Wave render-mode controls for Properties and the canvas Render Modes dialog.
/// Each choice follows AssignRenderGraphLightTransport: None clears both modes, and choosing the
/// other mode's configuration swaps them. A complete or cleared choice is requested through
/// LightTransportEdited; a half-chosen pair stays in the widget with a hint until both are set.
/// The widget writes no files; the workspace's document owns undo, save and validation.
/// GUI thread only.
class RenderGraphLightTransportEditor final : public QWidget
{
    Q_OBJECT
public:
    /// @param configurations The graph file's configuration identities, in file order.
    /// @param transport The file's current declaration. Names that are not configurations are
    /// shown as None, with a message that asks for a new choice.
    RenderGraphLightTransportEditor(const QStringList& configurations,
                                    const RenderGraphLightTransport& transport,
                                    QWidget* parentOrNull = nullptr);
    /// Choose configuration for mode as if the user picked it, emitting LightTransportEdited
    /// when the result is complete or cleared. Unknown configurations are ignored.
    void Choose(RenderGraphLightTransportMode mode, const QString& configuration);
    /// The choice shown, which may be half-chosen.
    [[nodiscard]] RenderGraphLightTransport GetChoice() const;
    /// Show why the document rejected the last request, and its repair, beside the controls.
    /// The shown choice is kept so the user can correct it.
    void ShowProblem(const QString& message);

Q_SIGNALS:
    /// Requests a complete or cleared declaration; no files are written by this widget.
    void LightTransportEdited(const RenderGraphLightTransport& transport);

private:
    void choose(RenderGraphLightTransportMode mode, const QString& configuration);
    void showChoice();
    QComboBox* mRgb;
    QComboBox* mWave;
    QLabel* mMessage;
    RenderGraphLightTransport mChoice;
};
} // namespace ludus::editor
