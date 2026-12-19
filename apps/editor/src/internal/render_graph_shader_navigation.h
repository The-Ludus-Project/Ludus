#pragma once

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include "internal/render_graph_history.h"
#include "internal/render_graph_shader_explorer.h"
#include "internal/render_graph_shader_usages.h"
#include "internal/render_graph_view_state.h"

#include <QEvent>
#include <QFrame>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

QT_BEGIN_NAMESPACE
class QLabel;
class QToolButton;
QT_END_NAMESPACE

// Rendering workspace RW2: stage navigation, pins and shader visits across graph selections.
// See docs/development/render-graph-authoring.md#follow-pin-and-return-to-a-shader-stage and
// docs/architecture/editor-gui-systems.md#rendering-workspace-composition.
namespace ludus::editor
{
class RenderGraphStageBar;

/// Where the author was in the canvas and the shader code: one entry of the code header's
/// Back/Forward history. Copies only; it never owns a tab, scene item or document.
struct RenderGraphShaderLocation final
{
    QVector<RenderGraphHistoryLocation> Path; ///< Canvas caller path; empty when no graph was shown.
    QString Node;                             ///< Selected authored node in the last Path location, or empty.
    RenderGraphViewState View;                ///< Canvas framing; its Selection is replaced by Node on restore.
    bool HasView = false;                     ///< True when View was captured.
    QString File;                             ///< Package-relative source of the active code tab, or empty.
    foundation::int32 Line = 0;               ///< One-based caret line in File; 0 when File is empty.
    foundation::int32 Column = 0;             ///< One-based caret column in File, in UTF-16 code units.
    QString Context;                          ///< Shader assistance context selected in File, or empty.
    RenderGraphShaderTarget Target;           ///< Stage shown in the code header, or empty.
};

/// True when two locations name the same canvas path, node, code file, caret and stage. Framing
/// and context are not compared: they describe a location rather than identify it.
[[nodiscard]] bool IsSameRenderGraphShaderLocation(const RenderGraphShaderLocation& first,
                                                   const RenderGraphShaderLocation& second);

/// The caller chain of a canvas path, in RenderGraphShaderTarget::Callers form
/// (`file#configuration/node`, outermost first). Empty for a direct root or an empty path.
[[nodiscard]] QStringList MakeRenderGraphShaderCallers(const QVector<RenderGraphHistoryLocation>& path);

/// The canvas path that shows target's node: one location per caller plus the node's own
/// configuration. Empty when a caller is malformed. Views are not set.
[[nodiscard]] QVector<RenderGraphHistoryLocation> MakeRenderGraphShaderPath(const RenderGraphShaderTarget& target);

/// Bounded Back/Forward history of shader locations. Recording before an explicit navigation
/// discards Forward entries. A step is peeked, then committed after the host restored it, or
/// dropped when the location no longer exists, so a stale entry never moves the author.
/// GUI thread only; holds copies only.
class RenderGraphShaderVisits final
{
public:
    /// Maximum retained entries in each direction; the oldest Back entry is evicted first.
    static constexpr foundation::int32 MAX_VISITS = 32;

    /// Forget every entry, as after a project or package change.
    void Reset();
    /// Remember `current` before navigating away from it. A location equal to the newest Back
    /// entry replaces it (refreshing framing, caret and context) instead of adding another.
    void Record(const RenderGraphShaderLocation& current);
    [[nodiscard]] bool CanGoBack() const noexcept;
    [[nodiscard]] bool CanGoForward() const noexcept;
    /// The entry Back would restore, or null when there is none. Valid until the next call.
    [[nodiscard]] const RenderGraphShaderLocation* PeekBackOrNull() const noexcept;
    [[nodiscard]] const RenderGraphShaderLocation* PeekForwardOrNull() const noexcept;
    /// The peeked Back entry was restored: remove it and keep `current` for Forward.
    void CommitBack(const RenderGraphShaderLocation& current);
    /// The peeked Forward entry was restored: remove it and keep `current` for Back.
    void CommitForward(const RenderGraphShaderLocation& current);
    /// The peeked entry no longer exists: remove it without moving.
    void DropBack();
    void DropForward();
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetBackCount() const noexcept
    {
        return static_cast<foundation::int32>(mBack.size());
    }
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetForwardCount() const noexcept
    {
        return static_cast<foundation::int32>(mForward.size());
    }

private:
    static void push(QList<RenderGraphShaderLocation>& inoutEntries, const RenderGraphShaderLocation& location);
    QList<RenderGraphShaderLocation> mBack;
    QList<RenderGraphShaderLocation> mForward;
};

/// The rendering workspace's code header row (RW2): Back and Forward over shader locations,
/// the shown pass and stage with its full program ID, the stages of that pass, and the Pin
/// toggle with the pin's problem and its repairs. A view only: it emits requests and never
/// reads a document. GUI thread only.
class RenderGraphShaderNavigationBar final : public QFrame
{
    Q_OBJECT
public:
    explicit RenderGraphShaderNavigationBar(QWidget* parentOrNull = nullptr);

    /// Show target (empty for a file opened without a stage) and the stages of its pass.
    /// `file` names the active source when target is empty.
    void
    SetTarget(const RenderGraphShaderTarget& target, const QList<RenderGraphNodeStage>& stages, const QString& file);
    /// Enable Back and Forward.
    void SetHistory(bool canGoBack, bool canGoForward);
    /// Check the Pin toggle and describe the pin; `pin` is empty when nothing is pinned.
    void SetPin(bool isPinned, const QString& pin);
    /// Show why the pin no longer matches the draft, with Reselect and Unpin; empty hides it.
    void SetPinProblem(const QString& problem, bool canReselect);
    /// Show a navigation failure where the author acted; empty clears it.
    void ShowMessage(const QString& message);
    [[nodiscard]] QString GetLocationText() const;
    [[nodiscard]] QString GetPinProblem() const;
    [[nodiscard]] QString GetMessage() const;
    [[nodiscard]] bool IsPinned() const;
    [[nodiscard]] LUDUS_INLINE RenderGraphStageBar& GetStages() noexcept
    {
        return *mStages;
    }

Q_SIGNALS:
    void BackRequested();
    void ForwardRequested();
    void PinToggled(bool isPinned);
    void StageRequested(const QString& node, const QString& slot);
    void ReselectRequested();
    void UnpinRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    /// Show mLocationText in the label's width, eliding its middle so the instance and entry stay.
    void elideLocation();

    QToolButton* mBack;
    QToolButton* mForward;
    QLabel* mLocation;
    QString mLocationText;
    RenderGraphStageBar* mStages;
    QToolButton* mPin;
    QLabel* mPinProblem;
    QToolButton* mReselect;
    QToolButton* mUnpin;
    QLabel* mMessage;
};
} // namespace ludus::editor
