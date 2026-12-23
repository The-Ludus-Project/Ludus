#include "internal/code_change_markers.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sequence_diff.hpp>

#include "internal/code_document_controller.h"
#include "internal/code_file_limits.h"

#include <QByteArrayView>
#include <QDir>
#include <QFileInfo>
#include <QMetaObject>
#include <QStandardPaths>

// Thanks to Eugene W. Myers, "An O(ND) Difference Algorithm and Its Variations",
// Algorithmica 1(2), 1986, pp. 251-266, DOI 10.1007/BF01840446, implemented in
// FoundationContainers (sequence_diff.hpp). Git HEAD is read with
// `git --no-optional-locks show HEAD:<path>` via QProcess arguments (no shell).
namespace ludus::editor
{
namespace
{
using namespace foundation;

constexpr int32 DIFF_DEBOUNCE_MILLISECONDS = 180;
#if !defined(Q_OS_WASM)
constexpr int32 GIT_TIMEOUT_MILLISECONDS = 5000;
#endif
constexpr uint64 FNV1A_OFFSET = 14695981039346656037ULL;
constexpr uint64 FNV1A_PRIME = 1099511628211ULL;

struct LineSlice final
{
    usize StartByte = 0;
    usize EndByte = 0;
    uint64 Hash = 0;
};

[[nodiscard]] uint64 HashBytes(QByteArrayView slice) noexcept
{
    uint64 hash = FNV1A_OFFSET;
    for (const char byte : slice)
    {
        hash ^= static_cast<uint64>(static_cast<uint8>(byte));
        hash *= FNV1A_PRIME;
    }
    return hash;
}

void SplitLines(const QByteArray& bytes, Array<LineSlice>& outLines)
{
    outLines.Clear();
    const usize size = static_cast<usize>(bytes.size());
    if (size == 0)
    {
        return;
    }
    usize lineStart = 0;
    for (usize index = 0; index < size; ++index)
    {
        if (bytes.at(static_cast<isize>(index)) == '\n')
        {
            const usize lineEnd = index + 1;
            const QByteArrayView slice(bytes.constData() + lineStart, static_cast<isize>(lineEnd - lineStart));
            outLines.Add(LineSlice{lineStart, lineEnd, HashBytes(slice)});
            lineStart = lineEnd;
        }
    }
    if (lineStart < size)
    {
        const QByteArrayView slice(bytes.constData() + lineStart, static_cast<isize>(size - lineStart));
        outLines.Add(LineSlice{lineStart, size, HashBytes(slice)});
    }
}

struct LineDocument final
{
    const QByteArray& Bytes;
    const Array<LineSlice>& Lines;
};

[[nodiscard]] CodeChangeHunk MakeHunk(const SequenceDiffHunk& diff,
                                      const LineDocument& baseline, // NOLINT(bugprone-easily-swappable-parameters)
                                      const LineDocument& current)
{
    CodeChangeHunk result;
    result.OriginalStartLine = static_cast<int32>(diff.BeforeStart);
    result.OriginalLineCount = static_cast<int32>(diff.BeforeCount);
    if (diff.BeforeCount == 0)
    {
        result.Kind = CodeChangeKind::Added;
    }
    else if (diff.AfterCount == 0)
    {
        result.Kind = CodeChangeKind::Deleted;
    }
    else
    {
        result.Kind = CodeChangeKind::Modified;
    }

    if (diff.BeforeCount > 0)
    {
        const usize origStart = baseline.Lines[diff.BeforeStart].StartByte;
        const usize origEnd = baseline.Lines[diff.BeforeStart + diff.BeforeCount - 1].EndByte;
        result.OriginalBytes =
            baseline.Bytes.mid(static_cast<isize>(origStart), static_cast<isize>(origEnd - origStart));
    }

    if (diff.AfterCount > 0)
    {
        result.Line = static_cast<int32>(diff.AfterStart);
        result.LineCount = static_cast<int32>(diff.AfterCount);
        result.CurrentStartByte = current.Lines[diff.AfterStart].StartByte;
        result.CurrentEndByte = current.Lines[diff.AfterStart + diff.AfterCount - 1].EndByte;
    }
    else
    {
        // Deleted hunk: anchor on the surviving adjacent line, or after the final line.
        const usize afterTotal = current.Lines.GetSize();
        if (afterTotal == 0)
        {
            result.Line = 0;
            result.IsAfterLastLine = false;
            result.CurrentStartByte = 0;
            result.CurrentEndByte = 0;
        }
        else if (diff.AfterStart >= afterTotal)
        {
            result.Line = static_cast<int32>(afterTotal - 1);
            result.IsAfterLastLine = true;
            result.CurrentStartByte = static_cast<usize>(current.Bytes.size());
            result.CurrentEndByte = result.CurrentStartByte;
        }
        else
        {
            result.Line = static_cast<int32>(diff.AfterStart);
            result.IsAfterLastLine = false;
            result.CurrentStartByte = current.Lines[diff.AfterStart].StartByte;
            result.CurrentEndByte = result.CurrentStartByte;
        }
    }
    return result;
}
} // namespace

bool ComputeCodeChangeHunks(const QByteArray& baselineUtf8,
                            const QByteArray& currentUtf8,
                            QList<CodeChangeHunk>& outHunks)
{
    outHunks.clear();
    if (static_cast<usize>(baselineUtf8.size()) > CODE_FILE_NORMAL_LIMIT_BYTES ||
        static_cast<usize>(currentUtf8.size()) > CODE_FILE_NORMAL_LIMIT_BYTES)
    {
        return false;
    }
    if (baselineUtf8 == currentUtf8)
    {
        return true;
    }
    Array<LineSlice> beforeLines;
    Array<LineSlice> afterLines;
    SplitLines(baselineUtf8, beforeLines);
    SplitLines(currentUtf8, afterLines);
    if (beforeLines.GetSize() > CODE_FILE_NORMAL_LIMIT_LINES || afterLines.GetSize() > CODE_FILE_NORMAL_LIMIT_LINES)
    {
        return false;
    }

    const auto linesEqual = [&baselineUtf8, &currentUtf8](const LineSlice& left,
                                                          const LineSlice& right) noexcept -> bool {
        if (left.Hash != right.Hash || (left.EndByte - left.StartByte) != (right.EndByte - right.StartByte))
        {
            return false;
        }
        const QByteArrayView leftView(baselineUtf8.constData() + left.StartByte,
                                      static_cast<isize>(left.EndByte - left.StartByte));
        const QByteArrayView rightView(currentUtf8.constData() + right.StartByte,
                                       static_cast<isize>(right.EndByte - right.StartByte));
        return leftView == rightView;
    };

    Array<SequenceDiffHunk> diffHunks;
    const BorrowedView<const LineSlice> beforeView(beforeLines.GetData(), beforeLines.GetSize());
    const BorrowedView<const LineSlice> afterView(afterLines.GetData(), afterLines.GetSize());
    const SequenceDiffStatus status = ComputeSequenceDiff(beforeView, afterView, diffHunks, linesEqual);
    const LineDocument baselineDocument{baselineUtf8, beforeLines};
    const LineDocument currentDocument{currentUtf8, afterLines};
    if (status == SequenceDiffStatus::LimitExceeded)
    {
        // Large rewrite beyond Myers' edit bound: collapse differing middle into one hunk.
        usize prefix = 0;
        const usize minLines =
            beforeLines.GetSize() < afterLines.GetSize() ? beforeLines.GetSize() : afterLines.GetSize();
        while (prefix < minLines && linesEqual(beforeLines[prefix], afterLines[prefix]) == true)
        {
            ++prefix;
        }
        usize beforeEnd = beforeLines.GetSize();
        usize afterEnd = afterLines.GetSize();
        while (beforeEnd > prefix && afterEnd > prefix &&
               linesEqual(beforeLines[beforeEnd - 1], afterLines[afterEnd - 1]) == true)
        {
            --beforeEnd;
            --afterEnd;
        }
        if (beforeEnd > prefix || afterEnd > prefix)
        {
            const SequenceDiffHunk summary =
            {
                .BeforeStart = prefix,
                .BeforeCount = beforeEnd - prefix,
                .AfterStart = prefix,
                .AfterCount = afterEnd - prefix,
            };
            outHunks.append(MakeHunk(summary, baselineDocument, currentDocument));
        }
        return true;
    }
    if (status != SequenceDiffStatus::Ok)
    {
        return false;
    }
    outHunks.reserve(static_cast<isize>(diffHunks.GetSize()));
    for (usize index = 0; index < diffHunks.GetSize(); ++index)
    {
        outHunks.append(MakeHunk(diffHunks[index], baselineDocument, currentDocument));
    }
    return true;
}

QString DescribeCodeChangeKind(CodeChangeKind kind)
{
    switch (kind)
    {
        case CodeChangeKind::Added:
            return QStringLiteral("Added");
        case CodeChangeKind::Modified:
            return QStringLiteral("Modified");
        case CodeChangeKind::Deleted:
            return QStringLiteral("Deleted");
    }
    return QStringLiteral("Modified");
}

bool BuildRevertChangeEdit(const QByteArray& currentUtf8, const CodeChangeHunk& hunk, CodeTextEdit& outEdit)
{
    const usize size = static_cast<usize>(currentUtf8.size());
    if (hunk.CurrentStartByte > size || hunk.CurrentEndByte > size || hunk.CurrentEndByte < hunk.CurrentStartByte)
    {
        return false;
    }
    outEdit =
    {
        .StartBytes = hunk.CurrentStartByte,
        .RemovedBytes = hunk.CurrentEndByte - hunk.CurrentStartByte,
        .Inserted = {hunk.OriginalBytes.constData(), static_cast<usize>(hunk.OriginalBytes.size())},
    };
    return true;
}

CodeChangeMarkerService::CodeChangeMarkerService(QObject* parentOrNull) : QObject(parentOrNull)
{
    mDebounceTimer.setSingleShot(true);
    mDebounceTimer.setInterval(DIFF_DEBOUNCE_MILLISECONDS);
    connect(&mDebounceTimer, &QTimer::timeout, this, &CodeChangeMarkerService::startDiffWorker);
#if !defined(Q_OS_WASM)
    connect(&mGitProcess, &QProcess::readyReadStandardOutput, this, [this]() {
        const QByteArray chunk = mGitProcess.readAllStandardOutput();
        if (static_cast<usize>(mGitOutput.size()) + static_cast<usize>(chunk.size()) > CODE_FILE_NORMAL_LIMIT_BYTES)
        {
            mGitProcess.kill();
            mGitOutput.clear();
            mGitStep = GitStep::Idle;
            return;
        }
        mGitOutput.append(chunk);
    });
    connect(&mGitProcess, &QProcess::finished, this, [this](int exitCode, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit)
        {
            mGitStep = GitStep::Idle;
            mGitOutput.clear();
            return;
        }
        handleGitProcessFinished(exitCode);
    });
    connect(&mGitProcess, &QProcess::errorOccurred, this, [this](QProcess::ProcessError) {
        mGitStep = GitStep::Idle;
        mGitOutput.clear();
    });
#endif
}

