#include "internal/render_graph_live_build.h"
#include "internal/render_graph_document.h"

#include <ludus/foundation/base/types.h>

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 DEBOUNCE_MILLISECONDS = 250;
/// The engine-context idle delay for shader drafts (docs/architecture/code-editor.md#engine-context).
constexpr foundation::int32 DRAFT_IDLE_MILLISECONDS = 500;
constexpr foundation::int32 DRAFT_GESTURE_MILLISECONDS = 100;
} // namespace
QByteArray ComputeRenderGraphBuildIdentity(const RenderGraphDocument& document,
                                           const QString& configuration,
                                           RenderGraphSource source)
{
    QCryptographicHash identity(QCryptographicHash::Sha256);
    // Where the sources live is part of the build: a project copy of the engine default has the
    // same bytes as the prebuilt default but must still be cooked into its own package.
    const QByteArray location =
        (document.IsBuiltIn() == true ? QByteArrayLiteral("built-in:") : QByteArrayLiteral("project:")) +
        document.GetPackageRoot().toUtf8() + QByteArrayLiteral("/") + document.GetRootGraph().toUtf8();
    identity.addData(QByteArray::number(location.size()));
    identity.addData(QByteArrayLiteral(":"));
    identity.addData(location);
    const QByteArray configurationText = configuration.toUtf8();
    identity.addData(QByteArray::number(configurationText.size()));
    identity.addData(QByteArrayLiteral(":"));
    identity.addData(configurationText);
    for (const QString& file : document.GetFiles(source))
    {
        QByteArray bytes = source == RenderGraphSource::Saved ? document.GetSaved(file) : document.GetDraft(file);
        if (file.endsWith(QStringLiteral(".lurender.json")) == true)
        {
            const QJsonDocument parsed = QJsonDocument::fromJson(bytes);
            if (parsed.isObject() == true)
            {
                QJsonObject graph = parsed.object();
                QJsonArray configurations = graph.value(QStringLiteral("configurations")).toArray();
                for (qsizetype i = 0; i < configurations.size(); ++i)
                {
                    QJsonObject selected = configurations[i].toObject();
                    selected.remove(QStringLiteral("layout"));
                    configurations[i] = selected;
                }
                graph.insert(QStringLiteral("configurations"), configurations);
                bytes = QJsonDocument(graph).toJson(QJsonDocument::Compact);
            }
        }
        const QByteArray path = file.toUtf8();
        identity.addData(QByteArray::number(path.size()));
        identity.addData(QByteArrayLiteral(":"));
        identity.addData(path);
        identity.addData(QByteArray::number(bytes.size()));
        identity.addData(QByteArrayLiteral(":"));
        identity.addData(bytes);
    }
    return identity.result();
}
RenderGraphLiveBuild::RenderGraphLiveBuild(QObject* parentOrNull) : QObject(parentOrNull)
{
    mTimer.setSingleShot(true);
    mTimer.setInterval(DEBOUNCE_MILLISECONDS);
    connect(&mTimer, &QTimer::timeout, this, [this]() {
        // A draft build of the same bytes already covers a save made after it.
        if (mIsEnabled == false || IsRequested(mCurrentIdentity) == true)
        {
            return;
        }
        if (mIsBusy == true)
        {
            mTimer.start();
            return;
        }
        // A pending draft build contains these saved bytes and acknowledges them when it starts.
        if (isDraftPending() == true)
        {
            return;
        }
        Q_EMIT BuildRequested();
    });
    mDraftTimer.setSingleShot(true);
    mDraftTimer.setInterval(DRAFT_IDLE_MILLISECONDS);
    connect(&mDraftTimer, &QTimer::timeout, this, [this]() {
        if (mIsEnabled == false)
        {
            return;
        }
        if (mIsBusy == true)
        {
            // Wait for the running build without polling; SetBusy(false) requests it.
            mIsDraftDue = true;
            return;
        }
        mIsDraftDue = false;
        Q_EMIT DraftBuildRequested();
    });
}
void RenderGraphLiveBuild::SetEnabled(bool isEnabled)
{
    mIsEnabled = isEnabled;
    if (isEnabled == false)
    {
        mTimer.stop();
        mDraftTimer.stop();
        mIsDraftDue = false;
    }
    else
    {
        schedule();
    }
}
void RenderGraphLiveBuild::SetBusy(bool isBusy)
{
    mIsBusy = isBusy;
    if (isBusy == false)
    {
        if (mIsDraftDue == true)
        {
            mDraftTimer.start(0);
        }
        schedule();
    }
}
void RenderGraphLiveBuild::Schedule(const QByteArray& identity, bool hasDebouncedSource)
{
    mCurrentIdentity = identity;
    mHasDebouncedSource = hasDebouncedSource;
    schedule();
}
void RenderGraphLiveBuild::MarkRequested(const QByteArray& identity)
{
    mLastRequestedIdentity = identity;
    mLatestRequestedIdentity = identity;
}
void RenderGraphLiveBuild::ScheduleDraft(RenderGraphDraftTiming timing)
{
    if (mIsEnabled == false)
    {
        return;
    }
    if (timing == RenderGraphDraftTiming::Gesture)
    {
        // A request already waits, on the timer or for the running build: it builds this edit too.
        if (isDraftPending() == false)
        {
            mDraftTimer.start(DRAFT_GESTURE_MILLISECONDS);
        }
        return;
    }
    mIsDraftDue = false;
    mDraftTimer.start(DRAFT_IDLE_MILLISECONDS);
}
void RenderGraphLiveBuild::MarkDraftRequested(const QByteArray& identity)
{
    mLastRequestedDraftIdentity = identity;
    mLatestRequestedIdentity = identity;
}
bool RenderGraphLiveBuild::IsRequested(const QByteArray& identity) const
{
    return identity.isEmpty() == false &&
           (identity == mLastRequestedIdentity || identity == mLastRequestedDraftIdentity);
}
bool RenderGraphLiveBuild::IsLatestRequest(const QByteArray& identity) const
{
    return identity.isEmpty() == false && identity == mLatestRequestedIdentity;
}
foundation::int32 RenderGraphLiveBuild::GetDraftIdleMilliseconds() noexcept
{
    return DRAFT_IDLE_MILLISECONDS;
}
foundation::int32 RenderGraphLiveBuild::GetDraftGestureMilliseconds() noexcept
{
    return DRAFT_GESTURE_MILLISECONDS;
}
void RenderGraphLiveBuild::Reset()
{
    mTimer.stop();
    mDraftTimer.stop();
    mCurrentIdentity.clear();
    mLastRequestedIdentity.clear();
    mLastRequestedDraftIdentity.clear();
    mLatestRequestedIdentity.clear();
    mHasDebouncedSource = false;
    mIsDraftDue = false;
}
bool RenderGraphLiveBuild::isDraftPending() const
{
    return mDraftTimer.isActive() == true || mIsDraftDue == true;
}
void RenderGraphLiveBuild::schedule()
{
    if (mIsEnabled == true && mCurrentIdentity.isEmpty() == false && IsRequested(mCurrentIdentity) == false)
    {
        mTimer.start(mHasDebouncedSource == true ? 0 : DEBOUNCE_MILLISECONDS);
    }
}
} // namespace ludus::editor
