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
    void MarkRequested(const QByteArray& identity);
    /// Restart the draft lane's idle delay after a shader draft edit. DraftBuildRequested follows
    /// once no edit arrives for the delay and no build is running; nothing happens while disabled.
    void ScheduleDraft();
    /// Record that the draft with `identity` was submitted, so the draft lane skips it.
    void MarkDraftRequested(const QByteArray& identity);
    /// Whether either lane already submitted `identity`; the workspace asks before building a
    /// draft the lane requested.
    [[nodiscard]] bool IsRequested(const QByteArray& identity) const;
    /// The pause after the last shader draft edit before its build is requested (milliseconds).
    [[nodiscard]] static foundation::int32 GetDraftIdleMilliseconds() noexcept;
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
    bool mIsEnabled = false;
    bool mIsBusy = false;
    bool mHasDebouncedSource = false;
    /// The draft delay elapsed while a build ran; request the draft when the build ends.
    bool mIsDraftDue = false;
};
} // namespace ludus::editor