CodeChangeMarkerService::~CodeChangeMarkerService()
{
    cancelWork();
}

bool CodeChangeMarkerService::IsGitAvailable()
{
#if defined(Q_OS_WASM)
    return false;
#else
    return QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty() == false;
#endif
}

QString CodeChangeMarkerService::GetUnavailableReason()
{
#if defined(Q_OS_WASM)
    return QStringLiteral("Git change markers are unavailable in the browser editor.");
#else
    if (IsGitAvailable() == false)
    {
        return QStringLiteral("Git was not found on PATH; change markers are unavailable.");
    }
    return {};
#endif
}

void CodeChangeMarkerService::cancelWork()
{
    ++mGeneration;
    mDebounceTimer.stop();
#if !defined(Q_OS_WASM)
    mHasQueuedDiff = false;
    mGitStep = GitStep::Idle;
    mGitOutput.clear();
    if (mGitProcess.state() != QProcess::NotRunning)
    {
        mGitProcess.kill();
        mGitProcess.waitForFinished(GIT_TIMEOUT_MILLISECONDS);
    }
    if (mDiffThreadOrNull != nullptr)
    {
        mDiffThreadOrNull->wait();
        delete mDiffThreadOrNull;
        mDiffThreadOrNull = nullptr;
    }
    mIsDiffRunning = false;
#endif
}

