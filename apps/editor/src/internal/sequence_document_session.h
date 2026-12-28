#pragma once

#include <ludus/content/sequence_content/sequence_edit.h>

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QUndoStack>

#include <functional>

namespace ludus::editor
{
/// Encode a sequence as its canonical source text.
/// @param outError Names the rejected member; replaced only on failure.
[[nodiscard]] bool TrySerializeSequence(const content::sequence_content::SequenceDocument& document,
                                        QByteArray& outSource,
                                        QString& outError);
/// Plain description of a rejected member when no better context exists.
[[nodiscard]] QString GetSequenceFieldError(const content::sequence_content::SequenceContentError& error);

/// The accepted sequence being edited, its canonical source and its undo history.
///
/// Every edit is one canonical snapshot in the history, so a rejected edit leaves the document, its bytes and
/// the history unchanged. The World is never touched here.
class SequenceDocumentSession final : public QObject
{
    Q_OBJECT
public:
    /// Applies one or more shared editing commands to a private copy.
    using Edit = std::function<content::sequence_content::SequenceContentStatus(
        content::sequence_content::SequenceDocument& inoutDocument,
        content::sequence_content::SequenceContentError& outError)>;

    explicit SequenceDocumentSession(QObject* parentOrNull);

    [[nodiscard]] bool HasSequence() const noexcept;
    [[nodiscard]] const content::sequence_content::SequenceDocument& GetDocument() const noexcept;
    [[nodiscard]] const QByteArray& GetSource() const noexcept;
    [[nodiscard]] QUndoStack& GetHistory() noexcept;

    /// Forget the sequence and its history.
    void Clear();
    /// Replace the sequence and start a clean history.
    /// @return False when the source is invalid, which changes nothing.
    [[nodiscard]] bool Load(const QByteArray& source, QString& outError);
    /// Start a history whose clean state is `current` with one undo step back to `previous`, for a repair that
    /// is already saved.
    [[nodiscard]] bool
    LoadRepaired(const QByteArray& previous, const QByteArray& current, const QString& name, QString& outError);
    /// Apply an edit as one undo step. An edit that changes nothing succeeds without a step.
    /// @param outError Replaced on every call; names the rejected track, key or member.
    [[nodiscard]] bool
    TryEdit(const QString& name, const Edit& edit, content::sequence_content::SequenceContentError& outError);

Q_SIGNALS:
    /// The document changed through Load, an edit, Undo or Redo.
    void Changed();

private:
    void restore(const QByteArray& source);

    QUndoStack mHistory;
    content::sequence_content::SequenceDocument mDocument;
    QByteArray mSource;
    bool mHasSequence = false;
};
} // namespace ludus::editor
