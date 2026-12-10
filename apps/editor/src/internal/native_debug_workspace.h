#pragma once

#include "internal/code_document.h"
#include "internal/dap_client.h"
#include "internal/debug_inspection.h"

#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QList>
#include <QSet>
#include <QString>
#include <QTextCursor>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
class CodeDocumentTab;
class CodeEditorArea;
class EditorController;

class NativeDebugWorkspace final : public QWidget
{
    Q_OBJECT
public:
    NativeDebugWorkspace(EditorController& inoutController,
                         CodeEditorArea& inoutCodeArea,
                         QWidget* parentOrNull = nullptr);

Q_SIGNALS:
    void SourceRevealed();

private:
    struct Breakpoint
    {
        QTextCursor Anchor;
        int Line = 0;
        int ResolvedLine = 0;
        qint64 AdapterId = 0;
        QString Condition;
        QString HitCondition;
        QString LogMessage;
        QString Message;
        bool IsVerified = false;
        bool IsTemporary = false;
    };

    struct BreakpointRequest
    {
        QString Path;
        QList<int> Lines;
    };

    void attach();
    void refreshPlay();
    void bindTabs();
    void toggleBreakpoint(CodeDocumentTab& inoutTab, int line, bool isTemporary = false);
    void editBreakpoint();
    void sendBreakpoints(const QString& path);
    void paintDebugState();
    void onEvent(const QString& event, const QJsonObject& body);
    void onReply(int request, const QString& command, const QJsonObject& body, const QString& error);
    void clearStop(const QString& message);
    void requestFrame(int index);
    void step(const QString& command);
    void detach();
    void runToCursor();
    void updateControls();

    EditorController& mController;
    CodeEditorArea& mCodeArea;
    DebugInspection* mInspection;
    QPushButton* mAttach;
    QPushButton* mDisconnect;
    QPushButton* mRunToCursor;
    QPushButton* mBreakpointOptions;
    QList<QPushButton*> mSteps;
    DapClient mClient;
    QHash<QString, QList<Breakpoint>> mBreakpoints;
    QHash<int, BreakpointRequest> mBreakpointRequests;
    QHash<QString, int> mLatestBreakpointRequests;
    QList<DebugFrameLocation> mFrames;
    QList<qint64> mFrameIds;
    QHash<QString, CodeDocumentIdentity> mStopRevisions;
    QSet<QString> mDirtyBreakpointPaths;
    QString mProject;
    QString mStopSummary;
    QString mTemporaryPath;
    QString mAuthorizationRequest;
    QString mFailure;
    QTimer mAuthorizationTimeout;
    QJsonObject mCapabilities;
    foundation::uint64 mPlayEpoch = 0;
    foundation::uint64 mStop = 0;
    qint64 mPid = 0;
    qint64 mThread = 0;
    int mStackRequest = 0;
    int mScopesRequest = 0;
    int mVariablesRequest = 0;
    int mExecutionRequest = 0;
    int mTemporaryRequest = 0;
    bool mIsConfigured = false;
    bool mShouldAttachOnPlay = false;
    bool mIsDisconnecting = false;
};
} // namespace ludus::editor
