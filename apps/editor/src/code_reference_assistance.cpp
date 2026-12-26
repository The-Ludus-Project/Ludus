#include "internal/code_reference_assistance.h"

#include "internal/code_document_controller.h"
#include "internal/code_editor.h"
#include "internal/code_json_strings.h"
#include "internal/code_multi_cursor.h"

#include <QEvent>
#include <QStringList>
#include <QTextDocument>

namespace ludus::editor
{
using foundation::int32;

namespace
{
/// Suggestions listed at most, as many as a reference to a package file needs.
constexpr int32 MAX_REFERENCE_COMPLETIONS = 256;

/// Whether `candidate` fits `typed`: names starting with it rank first, then names containing
/// it, ignoring case. An empty `typed` fits everything.
[[nodiscard]] int32 GetCandidateRank(const QString& candidate, const QString& typed)
{
    if (typed.isEmpty() == true || candidate.startsWith(typed, Qt::CaseInsensitive) == true)
    {
        return 0;
    }
    return candidate.contains(typed, Qt::CaseInsensitive) == true ? 1 : -1;
}
} // namespace

QImage CodeReferenceProvider::GetReferencePreview(const CodeReference& reference) const
{
    static_cast<void>(reference);
    return {};
}

CodeReferenceAssistance::CodeReferenceAssistance(CodeEditor& inoutEditor,
                                                 CodeDocumentController& inoutDocument,
                                                 CodeReferenceProvider& inoutProvider,
                                                 QObject* parentOrNull)
    : QObject(parentOrNull), mEditor(&inoutEditor), mDocument(inoutDocument), mProvider(inoutProvider)
{
    mRefresh.setSingleShot(true);
    mRefresh.setInterval(CODE_REFERENCE_REFRESH_MILLISECONDS);
    connect(&mRefresh, &QTimer::timeout, this, &CodeReferenceAssistance::Refresh);
    connect(&inoutDocument, &CodeDocumentController::TextAccepted, this, [this]() { mRefresh.start(); });
    connect(&inoutDocument, &CodeDocumentController::BindingChanged, this, &CodeReferenceAssistance::Refresh);
    connect(&inoutEditor, &CodeEditor::ReferenceCompletionRequested, this, &CodeReferenceAssistance::RequestCompletion);
    connect(&inoutEditor, &CodeEditor::ReferenceCompletionChosen, this, &CodeReferenceAssistance::accept);
    connect(&inoutEditor, &CodeEditor::ReferenceHoverRequested, this, &CodeReferenceAssistance::RequestHover);
    connect(&inoutEditor, &CodeEditor::ReferenceActivated, this, [this](int32 position) {
        static_cast<void>(Activate(position));
    });
    connect(&inoutEditor, &CodeEditor::ReferencePositionQueried, this, [this](int32 position, bool& outIsReference) {
        refreshIfStale();
        if (findReferenceOrNull(position) != nullptr)
        {
            outIsReference = true;
        }
    });
    inoutEditor.installEventFilter(this);
    inoutEditor.SetReferenceAssistance(true);
    Refresh();
}

bool CodeReferenceAssistance::eventFilter(QObject* watched, QEvent* event)
{
    if (event->type() == QEvent::FocusIn && watched == mEditor.data())
    {
        Refresh();
    }
    return QObject::eventFilter(watched, event);
}

CodeReferenceAssistance::~CodeReferenceAssistance()
{
    if (mEditor.isNull() == false)
    {
        mEditor->SetReferenceAssistance(false);
        mEditor->SetAnalysisDiagnostics({}, QString::fromLatin1(CODE_REFERENCE_ANALYSIS_SOURCE));
    }
}

void CodeReferenceAssistance::Refresh()
{
    mRefresh.stop();
    if (mEditor.isNull() == true)
    {
        return;
    }
    mReferences = mProvider.FindReferences(mEditor->toPlainText());
    mRevision = mEditor->document()->revision();
    QList<CodeAnalysisDiagnostic> diagnostics;
    QList<CodeReferenceRange> ranges;
    for (const CodeReference& reference : mReferences)
    {
        ranges.append({reference.Start, reference.End});
        if (reference.Problem.isEmpty() == false)
        {
            // Underline the quotes too, so an empty value still shows its marker.
            diagnostics.append(
            {
                .Start = reference.Start - 1,
                .End = reference.IsTerminated == true ? reference.End + 1 : reference.End,
                .Severity = CodeDiagnosticSeverity::Error,
                .Message = reference.Problem,
            });
        }
    }
    mEditor->SetReferenceRanges(ranges);
    mEditor->SetAnalysisDiagnostics(diagnostics, QString::fromLatin1(CODE_REFERENCE_ANALYSIS_SOURCE));
}

void CodeReferenceAssistance::refreshIfStale()
{
    if (mEditor.isNull() == false && mRevision != mEditor->document()->revision())
    {
        Refresh();
    }
}

const CodeReference* CodeReferenceAssistance::findReferenceOrNull(int32 position) const
{
    for (const CodeReference& reference : mReferences)
    {
        if (reference.Start <= position && position <= reference.End)
        {
            return &reference;
        }
    }
    return nullptr;
}

void CodeReferenceAssistance::RequestCompletion()
{
    if (mEditor.isNull() == true)
    {
        return;
    }
    refreshIfStale();
    const int32 caret = mEditor->textCursor().position();
    const CodeReference* referenceOrNull = findReferenceOrNull(caret);
    if (referenceOrNull == nullptr)
    {
        mEditor->HideAssistance();
        Q_EMIT StatusChanged(QStringLiteral("Complete Symbol here lists references. Place the caret inside a quoted "
                                            "reference value, such as a Subgraph asset or a shader program."));
        return;
    }
    const QString typed = mEditor->toPlainText().mid(referenceOrNull->Start, caret - referenceOrNull->Start);
    QList<CodeReferenceCandidate> starting;
    QList<CodeReferenceCandidate> containing;
    for (const CodeReferenceCandidate& candidate : mProvider.ListCandidates(*referenceOrNull))
    {
        const int32 rank = GetCandidateRank(candidate.Value, typed);
        if (rank == 0)
        {
            starting.append(candidate);
        }
        else if (rank == 1)
        {
            containing.append(candidate);
        }
    }
    mCompletions = starting + containing;
    if (mCompletions.size() > MAX_REFERENCE_COMPLETIONS)
    {
        mCompletions.resize(MAX_REFERENCE_COMPLETIONS);
    }
    if (mCompletions.isEmpty() == true)
    {
        mEditor->HideAssistance();
        Q_EMIT StatusChanged(typed.isEmpty() == true
                                 ? QStringLiteral("This package has no %1 to choose. Add one, then complete again.")
                                       .arg(referenceOrNull->Kind)
                                 : QStringLiteral("No %1 matches \"%2\". Delete part of the value to see more choices.")
                                       .arg(referenceOrNull->Kind, typed));
        return;
    }
    mCompletionReference = *referenceOrNull;
    mCompletionRevision = mRevision;
    QStringList labels;
    QStringList details;
    for (const CodeReferenceCandidate& candidate : mCompletions)
    {
        labels.append(candidate.Value);
        details.append(candidate.Detail);
    }
    Q_EMIT StatusChanged({});
    mEditor->ShowReferenceCompletions(labels, details);
}

void CodeReferenceAssistance::accept(int32 row)
{
    if (mEditor.isNull() == true)
    {
        return;
    }
    const bool isCurrent = mCompletionRevision == mEditor->document()->revision() && row >= 0 &&
                           row < mCompletions.size() && mDocument.IsBound() == true;
    mEditor->HideAssistance();
    if (isCurrent == false)
    {
        mCompletions.clear();
        Q_EMIT StatusChanged(QStringLiteral("The source changed. Complete the reference again; no edit was applied."));
        return;
    }
    const CodeReference reference = mCompletionReference;
    CodeRegionEdit edit;
    edit.Start = reference.Start;
    edit.End = reference.End;
    edit.Inserted = EscapeCodeJsonString(mCompletions.at(row).Value);
    if (reference.IsTerminated == false)
    {
        const QString text = mEditor->toPlainText();
        const QChar quote =
            reference.Start > 0 && reference.Start - 1 < text.size() ? text.at(reference.Start - 1) : QLatin1Char('"');
        edit.Inserted += (quote == QLatin1Char('\'') ? QLatin1Char('\'') : QLatin1Char('"'));
    }
    edit.IsPrimary = true;
    mCompletions.clear();
    QList<CodeSecondaryCursor> secondary;
    const CodeEditStatus status = mDocument.ApplyMultiCursorEdit({edit}, secondary);
    switch (status)
    {
        case CodeEditStatus::Ok:
            Q_EMIT StatusChanged({});
            Refresh();
            break;
        case CodeEditStatus::Conflict:
            Q_EMIT StatusChanged(QStringLiteral("The source changed or has a disk conflict. Resolve or reload the "
                                                "source, then complete the reference again."));
            break;
        case CodeEditStatus::Capacity:
            Q_EMIT StatusChanged(QStringLiteral("The reference exceeds a source or package size limit. Reduce its "
                                                "size and try again; no edit was applied."));
            break;
        case CodeEditStatus::InvalidText:
        case CodeEditStatus::Unavailable:
            Q_EMIT StatusChanged(QStringLiteral("This source is unavailable or read-only. Open an editable source "
                                                "and complete the reference again."));
            break;
    }
}

void CodeReferenceAssistance::RequestHover(int32 position)
{
    if (mEditor.isNull() == true)
    {
        return;
    }
    refreshIfStale();
    const CodeReference* referenceOrNull = findReferenceOrNull(position);
    if (referenceOrNull == nullptr)
    {
        return;
    }
    // An unknown reference shows its underline's message and repair only.
    mHoverPosition = position;
    mEditor->ShowHover(position,
                       mProvider.DescribeReference(*referenceOrNull),
                       referenceOrNull->Problem.isEmpty() == true ? mProvider.GetReferencePreview(*referenceOrNull)
                                                                  : QImage());
}

void CodeReferenceAssistance::RefreshHover()
{
    if (mEditor.isNull() == false && mHoverPosition >= 0 && mEditor->GetHoverText().isEmpty() == false)
    {
        RequestHover(mHoverPosition);
    }
}

bool CodeReferenceAssistance::Activate(int32 position)
{
    if (mEditor.isNull() == true)
    {
        return false;
    }
    refreshIfStale();
    const CodeReference* referenceOrNull = findReferenceOrNull(position);
    if (referenceOrNull == nullptr)
    {
        Q_EMIT StatusChanged(QStringLiteral("There is no reference here. Ctrl+click a quoted reference value to "
                                            "open what it names."));
        return false;
    }
    if (referenceOrNull->Problem.isEmpty() == false)
    {
        Q_EMIT StatusChanged(referenceOrNull->Problem);
        return false;
    }
    QString message;
    const CodeReference reference = *referenceOrNull;
    if (mProvider.OpenReference(reference, message) == false)
    {
        Q_EMIT StatusChanged(message);
        return false;
    }
    Q_EMIT StatusChanged({});
    return true;
}
} // namespace ludus::editor