void CodeChangeMarkerService::Clear()
{
    cancelWork();
    mBaselineUtf8.clear();
    mPendingCurrentUtf8.clear();
    mHasBaseline = false;
#if !defined(Q_OS_WASM)
    mFilePath.clear();
    mRepoRoot.clear();
#endif
    if (mHunks.isEmpty() == false)
    {
        mHunks.clear();
        Q_EMIT HunksChanged(mHunks);
    }
}

void CodeChangeMarkerService::LoadForFile(const QString& filePath, const QByteArray& currentUtf8)
{
    Clear();
#if defined(Q_OS_WASM)
    static_cast<void>(filePath);
    static_cast<void>(currentUtf8);
    return;
#else
    if (filePath.isEmpty() == true)
    {
        return;
    }
    mGitExecutable = QStandardPaths::findExecutable(QStringLiteral("git"));
    if (mGitExecutable.isEmpty() == true)
    {
        return;
    }
    const QFileInfo info(filePath);
    if (info.exists() == false || info.isFile() == false)
    {
        return;
    }
    mFilePath = info.canonicalFilePath();
    mPendingCurrentUtf8 = currentUtf8;
    startGitTopLevel();
#endif
}

void CodeChangeMarkerService::SetBaseline(const QByteArray& baselineUtf8, const QByteArray& currentUtf8)
{
    cancelWork();
    mBaselineUtf8 = baselineUtf8;
    mPendingCurrentUtf8 = currentUtf8;
    mHasBaseline = true;
    startDiffWorker();
}

