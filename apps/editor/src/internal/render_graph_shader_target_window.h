#pragma once

#include <ludus/foundation/base/types.h>

#include <QList>
#include <QPointer>
#include <QString>
#include <QWidget>

class QComboBox;
class QLabel;
class QPushButton;

namespace ludus::editor
{
class CodeEditor;
class CodeNavigation;
class RenderGraphShaderAssistance;

/// The Target Code tool window (code editor M7, CE14): the Metal, WGSL or SPIR-V assembly the
/// real build stage compiler generates for the edited shader's selected context, linked to the
/// source line by line. The Target list chooses the target, Metal first. The
/// source caret's line marks its generated lines; moving the caret in the generated code moves
/// the source caret, and activating a line (double-click) opens its source, also in another
/// package file. When the draft or context changed after the compile, the mapping is off until
/// Refresh. The window never edits a document. GUI thread only.
class RenderGraphShaderTargetWindow final : public QWidget
{
    Q_OBJECT
public:
    explicit RenderGraphShaderTargetWindow(QWidget* parentOrNull = nullptr);
    /// Follow `inoutAssistance`'s target code for the source edited through `inoutSource`, and
    /// compile it now. The window keeps guarded pointers; either may be destroyed first.
    void Show(RenderGraphShaderAssistance& inoutAssistance, CodeNavigation& inoutSource);
    /// Compile the followed source again. False, with the reason in the window, when its tab has
    /// closed.
    bool Refresh();
    /// Choose target `name` (see GetRenderGraphTargetName) in the Target list and compile the
    /// followed source to it. False, leaving the choice unchanged, for a name the window does not
    /// offer; otherwise as Refresh.
    bool SelectTarget(const QString& name);
    /// The chosen target's name.
    [[nodiscard]] QString GetTarget() const;
    /// Move the source caret to the source of 0-based generated line `index` and show it,
    /// opening another package source when the line comes from one. False, with the reason in
    /// the window, when the line maps to no editable source, the code is stale or the source
    /// tab has closed.
    bool ActivateGeneratedLine(foundation::int32 index);
    /// The generated code view, for tests and accessibility.
    [[nodiscard]] CodeEditor& GetCodeView() const noexcept;
    /// The 0-based generated lines marked for the source caret's line.
    [[nodiscard]] QList<foundation::int32> GetLinkedLines() const;
    /// The summary and any failure or stale message, for tests and accessibility.
    [[nodiscard]] QString GetSummary() const;
    [[nodiscard]] QString GetStatus() const;

Q_SIGNALS:
    /// Show followed a source; the host raises the window.
    void Shown();

protected:
    /// Double-click or Return in the generated code activates the caret's line.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void showCode();
    void followSource();
    void followTarget();
    void report(const QString& message);
    QLabel* mSummary;
    QLabel* mStatus;
    QComboBox* mTargetChoice;
    QPushButton* mRefresh;
    CodeEditor* mCode;
    QPointer<RenderGraphShaderAssistance> mAssistance;
    QPointer<CodeNavigation> mSource;
    QList<QMetaObject::Connection> mConnections;
    /// Set while the window moves a caret itself, so the other side does not follow back.
    bool mIsMovingCaret = false;
};
} // namespace ludus::editor
