#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/render_graph_source.h"

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>

namespace ludus::editor
{
class RenderGraphDocument;

/// When a shader draft edit asks the draft lane for a build.
enum class RenderGraphDraftTiming : foundation::uint8
{
    /// Typing: the build waits until no edit arrives for GetDraftIdleMilliseconds().
    Idle,
    /// A scrub or color-picker gesture (code editor M7, CE15): further edits do not postpone
    /// the build, so the preview follows the gesture at the pace builds finish.
    Gesture,
};
/// Stable source/configuration digest; layout-only graph edits are excluded. The package location
/// and built-in state are included, so identical sources in another package still build.
[[nodiscard]] QByteArray ComputeRenderGraphBuildIdentity(const RenderGraphDocument& document,
                                                         const QString& configuration,
                                                         RenderGraphSource source = RenderGraphSource::Draft);
/// Debounce and supersession for Live Preview builds. Owns no documents, files, compiler or
/// viewport; the workspace owns admission and result publication. GUI thread only.
///
/// Two lanes share one busy state. The saved lane builds saved sources after a save or an external
/// change. The draft lane (code editor M7) builds the unsaved draft once shader typing has paused
/// for GetDraftIdleMilliseconds(); a pending draft request takes precedence over the saved lane,
/// because the draft already contains every saved byte.
class RenderGraphLiveBuild final : public QObject
{
    Q_OBJECT
public:
    explicit RenderGraphLiveBuild(QObject* parentOrNull = nullptr);
    void SetEnabled(bool isEnabled);
    void SetBusy(bool isBusy);
    /// Already debounced file notifications queue a build on the next event turn.
    void Schedule(const QByteArray& identity, bool hasDebouncedSource = false);
    /// Record that the saved sources with `identity` were submitted, so the saved lane skips them.
    /// The submission becomes the latest request, unless a draft build marks itself after it.
    void MarkRequested(const QByteArray& identity);
    /// Ask the draft lane for a build after a shader draft edit. Idle restarts the idle delay, so
    /// DraftBuildRequested follows once no edit arrives for it; Gesture requests the build after
    /// GetDraftGestureMilliseconds() unless one is already waiting, and edits do not postpone it.
    /// Either way the build waits for a running build to end; nothing happens while disabled.
    void ScheduleDraft(RenderGraphDraftTiming timing = RenderGraphDraftTiming::Idle);
    /// Record that the draft with `identity` was submitted; it becomes the latest request.
    void MarkDraftRequested(const QByteArray& identity);
    /// Whether either lane already submitted `identity`; the saved lane skips such sources.
    [[nodiscard]] bool IsRequested(const QByteArray& identity) const;
    /// Whether `identity` is the latest submitted build, whose result the preview shows or will
    /// show. The workspace builds a requested draft unless it is: an Undo back to bytes built
    /// earlier must replace the image of the edit it undoes.
    [[nodiscard]] bool IsLatestRequest(const QByteArray& identity) const;
    /// The pause after the last shader draft edit before its build is requested (milliseconds).
    [[nodiscard]] static foundation::int32 GetDraftIdleMilliseconds() noexcept;
    /// The delay from a gesture's first edit to its build request (milliseconds).
    [[nodiscard]] static foundation::int32 GetDraftGestureMilliseconds() noexcept;
    void Reset();
Q_SIGNALS:
    /// Build the saved sources.
    void BuildRequested();
    /// Build the current draft; the workspace computes and checks its identity.
    void DraftBuildRequested();

private:
    void schedule();
    [[nodiscard]] bool isDraftPending() const;
    QTimer mTimer;
    QTimer mDraftTimer;
    QByteArray mCurrentIdentity;
    QByteArray mLastRequestedIdentity;
    QByteArray mLastRequestedDraftIdentity;
    QByteArray mLatestRequestedIdentity;
    bool mIsEnabled = false;
    bool mIsBusy = false;
    bool mHasDebouncedSource = false;
    /// The draft delay elapsed while a build ran; request the draft when the build ends.
    bool mIsDraftDue = false;
};
} // namespace ludus::editor