void CodeChangeMarkerService::ScheduleDiff(const QByteArray& currentUtf8)
{
    if (mHasBaseline == false)
    {
        mPendingCurrentUtf8 = currentUtf8;
        return;
    }
    mPendingCurrentUtf8 = currentUtf8;
    mDebounceTimer.start();
}

void CodeChangeMarkerService::startDiffWorker()
{
    if (mHasBaseline == false)
    {
        return;
    }
#if defined(Q_OS_WASM)
    QList<CodeChangeHunk> hunks;
    static_cast<void>(ComputeCodeChangeHunks(mBaselineUtf8, mPendingCurrentUtf8, hunks));
    if (hunks != mHunks)
    {
        mHunks = hunks;
        Q_EMIT HunksChanged(mHunks);
    }
#else
    if (mIsDiffRunning == true)
    {
        mHasQueuedDiff = true;
        return;
    }
    if (mDiffThreadOrNull != nullptr)
    {
        mDiffThreadOrNull->wait();
        delete mDiffThreadOrNull;
        mDiffThreadOrNull = nullptr;
    }
    mIsDiffRunning = true;
    mHasQueuedDiff = false;
    const uint64 generation = mGeneration;
    const QByteArray baseline = mBaselineUtf8;
    const QByteArray current = mPendingCurrentUtf8;
    mDiffThreadOrNull = QThread::create([this, generation, baseline, current]() {
        QList<CodeChangeHunk> hunks;
        static_cast<void>(ComputeCodeChangeHunks(baseline, current, hunks));
        QMetaObject::invokeMethod(
            this,
            [this, generation, hunks]() { finishDiffResult(generation, hunks); },
            Qt::QueuedConnection);
    });
    mDiffThreadOrNull->start();
#endif
}

