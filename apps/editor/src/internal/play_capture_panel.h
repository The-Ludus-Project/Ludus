#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/play_capture.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QLabel;
class QPushButton;
class QSpinBox;
QT_END_NAMESPACE

namespace ludus::editor
{
class EditorController;

/// What the Script workspace knows when a capture is taken or replayed.
struct PlayCaptureContext
{
    /// Project root; the capture file lives under its out/ directory.
    QString Root;
    /// Key of the cooked package the Script workspace shows.
    QString Package;
    /// Asset of the selected program, as Script Debug names it.
    QString Asset;
    /// Line of the selected rule or source line to stop at; 0 when nothing is selected.
    foundation::int64 BookmarkLine = 0;
    /// Whether Script Debug can take a request (PlaySnapshot::CanDebugScripts), none is in flight and the maps are
    /// current.
    bool IsReady = false;
};

/// @brief Script Debug controls that capture a Play run and replay it to a bookmark.
///
/// **Capture Play** saves the running generation's trace with the reviewer's stated expectation
/// and a bookmark at the selected line before the last captured interaction. **Replay to Bookmark**
/// refuses incomplete or mismatched captures and presses that Script Debug cannot reproduce.
/// For supported captures it restarts behavior, replays the captured
/// presses before the bookmark and stops at its line. After Continue it compares the resumed
/// decisions with the capture. **Summarize Rule Activity** is opt-in: each click reads the trace and shows
/// the execution's fresh inputs, rule evaluations and door command outcomes, keeping earlier executions'
/// counts beside their identity. Requests go through EditorController::ScriptCommand, one at a time.
class PlayCapturePanel final : public QWidget
{
    Q_OBJECT
public:
    explicit PlayCapturePanel(EditorController& inoutController, QWidget* parentOrNull = nullptr);
    /// Updates the workspace context and the enabled state of the buttons.
    void SetContext(const PlayCaptureContext& context);
    /// Status of the last capture or replay, as the label shows it.
    [[nodiscard]] QString GetStatus() const;
    /// Rule activity summaries shown, newest first, one per execution.
    [[nodiscard]] const QList<PlayRuleActivity>& GetRuleActivity() const noexcept
    {
        return mActivity;
    }

private:
    enum class Step : foundation::uint8
    {
        Idle,
        Capture,
        Summary,
        Inspect,
        Restart,
        Interact,
        Breakpoint,
        Stop,
        AwaitResume,
        Compare,
    };
    void capture();
    void replay();
    void advance();
    void send(Step step);
    void finishStep(Step step);
    void fail(const QString& message);
    void setStatus(const QString& message);
    void refreshButtons();
    EditorController& mController;
    PlayCaptureContext mContext;
    QSpinBox* mCommands;
    QSpinBox* mTick;
    QPushButton* mCapture;
    QPushButton* mReplay;
    QPushButton* mSummarize;
    QLabel* mStatus;
    QLabel* mActivityText;
    /// Summaries kept for the executions seen, newest first and at most MAX_RULE_ACTIVITY.
    QList<PlayRuleActivity> mActivity;
    Step mStep = Step::Idle;
    bool mIsAwaiting = false;
    QJsonObject mCaptureFile;
    PlayCaptureBookmark mBookmark;
    foundation::int64 mRemainingInteractions = 0;
    QString mResumeExecution;
};
} // namespace ludus::editor
