#pragma once

#include <ludus/foundation/base/types.h>

#include "internal/code_document.h"

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QTimer>

#if !defined(Q_OS_WASM)
#    include <QProcess>
#    include <QThread>
#endif

namespace ludus::editor
{
class CodeDocumentController;

/// Kind of difference between the current buffer and the Git HEAD baseline (CE18).
/// Paired with distinct shapes in both the gutter and overview ruler so meaning
/// never relies on color alone (CE19).
enum class CodeChangeKind : foundation::uint8
{
    /// Lines present in the current buffer that are absent in HEAD (solid bar).
    Added,
    /// Lines in the current buffer that replace different lines in HEAD (outlined bar).
    Modified,
    /// Lines removed from HEAD, anchored on an adjacent surviving line (triangle).
    Deleted,
};

/// One contiguous diff hunk anchored to the current buffer (CE18).
struct CodeChangeHunk final
{
    CodeChangeKind Kind = CodeChangeKind::Modified;
    /// Zero-based anchor line in the current buffer.
    foundation::int32 Line = 0;
    /// Number of lines in the current buffer (0 for Deleted).
    foundation::int32 LineCount = 0;
    /// True when a Deleted hunk sits immediately after the final line of the buffer.
    bool IsAfterLastLine = false;
    /// Zero-based starting line in the HEAD baseline.
    foundation::int32 OriginalStartLine = 0;
    /// Number of lines removed or replaced from the HEAD baseline.
    foundation::int32 OriginalLineCount = 0;
    /// Exact UTF-8 bytes of the current buffer span covered by this hunk.
    foundation::usize CurrentStartByte = 0;
    foundation::usize CurrentEndByte = 0;
    /// Exact UTF-8 bytes from the HEAD baseline that restore this hunk.
    QByteArray OriginalBytes;

    [[nodiscard]] bool operator==(const CodeChangeHunk& other) const noexcept = default;
};

/// Compute line-based change hunks between a HEAD baseline and the current buffer
/// using the shared Myers sequence diff (FoundationContainers).
/// @return False when either input exceeds the normal file limit; `outHunks` is cleared.
[[nodiscard]] bool
ComputeCodeChangeHunks(const QByteArray& baselineUtf8, const QByteArray& currentUtf8, QList<CodeChangeHunk>& outHunks);

/// Human-readable label for a change kind ("Added", "Modified" or "Deleted").
[[nodiscard]] QString DescribeCodeChangeKind(CodeChangeKind kind);

/// Build a single-hunk revert description in UTF-8 bytes. Returns false if the
/// hunk's byte range lies outside `currentUtf8`.
[[nodiscard]] bool
BuildRevertChangeEdit(const QByteArray& currentUtf8, const CodeChangeHunk& hunk, CodeTextEdit& outEdit);

/// Asynchronous Git HEAD baseline loader and Myers diff service for one open
/// document (CE18). Never blocks the UI thread, never runs a shell, and performs
/// no periodic polling. When Git is unavailable, the file is outside a repository
/// or untracked, or the host is Wasm (CE24), it publishes empty markers with no error.
class CodeChangeMarkerService final : public QObject
{
    Q_OBJECT
public:
    explicit CodeChangeMarkerService(QObject* parentOrNull = nullptr);
    ~CodeChangeMarkerService() override;
    CodeChangeMarkerService(const CodeChangeMarkerService&) = delete;
    CodeChangeMarkerService& operator=(const CodeChangeMarkerService&) = delete;

    /// Whether Git change markers are supported on this host (false on Wasm or without git).
    [[nodiscard]] static bool IsGitAvailable();
    /// Human-readable availability message for browser/unavailable status reporting (CE24).
    [[nodiscard]] static QString GetUnavailableReason();

    /// Load the Git HEAD baseline for `filePath` asynchronously, then diff against `currentUtf8`.
    /// Passing an empty path clears all markers and cancels pending work.
    void LoadForFile(const QString& filePath, const QByteArray& currentUtf8);
    /// Supply an explicit HEAD baseline directly (used by tests and offline callers)
    /// and schedule a diff against `currentUtf8`.
    void SetBaseline(const QByteArray& baselineUtf8, const QByteArray& currentUtf8);
    /// Re-diff the cached baseline against updated buffer bytes after a short debounce.
    void ScheduleDiff(const QByteArray& currentUtf8);
    /// Clear the cached baseline and all published hunks, cancelling in-flight work.
    void Clear();

    /// Latest computed change hunks for the current document.
    [[nodiscard]] const QList<CodeChangeHunk>& GetHunks() const noexcept
    {
        return mHunks;
    }
    [[nodiscard]] bool HasBaseline() const noexcept
    {
        return mHasBaseline;
    }
    /// Revert hunk at `index` through `controller` as one undoable edit set.
    /// Returns false when out of range, read-only, or the document changed.
    [[nodiscard]] bool RevertHunk(foundation::int32 index, CodeDocumentController& inoutController);

Q_SIGNALS:
    /// Published hunks changed (or were cleared).
    void HunksChanged(const QList<CodeChangeHunk>& hunks);
    /// A revert succeeded and was applied as one undoable edit.
    void HunkReverted(const QString& description);

private:
    void cancelWork();
    void startDiffWorker();
#if !defined(Q_OS_WASM)
    void startGitTopLevel();
    void startGitShowHead();
    void handleGitProcessFinished(int exitCode);
    void finishDiffResult(foundation::uint64 generation, const QList<CodeChangeHunk>& hunks);

    enum class GitStep : foundation::uint8
    {
        Idle,
        TopLevel,
        ShowHead,
    };

    QProcess mGitProcess;
    GitStep mGitStep = GitStep::Idle;
    QString mGitExecutable;
    QString mFilePath;
    QString mRepoRoot;
    QByteArray mGitOutput;
    QThread* mDiffThreadOrNull = nullptr;
#endif
    QByteArray mBaselineUtf8;
    QByteArray mPendingCurrentUtf8;
    QList<CodeChangeHunk> mHunks;
    QTimer mDebounceTimer;
    foundation::uint64 mGeneration = 0;
    bool mHasBaseline = false;
    bool mIsDiffRunning = false;
    bool mHasQueuedDiff = false;
};
} // namespace ludus::editor