#if !defined(Q_OS_WASM)
void CodeChangeMarkerService::finishDiffResult(uint64 generation, const QList<CodeChangeHunk>& hunks)
{
    mIsDiffRunning = false;
    if (generation != mGeneration)
    {
        return;
    }
    if (hunks != mHunks)
    {
        mHunks = hunks;
        Q_EMIT HunksChanged(mHunks);
    }
    if (mHasQueuedDiff == true)
    {
        startDiffWorker();
    }
}

void CodeChangeMarkerService::startGitTopLevel()
{
    mGitOutput.clear();
    mGitStep = GitStep::TopLevel;
    const QString directory = QFileInfo(mFilePath).absolutePath();
    mGitProcess.start(mGitExecutable,
                      {QStringLiteral("-C"),
                       directory,
                       QStringLiteral("--no-optional-locks"),
                       QStringLiteral("rev-parse"),
                       QStringLiteral("--show-toplevel")});
}

void CodeChangeMarkerService::startGitShowHead()
{
    const QString relativePath = QDir(mRepoRoot).relativeFilePath(mFilePath);
    if (relativePath.isEmpty() == true || relativePath.startsWith(QStringLiteral("..")) == true ||
        QDir::isAbsolutePath(relativePath) == true)
    {
        mGitStep = GitStep::Idle;
        return;
    }
    mGitOutput.clear();
    mGitStep = GitStep::ShowHead;
    mGitProcess.start(mGitExecutable,
                      {QStringLiteral("-C"),
                       mRepoRoot,
                       QStringLiteral("--no-optional-locks"),
                       QStringLiteral("show"),
                       QStringLiteral("HEAD:") + QDir::fromNativeSeparators(relativePath)});
}

void CodeChangeMarkerService::handleGitProcessFinished(int exitCode)
{
    const GitStep finishedStep = mGitStep;
    mGitStep = GitStep::Idle;
    if (exitCode != 0)
    {
        mGitOutput.clear();
        return;
    }
    if (finishedStep == GitStep::TopLevel)
    {
        mRepoRoot = QString::fromUtf8(mGitOutput).trimmed();
        mGitOutput.clear();
        if (mRepoRoot.isEmpty() == false)
        {
            startGitShowHead();
        }
        return;
    }
    if (finishedStep == GitStep::ShowHead)
    {
        mBaselineUtf8 = mGitOutput;
        mGitOutput.clear();
        mHasBaseline = true;
        startDiffWorker();
    }
}
#endif

bool CodeChangeMarkerService::RevertHunk(int32 index, CodeDocumentController& inoutController)
{
    if (index < 0 || index >= mHunks.size() || inoutController.IsBound() == false)
    {
        return false;
    }
    const CodeChangeHunk hunk = mHunks.at(index);
    const CodeTextCapture capture = inoutController.Capture();
    CodeTextEdit edit;
    if (BuildRevertChangeEdit(capture.Text, hunk, edit) == false)
    {
        return false;
    }
    const CodeTextSelection beforeSelection = inoutController.CaptureSelection();
    const CodeTextSelection beforeSelections[] = {beforeSelection};
    const CodeTextEdit edits[] = {edit};
    const CodeEditSet editSet =
    {
        .Edits = {edits, 1},
        .Before = {{beforeSelections, 1}},
        .After = {},
        .Transaction = {},
    };
    const CodeEditStatus status = inoutController.ApplyEditSet(capture.Identity, editSet);
    if (status != CodeEditStatus::Ok)
    {
        return false;
    }
    const QString description =
        QStringLiteral("Reverted %1 change at line %2").arg(DescribeCodeChangeKind(hunk.Kind)).arg(hunk.Line + 1);
    Q_EMIT HunkReverted(description);
    ScheduleDiff(inoutController.Capture().Text);
    return true;
}
} // namespace ludus::editor
