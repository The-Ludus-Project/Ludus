#pragma once

#include <ludus/foundation/base/types.h>

#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace ludus::editor
{
class CodeDocumentController;
class CodeEditor;

/// A string value that names another item, such as a package file or a program ID, found by a
/// CodeReferenceProvider in a language with no language server (code editor M7, CE14).
struct CodeReference final
{
    /// UTF-16 offset of the value's first character, after the opening quote.
    foundation::int32 Start = 0;
    /// UTF-16 offset after the value's last character: the closing quote, or the line end.
    foundation::int32 End = 0;
    /// The decoded value.
    QString Value;
    /// What the value names, in the provider's words ("render graph", "program").
    QString Kind;
    /// Provider data that narrows the candidates, such as the graph a configuration belongs to.
    QString Scope;
    /// Empty when the value names an existing item; otherwise why it does not and how to repair it.
    QString Problem;
    /// False while the closing quote is missing; accepting a suggestion then adds it.
    bool IsTerminated = true;
};

/// One value a reference may take, with the line that describes it.
struct CodeReferenceCandidate final
{
    QString Value;
    QString Detail;
};

/// What reference assistance needs from the owner of a document's references. GUI thread only.
class CodeReferenceProvider
{
public:
    virtual ~CodeReferenceProvider() = default;
    /// Every reference in `text`, in document order, each checked against its targets now.
    [[nodiscard]] virtual QList<CodeReference> FindReferences(const QString& text) const = 0;
    /// The values `reference` may take, in the order they are suggested.
    [[nodiscard]] virtual QList<CodeReferenceCandidate> ListCandidates(const CodeReference& reference) const = 0;
    /// Hover text for the item `reference` names; empty when it names none.
    [[nodiscard]] virtual QString DescribeReference(const CodeReference& reference) const = 0;
    /// An image drawn above the hover text, such as a material thumbnail; null when there is
    /// none or it is still being made. A provider that makes it later calls
    /// CodeReferenceAssistance::RefreshHover once it is ready. The default has none.
    [[nodiscard]] virtual QImage GetReferencePreview(const CodeReference& reference) const;
    /// Open the item `reference` names in its editor.
    /// @return False, with the reason and its repair in outMessage, when it cannot be opened.
    [[nodiscard]] virtual bool OpenReference(const CodeReference& reference, QString& outMessage) = 0;

protected:
    CodeReferenceProvider() = default;
    CodeReferenceProvider(const CodeReferenceProvider&) = default;
    CodeReferenceProvider& operator=(const CodeReferenceProvider&) = default;
};

/// The analysis source name reference problems are reported under.
inline constexpr char CODE_REFERENCE_ANALYSIS_SOURCE[] = "references";
/// Quiet time after an edit before references are checked again.
inline constexpr foundation::int32 CODE_REFERENCE_REFRESH_MILLISECONDS = 100;

/// Reference assistance for one editor (code editor M7, CE14): completion inside a reference
/// value (Ctrl+Space), an analysis underline under a reference to a missing item with the
/// provider's repair, hover text, and Ctrl+click to open the item. A suggestion replaces the
/// value as one undoable edit through the document controller, and only while the text is the
/// text it was listed for. References are checked again 100 ms after an edit, when the editor
/// gains focus, and on Refresh.
/// Turns on CodeEditor::SetReferenceAssistance, which a language with a server ignores. The
/// editor, controller and provider must outlive this object's use of them; GUI thread only.
class CodeReferenceAssistance final : public QObject
{
    Q_OBJECT
public:
    CodeReferenceAssistance(CodeEditor& inoutEditor,
                            CodeDocumentController& inoutDocument,
                            CodeReferenceProvider& inoutProvider,
                            QObject* parentOrNull = nullptr);
    ~CodeReferenceAssistance() override;
    CodeReferenceAssistance(const CodeReferenceAssistance&) = delete;
    CodeReferenceAssistance& operator=(const CodeReferenceAssistance&) = delete;

    /// Find and check the references again now, as after an edit to another file they name.
    void Refresh();
    /// The references found by the last refresh.
    [[nodiscard]] const QList<CodeReference>& GetReferences() const noexcept
    {
        return mReferences;
    }
    /// List the values for the reference at the caret, filtered by the text before the caret.
    void RequestCompletion();
    /// Show the hover for the reference at `position`; nothing when there is none.
    void RequestHover(foundation::int32 position);
    /// Show the hover of the last RequestHover again while it is still shown, as when its
    /// preview image became ready.
    void RefreshHover();
    /// Open the item the reference at `position` names.
    /// @return False, with the reason in StatusChanged, when there is none or it cannot open.
    bool Activate(foundation::int32 position);

Q_SIGNALS:
    /// A refusal or its repair for the status line where the author acted; empty clears it.
    void StatusChanged(const QString& message);

protected:
    /// Focusing the editor checks the references again, after edits to the files they name.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void accept(foundation::int32 row);
    void refreshIfStale();
    /// The reference whose quoted value contains `position`, or null.
    [[nodiscard]] const CodeReference* findReferenceOrNull(foundation::int32 position) const;
    QPointer<CodeEditor> mEditor;
    CodeDocumentController& mDocument;
    CodeReferenceProvider& mProvider;
    QTimer mRefresh;
    QList<CodeReference> mReferences;
    foundation::int32 mRevision = -1;
    /// The listed reference and suggestions, valid while the text is at mCompletionRevision.
    CodeReference mCompletionReference;
    QList<CodeReferenceCandidate> mCompletions;
    foundation::int32 mCompletionRevision = -1;
    /// Position of the last hover shown, or -1.
    foundation::int32 mHoverPosition = -1;
};
} // namespace ludus::editor
