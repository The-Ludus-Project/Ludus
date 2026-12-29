#include "internal/sequence_document_session.h"

#include <QUndoCommand>

#include <string_view>

namespace ludus::editor
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace
{
constexpr int HISTORY_LIMIT = 128;

std::string_view GetView(const QByteArray& bytes) noexcept
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

class SequenceSnapshotEdit final : public QUndoCommand
{
public:
    SequenceSnapshotEdit(const QString& name,
                         QByteArray previous,
                         QByteArray next,
                         std::function<void(const QByteArray&)> restore)
        : QUndoCommand(name), mPrevious(Move(previous)), mNext(Move(next)), mRestore(Move(restore))
    {
    }
    void undo() override
    {
        mRestore(mPrevious);
    }
    void redo() override
    {
        mRestore(mNext);
    }

private:
    QByteArray mPrevious;
    QByteArray mNext;
    std::function<void(const QByteArray&)> mRestore;
};
} // namespace

bool TrySerializeSequence(const sequence::SequenceDocument& document, QByteArray& outSource, QString& outError)
{
    content::Bytes bytes;
    sequence::SequenceContentError error;
    if (sequence::TryWriteSequenceSource(document, bytes, error) != sequence::SequenceContentStatus::Success)
    {
        outError = GetSequenceFieldError(error);
        return false;
    }
    const std::string_view source = bytes.String();
    outSource = QByteArray(source.data(), static_cast<qsizetype>(source.size()));
    return true;
}

QString GetSequenceFieldError(const sequence::SequenceContentError& error)
{
    const std::string_view field = error.Field.View();
    if (error.Status == sequence::SequenceContentStatus::OutOfMemory)
    {
        return SequenceDocumentSession::tr("Free memory, then try the edit again.");
    }
    if (error.Sequence.Status == gameplay::sequencer::SequenceStatus::ConflictingWriter)
    {
        return SequenceDocumentSession::tr("Tracks %1 and %2 both write the same channel. Set \"enabled\" to false on "
                                           "one of them.")
            .arg(error.Sequence.TrackId)
            .arg(error.Sequence.OtherTrackId);
    }
    if (field.empty() == true)
    {
        return SequenceDocumentSession::tr("The sequence could not be read or saved.");
    }
    const QString fieldText = QString::fromUtf8(field.data(), static_cast<qsizetype>(field.size()));
    const std::string_view reason = error.Reason.View();
    return reason.empty() == true
               ? SequenceDocumentSession::tr("Check the sequence field %1.").arg(fieldText)
               : SequenceDocumentSession::tr("Check the sequence field %1: %2.")
                     .arg(fieldText, QString::fromUtf8(reason.data(), static_cast<qsizetype>(reason.size())));
}

SequenceDocumentSession::SequenceDocumentSession(QObject* parentOrNull) : QObject(parentOrNull)
{
    mHistory.setUndoLimit(HISTORY_LIMIT);
}

bool SequenceDocumentSession::HasSequence() const noexcept
{
    return mHasSequence;
}

const sequence::SequenceDocument& SequenceDocumentSession::GetDocument() const noexcept
{
    return mDocument;
}

const QByteArray& SequenceDocumentSession::GetSource() const noexcept
{
    return mSource;
}

QUndoStack& SequenceDocumentSession::GetHistory() noexcept
{
    return mHistory;
}

void SequenceDocumentSession::Clear()
{
    mHistory.clear();
    mHasSequence = false;
    mDocument = {};
    mSource.clear();
    Q_EMIT Changed();
}

bool SequenceDocumentSession::Load(const QByteArray& source, QString& outError)
{
    sequence::SequenceDocument document;
    sequence::SequenceContentError error;
    if (sequence::TryReadSequenceSource(GetView(source), document, error) != sequence::SequenceContentStatus::Success)
    {
        outError = GetSequenceFieldError(error);
        return false;
    }
    mHistory.clear();
    restore(source);
    return true;
}

bool SequenceDocumentSession::LoadRepaired(const QByteArray& previous,
                                           const QByteArray& current,
                                           const QString& name,
                                           QString& outError)
{
    if (Load(current, outError) == false)
    {
        return false;
    }
    mHistory.push(
        new SequenceSnapshotEdit(name, previous, current, [this](const QByteArray& source) { restore(source); }));
    mHistory.setClean();
    return true;
}

bool SequenceDocumentSession::TryEdit(const QString& name, const Edit& edit, sequence::SequenceContentError& outError)
{
    sequence::SequenceDocument candidate;
    if (sequence::TryReadSequenceSource(GetView(mSource), candidate, outError) !=
            sequence::SequenceContentStatus::Success ||
        edit(candidate, outError) != sequence::SequenceContentStatus::Success)
    {
        return false;
    }
    content::Bytes bytes;
    if (sequence::TryWriteSequenceSource(candidate, bytes, outError) != sequence::SequenceContentStatus::Success)
    {
        return false;
    }
    const std::string_view text = bytes.String();
    const QByteArray source(text.data(), static_cast<qsizetype>(text.size()));
    if (source != mSource)
    {
        mHistory.push(
            new SequenceSnapshotEdit(name, mSource, source, [this](const QByteArray& value) { restore(value); }));
    }
    return true;
}

void SequenceDocumentSession::restore(const QByteArray& source)
{
    sequence::SequenceDocument document;
    sequence::SequenceContentError error;
    // Snapshots are canonical output of accepted documents, so only memory exhaustion can fail here.
    if (sequence::TryReadSequenceSource(GetView(source), document, error) != sequence::SequenceContentStatus::Success)
    {
        return;
    }
    mHasSequence = true;
    mDocument = Move(document);
    mSource = source;
    Q_EMIT Changed();
}
} // namespace ludus::editor
