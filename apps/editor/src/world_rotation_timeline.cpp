#include "internal/world_rotation_timeline.h"

#include "internal/project_files.h"

#include "internal/editor_file_write.h"
#include "internal/editor_identity.h"
#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"

#include <ludus/foundation/math/scalar.hpp>
#include <ludus/platform/entropy.h>

#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QVBoxLayout>

#include <functional>
#include <limits>
#include <string_view>

namespace ludus::editor
{
using namespace foundation;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
namespace
{
constexpr uint64 OBJECT_BINDING = 1;
constexpr uint64 ROTATION_TRACK = 1;
constexpr uint32 PREVIEW_FRAMES_PER_SECOND = 60;
constexpr uint64 MAX_RULER_DIVISIONS = 60;
constexpr uint64 DEFAULT_PLAYBACK_END = 2 * sequencer::FLICKS_PER_SECOND + 1;
constexpr uint64 MAX_SLIDER_STEPS = std::numeric_limits<int>::max() - 1;
constexpr qsizetype AXIS_COUNT = 3;
constexpr int HISTORY_LIMIT = 32;
constexpr QLatin1StringView ROTATION{"rotation"};
constexpr QLatin1StringView PARENT{"parent"};
constexpr QLatin1StringView SEQUENCE_SUFFIX{".luseq.json"};

std::string_view GetView(const QByteArray& bytes) noexcept
{
    return {bytes.constData(), static_cast<usize>(bytes.size())};
}

bool TryParseEditorUuid(const QString& text, identity::Uuid& outUuid)
{
    const QByteArray bytes = text.toLatin1();
    return identity::TryParseUuid(bytes.constData(),
                                  static_cast<usize>(bytes.size()),
                                  identity::UuidPolicy::RequireVersion4,
                                  outUuid) == identity::UuidStatus::Success;
}

QString GetSequenceError(const sequence::SequenceContentError& error)
{
    const std::string_view field = error.Field.View();
    if (field.empty() == true)
    {
        return QStringLiteral("The sequence could not be read or saved.");
    }
    const QString fieldText = QString::fromUtf8(field.data(), static_cast<qsizetype>(field.size()));
    const std::string_view reason = error.Reason.View();
    return reason.empty() == true
               ? QStringLiteral("Check the sequence field %1.").arg(fieldText)
               : QStringLiteral("Check the sequence field %1: %2.")
                     .arg(fieldText, QString::fromUtf8(reason.data(), static_cast<qsizetype>(reason.size())));
}

bool TrySerialize(const sequence::SequenceDocument& document, QByteArray& outSource, QString& outError)
{
    content::Bytes bytes;
    sequence::SequenceContentError error;
    if (sequence::TryWriteSequenceSource(document, bytes, error) != sequence::SequenceContentStatus::Success)
    {
        outError = GetSequenceError(error);
        return false;
    }
    const std::string_view source = bytes.String();
    outSource = QByteArray(source.data(), static_cast<qsizetype>(source.size()));
    return true;
}

QString GetBoundEntity(const sequence::SequenceBindingRecord& binding)
{
    if (binding.Kind == sequencer::SequenceBindingKind::LegacyWorldObject)
    {
        const std::string_view key = binding.LegacyKey.View();
        return QString::fromUtf8(key.data(), static_cast<qsizetype>(key.size()));
    }
    StaticArray<char, identity::UUID_TEXT_BUFFER_BYTES> text{};
    if (identity::FormatUuid(binding.Object.Value, text.GetData(), text.GetSize()) != identity::UuidStatus::Success)
    {
        return {};
    }
    return QString::fromLatin1(text.GetData(), static_cast<qsizetype>(identity::UUID_TEXT_LENGTH));
}

QByteArray GetDigestBytes(const sequencer::SequenceWorldDigest& digest)
{
    return QByteArray(reinterpret_cast<const char*>(digest.GetData()), static_cast<qsizetype>(digest.GetSize()));
}

class SequenceEdit final : public QUndoCommand
{
public:
    SequenceEdit(const QString& text,
                 QByteArray previous,
                 QByteArray next,
                 std::function<void(const QByteArray&)> restore)
        : QUndoCommand(text), mPrevious(Move(previous)), mNext(Move(next)), mRestore(Move(restore))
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

WorldRotationTimeline::WorldRotationTimeline(QWidget* parent)
    : QWidget(parent), mNew(new QPushButton(tr("New Sequence"), this)),
      mOpen(new QPushButton(tr("Browse Sequences"), this)), mSave(new QPushButton(tr("Save"), this)),
      mPreview(new QPushButton(tr("Preview"), this)), mKey(new QPushButton(tr("Set Rotation Key"), this)),
      mKeys(new QComboBox(this)), mScrubber(new QSlider(Qt::Horizontal, this)), mTick(new QLineEdit(this)),
      mStatus(new QLabel(this))
{
    setObjectName(QStringLiteral("worldRotationTimeline"));
    mHistory.setUndoLimit(HISTORY_LIMIT);
    mNew->setObjectName(QStringLiteral("worldSequenceNew"));
    mKey->setObjectName(QStringLiteral("worldSequenceKey"));
    mPreview->setObjectName(QStringLiteral("worldSequencePreview"));
    mSave->setObjectName(QStringLiteral("worldSequenceSave"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* actions = new QHBoxLayout;
    QPushButton* undo = new QPushButton(tr("Undo Key"), this);
    QPushButton* redo = new QPushButton(tr("Redo Key"), this);
    undo->setObjectName(QStringLiteral("worldSequenceUndo"));
    redo->setObjectName(QStringLiteral("worldSequenceRedo"));
    actions->addWidget(new QLabel(tr("Sequencer"), this));
    for (QPushButton* button : {mNew, mOpen, mSave, mPreview, mKey, undo, redo})
    {
        actions->addWidget(button);
    }
    actions->addStretch();
    layout->addLayout(actions);

    QHBoxLayout* timeline = new QHBoxLayout;
    QLabel* tick = new QLabel(tr("Tick"), this);
    tick->setBuddy(mTick);
    mTick->setObjectName(QStringLiteral("worldSequenceTick"));
    mScrubber->setObjectName(QStringLiteral("worldSequenceScrubber"));
    mScrubber->setAccessibleName(tr("Sequence playhead"));
    mScrubber->setTracking(true);
    mScrubber->setTickPosition(QSlider::TicksBelow);
    mKeys->setAccessibleName(tr("Rotation keys"));
    mKeys->setObjectName(QStringLiteral("worldSequenceKeys"));
    timeline->addWidget(mScrubber, 1);
    timeline->addWidget(tick);
    timeline->addWidget(mTick);
    timeline->addWidget(mKeys);
    layout->addLayout(timeline);

    mStatus->setObjectName(QStringLiteral("worldSequenceStatus"));
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setWordWrap(true);
    layout->addWidget(mStatus);
    connect(mNew, &QPushButton::clicked, this, &WorldRotationTimeline::CreateSequence);
    connect(mOpen, &QPushButton::clicked, this, &WorldRotationTimeline::BrowseSequencesRequested);
    connect(mSave, &QPushButton::clicked, this, [this]() { static_cast<void>(saveSequence()); });
    connect(mPreview, &QPushButton::clicked, this, [this]() {
        if (mIsPreviewing == true)
        {
            StopPreview();
        }
        else
        {
            startPreview();
        }
    });
    connect(mKey, &QPushButton::clicked, this, &WorldRotationTimeline::keyRotation);
    connect(undo, &QPushButton::clicked, &mHistory, &QUndoStack::undo);
    connect(redo, &QPushButton::clicked, &mHistory, &QUndoStack::redo);
    connect(&mHistory, &QUndoStack::canUndoChanged, undo, &QPushButton::setEnabled);
    connect(&mHistory, &QUndoStack::canRedoChanged, redo, &QPushButton::setEnabled);
    connect(&mHistory, &QUndoStack::cleanChanged, this, [this]() { refreshControls(); });
    connect(&mHistory, &QUndoStack::undoTextChanged, undo, [undo](const QString& text) {
        undo->setText(text.isEmpty() == true ? tr("Undo Key") : tr("Undo %1").arg(text));
    });
    connect(&mHistory, &QUndoStack::redoTextChanged, redo, [redo](const QString& text) {
        redo->setText(text.isEmpty() == true ? tr("Redo Key") : tr("Redo %1").arg(text));
    });
    undo->setEnabled(false);
    redo->setEnabled(false);
    connect(mScrubber, &QSlider::valueChanged, this, [this](int position) {
        const uint64 lastOffset = mSequence.PlaybackEndTick - 1 - mSequence.PlaybackStartTick;
        seek(mSequence.PlaybackStartTick + math::Min(lastOffset, static_cast<uint64>(position) * mSliderStepTicks));
    });
    connect(mTick, &QLineEdit::editingFinished, this, [this]() {
        bool isInteger = false;
        const uint64 tick = mTick->text().toULongLong(&isInteger);
        if (isInteger == false || tick < mSequence.PlaybackStartTick || tick >= mSequence.PlaybackEndTick)
        {
            mTick->setText(QString::number(mPlayheadTick));
            showStatus(tr("Enter a whole tick from %1 to %2.")
                           .arg(mSequence.PlaybackStartTick)
                           .arg(mSequence.PlaybackEndTick - 1));
            return;
        }
        seek(tick);
    });
    connect(mKeys, &QComboBox::activated, this, [this](int index) {
        if (index > 0)
        {
            seek(mKeys->itemData(index).toULongLong());
        }
    });
    showStatus(tr("Create a sequence or open one from Project Explorer."));
    refreshControls();
}

void WorldRotationTimeline::SetWorld(const WorldDocument& world,
                                     const QString& path,
                                     const QString& root,
                                     PreviewViewport& inoutViewport,
                                     RenderPreview& inoutPreview,
                                     const QString& selected,
                                     bool canEdit)
{
    const bool hasChangedWorld = mWorldPath != path || mProjectRoot != root;
    if (hasChangedWorld == true || mViewportOrNull != &inoutViewport)
    {
        StopPreview();
        mBoundPlacement = {};
    }
    if (hasChangedWorld == true)
    {
        mHistory.clear();
        mHasSequence = false;
        mSequence = {};
        mSource.clear();
        mSequencePath.clear();
        mBoundEntity.clear();
        refreshKeys();
        showStatus(tr("Create a sequence or open one from Project Explorer."));
    }
    mWorldOrNull = &world;
    mWorldPath = path;
    mProjectRoot = root;
    mViewportOrNull = &inoutViewport;
    mPreviewOrNull = &inoutPreview;
    if (mSelected != selected)
    {
        mStagedRotation = {};
    }
    mSelected = selected;
    mCanEdit = canEdit;
    if (mIsPreviewing == true)
    {
        refreshBinding();
        samplePreview();
    }
    refreshControls();
}

void WorldRotationTimeline::StopPreview()
{
    mIsPreviewing = false;
    mHasGesture = false;
    mStagedRotation = {};
    if (mViewportOrNull != nullptr)
    {
        mPreviewOrNull->SetSequencePreviewTransforms({});
        mViewportOrNull->GetObjectInteraction().SetSequenceRotation({});
    }
    if (mHasSequence == true)
    {
        showStatus(tr("Preview stopped. Select Preview or scrub to resume."));
    }
    refreshControls();
}

bool WorldRotationTimeline::IsPreviewing() const noexcept
{
    return mIsPreviewing;
}

bool WorldRotationTimeline::ConfirmDiscard()
{
    if (mHistory.isClean() == true)
    {
        return true;
    }
    const QMessageBox::StandardButton choice =
        QMessageBox::warning(this,
                             tr("Unsaved Sequence"),
                             tr("Save changes to the sequence?"),
                             QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                             QMessageBox::Cancel);
    if (choice == QMessageBox::Save)
    {
        return saveSequence();
    }
    return choice == QMessageBox::Discard;
}

bool WorldRotationTimeline::tryReadWorldReference(bool shouldPin, sequencer::SequenceWorldReference& outWorld) const
{
    outWorld = {};
    if (mWorldOrNull == nullptr || mWorldOrNull->Loaded() == false)
    {
        return false;
    }
    if (mWorldOrNull->HasUuidRecords() == true)
    {
        if (TryParseEditorUuid(mWorldOrNull->Draft().value(QStringLiteral("document")).toString(),
                               outWorld.Document.Value) == false)
        {
            return false;
        }
        if (shouldPin == false)
        {
            return true;
        }
    }
    QFile world(mWorldPath);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    if (world.open(QIODevice::ReadOnly) == false || world.size() > WorldDocument::MAX_BYTES ||
        digest.addData(&world) == false)
    {
        return false;
    }
    const QByteArray bytes = digest.result();
    for (qsizetype index = 0; index < bytes.size(); ++index)
    {
        outWorld.ContentDigest[static_cast<usize>(index)] = static_cast<uint8>(bytes.at(index));
    }
    outWorld.HasContentDigest = true;
    return true;
}

bool WorldRotationTimeline::matchesWorld(const sequencer::SequenceWorldReference& expected,
                                         sequencer::SequenceWorldReference& outWorld) const
{
    return tryReadWorldReference(expected.HasContentDigest, outWorld) == true &&
           expected.Document == outWorld.Document &&
           (expected.HasContentDigest == false ||
            (outWorld.HasContentDigest == true && expected.ContentDigest == outWorld.ContentDigest));
}

bool WorldRotationTimeline::canBindSelection() const
{
    return mCanEdit == true && mViewportOrNull != nullptr && mSelected.isEmpty() == false &&
           mViewportOrNull->GetObjectInteraction().GetBasePlacement().value(ROTATION).toArray().size() == AXIS_COUNT;
}

void WorldRotationTimeline::CreateSequence()
{
    if (ConfirmDiscard() == false)
    {
        return;
    }
    sequence::SequenceDocument document;
    if (tryReadWorldReference(false, document.World) == false)
    {
        showStatus(tr("Save the World before creating a sequence."));
        return;
    }
    if (identity::TryGenerateUuidV4(platform::GetSystemEntropySource(), document.Sequence.Value) !=
        identity::UuidStatus::Success)
    {
        showStatus(DescribeEntropyUnavailable());
        return;
    }
    if (mWorldPath.isEmpty() == false)
    {
        const QByteArray relative = QDir(mProjectRoot).relativeFilePath(mWorldPath).toUtf8();
        static_cast<void>(document.WorldPath.Set(GetView(relative)));
    }
    document.TicksPerSecond = sequencer::FLICKS_PER_SECOND;
    document.PlaybackEndTick = DEFAULT_PLAYBACK_END;
    QByteArray source;
    QString error;
    if (TrySerialize(document, source, error) == false)
    {
        showStatus(error);
        return;
    }
    StopPreview();
    mHistory.clear();
    mPlayheadTick = 0;
    mSequencePath.clear();
    restoreSource(source);
    startPreview();
}

bool WorldRotationTimeline::ReadProjectSequence(const QString& root,
                                                const QString& path,
                                                EditorSequenceSource& outSource,
                                                QString& outError)
{
    QFile file(path);
    const qint64 maximumBytes = static_cast<qint64>(sequence::MAX_SOURCE_BYTES);
    if (ProjectFiles::IsProjectFile(root, path) == false || file.open(QIODevice::ReadOnly) == false ||
        file.size() > maximumBytes)
    {
        outError = tr("Choose a readable sequence inside the project.");
        return false;
    }
    EditorSequenceSource candidate;
    candidate.Bytes = file.read(maximumBytes + 1);
    sequence::SequenceContentError error;
    sequence::SequenceDocument& document = candidate.Document;
    if (file.error() != QFileDevice::NoError || file.atEnd() == false)
    {
        outError = tr("The sequence could not be read. Refresh Project Explorer and try opening it again.");
        return false;
    }
    if (sequence::TryReadSequenceSource(GetView(candidate.Bytes), document, error) !=
        sequence::SequenceContentStatus::Success)
    {
        outError = GetSequenceError(error);
        return false;
    }
    if (document.Bindings.GetSize() > 1 || document.Tracks.GetSize() > 1 ||
        (document.Bindings.IsEmpty() == false &&
         (document.Bindings[0].Kind == sequencer::SequenceBindingKind::SequenceCamera ||
          document.Bindings[0].SubobjectKey != 0)) ||
        (document.Tracks.IsEmpty() == false &&
         (document.Tracks[0].Channel != sequencer::SequenceChannel::Rotation || document.Tracks[0].IsEnabled == false)))
    {
        outError = tr("This Editor supports sequences with one enabled object rotation track.");
        return false;
    }
    outSource = foundation::Move(candidate);
    return true;
}

bool WorldRotationTimeline::IsForCurrentWorld(const EditorSequenceSource& source) const
{
    sequencer::SequenceWorldReference world;
    return matchesWorld(source.Document.World, world);
}

bool WorldRotationTimeline::rebindSequence(const QString& path,
                                           const EditorSequenceSource& source,
                                           QByteArray& outSource)
{
    const sequence::SequenceDocument& clip = source.Document;
    const QString worldPath = mWorldPath;
    const QString relativeWorld = QDir(mProjectRoot).relativeFilePath(worldPath);
    if (mWorldOrNull == nullptr || mWorldOrNull->Loaded() == false || mWorldOrNull->HasUuidRecords() == true ||
        clip.World.Document != identity::AssetId{} || clip.World.HasContentDigest == false ||
        clip.Bindings.GetSize() != 1 || clip.Bindings[0].Kind != sequencer::SequenceBindingKind::LegacyWorldObject ||
        clip.Tracks.GetSize() != 1 || path.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == false ||
        (clip.WorldPath.Length != 0 && clip.WorldPath.View() != GetView(relativeWorld.toUtf8())))
    {
        showStatus(tr("Open the World revision this sequence was authored against, then open the sequence."));
        return false;
    }
    if (mWorldOrNull->Dirty() == true)
    {
        showStatus(tr("Save the World before reopening this sequence to rebind it."));
        return false;
    }

    // Resolve the original key against the same saved bytes that will be pinned, never the selection.
    QString error;
    QByteArray bytes;
    WorldDocument saved = *mWorldOrNull;
    if (ProjectFiles::Read(mProjectRoot, mWorldPath, WorldDocument::MAX_BYTES, bytes, error) == false ||
        saved.Load(bytes, error) == false)
    {
        showStatus(tr("Reopen the saved World before rebinding. %1").arg(error));
        return false;
    }
    const QString key = GetBoundEntity(clip.Bindings[0]);
    const QJsonObject entity = saved.Entity(key);
    if (entity.isEmpty() == true || saved.GetObjectPlacement(entity).value(ROTATION).toArray().size() != AXIS_COUNT)
    {
        showStatus(tr("Rotation target %1 is missing or has no editable rotation in %2. "
                      "Restore the original target and save the World before reopening this sequence.")
                       .arg(key, relativeWorld));
        return false;
    }
    if (saved.Draft() != mWorldOrNull->Draft())
    {
        showStatus(tr("The saved World changed. Reopen it before rebinding this sequence."));
        return false;
    }

    const QByteArray digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
    const QString previousDigest = QString::fromLatin1(GetDigestBytes(clip.World.ContentDigest).toHex());
    QMessageBox dialog(QMessageBox::Question, tr("Rebind Sequence"), {}, QMessageBox::Cancel, this);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setText(
        tr("Rebind %1 to the saved World %2?\nTarget: %3")
            .arg(QDir(mProjectRoot).relativeFilePath(path), relativeWorld, saved.GetQualifiedEntityName(key)));
    dialog.setInformativeText(tr("Replace the World SHA-256 digest and save the sequence. "
                                 "The sequence ID, rotation track and all %1 keys stay unchanged.\n\n"
                                 "Previous: %2\nSaved: %3")
                                  .arg(clip.Tracks[0].KeyCount)
                                  .arg(previousDigest, QString::fromLatin1(digest.toHex())));
    QPushButton* rebind = dialog.addButton(tr("Rebind and Save"), QMessageBox::AcceptRole);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.exec();
    if (dialog.clickedButton() != rebind || ConfirmDiscard() == false)
    {
        return false;
    }

    // Either modal can run file notifications or save an edited copy of this very clip.
    EditorSequenceSource current;
    sequencer::SequenceWorldReference world;
    if (mWorldPath != worldPath || mWorldOrNull->Dirty() == true || mWorldOrNull->Draft() != saved.Draft() ||
        ProjectFiles::IsProjectFile(mProjectRoot, worldPath) == false || tryReadWorldReference(true, world) == false ||
        GetDigestBytes(world.ContentDigest) != digest ||
        ReadProjectSequence(mProjectRoot, path, current, error) == false || current.Bytes != source.Bytes)
    {
        showStatus(tr("The World or sequence changed. Reopen both files and review the binding again."));
        return false;
    }
    current.Document.World.ContentDigest = world.ContentDigest;
    if (TrySerialize(current.Document, outSource, error) == false ||
        WriteEditorFileAtomically(path, outSource, error) == false)
    {
        showStatus(error);
        return false;
    }
    return true;
}

bool WorldRotationTimeline::OpenSequence(const QString& path, const EditorSequenceSource& source)
{
    QByteArray rebound;
    const bool shouldRebind = IsForCurrentWorld(source) == false;
    const bool isAccepted = shouldRebind == true ? rebindSequence(path, source, rebound) : ConfirmDiscard();
    if (isAccepted == false)
    {
        return false;
    }
    StopPreview();
    mHistory.clear();
    mSequencePath = path;
    mPlayheadTick = source.Document.PlaybackStartTick;
    if (shouldRebind == true)
    {
        mHistory.push(new SequenceEdit(tr("Rebind"), source.Bytes, rebound, [this](const QByteArray& value) {
            StopPreview();
            restoreSource(value);
            startPreview();
        }));
        mHistory.setClean();
        Q_EMIT SequenceSaved(path);
    }
    else
    {
        restoreSource(source.Bytes);
        startPreview();
    }
    return true;
}

bool WorldRotationTimeline::saveSequence()
{
    if (mSequencePath.isEmpty() == false)
    {
        return SaveSequence(mSequencePath);
    }
    const QString worldPath = mWorldPath;
    const QString root = mProjectRoot;
    bool isAccepted = false;
    QString name =
        QInputDialog::getText(this, tr("Save Sequence"), tr("Sequence name"), QLineEdit::Normal, {}, &isAccepted)
            .trimmed();
    if (isAccepted == false || worldPath != mWorldPath || root != mProjectRoot)
    {
        return false;
    }
    if (name.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == true)
    {
        name.chop(SEQUENCE_SUFFIX.size());
    }
    if (name.isEmpty() == true || name.startsWith(QLatin1Char('.')) == true ||
        name.contains(QLatin1Char('/')) == true || name.contains(QLatin1Char('\\')) == true ||
        name.contains(QLatin1Char(':')) == true || name.contains(QChar::Null) == true)
    {
        showStatus(tr("Enter a sequence name without a folder path."));
        return false;
    }
    return SaveSequence(QFileInfo(worldPath).dir().filePath(name + SEQUENCE_SUFFIX));
}

bool WorldRotationTimeline::SaveSequence(const QString& path)
{
    QString error;
    if (mHasSequence == false || path.endsWith(SEQUENCE_SUFFIX, Qt::CaseInsensitive) == false)
    {
        showStatus(tr("Create a sequence and give it a name before saving."));
        return false;
    }
    if (path == mSequencePath && QFileInfo::exists(path) == true)
    {
        if (ProjectFiles::IsProjectFile(mProjectRoot, path) == false)
        {
            showStatus(tr("Restore the sequence inside the project before saving."));
            return false;
        }
        if (WriteEditorFileAtomically(path, mSource, error) == false)
        {
            showStatus(error);
            return false;
        }
    }
    else if (ProjectFiles::Create(mProjectRoot, QDir(mProjectRoot).relativeFilePath(path), mSource, error) == false)
    {
        showStatus(QFileInfo::exists(path) == true
                       ? tr("A sequence with this name already exists. Choose another name.")
                       : error);
        return false;
    }
    mSequencePath = path;
    mHistory.setClean();
    showStatus(tr("Saved %1.").arg(QFileInfo(path).fileName().chopped(SEQUENCE_SUFFIX.size())));
    Q_EMIT SequenceSaved(path);
    return true;
}

void WorldRotationTimeline::startPreview()
{
    if (mIsPreviewing == true || mHasSequence == false)
    {
        return;
    }
    if (matchesWorld(mSequence.World, mPreviewWorld) == false)
    {
        showStatus(mSequence.Bindings.IsEmpty() == false &&
                           mSequence.Bindings[0].Kind == sequencer::SequenceBindingKind::LegacyWorldObject
                       ? tr("Reopen the saved clip from Browse Sequences to rebind it to the saved World.")
                       : tr("Open the World revision this sequence was authored against, then select Preview."));
        return;
    }
    mIsPreviewing = true;
    refreshBinding();
    preparePreview();
    samplePreview();
    refreshControls();
}

void WorldRotationTimeline::showStatus(const QString& message)
{
    mStatus->setText(message);
}

void WorldRotationTimeline::refreshControls()
{
    const bool hasWorld = mWorldOrNull != nullptr && mWorldOrNull->Loaded() == true;
    mNew->setEnabled(hasWorld);
    mOpen->setEnabled(hasWorld);
    mSave->setEnabled(mHasSequence);
    mPreview->setEnabled(hasWorld == true && mHasSequence == true);
    mPreview->setText(mIsPreviewing == true ? tr("Stop Preview") : tr("Preview"));
    mKey->setEnabled(mIsPreviewing == true && canBindSelection() == true &&
                     (mBoundEntity.isEmpty() == true || mBoundEntity == mSelected));
    mTick->setEnabled(hasWorld == true && mHasSequence == true);
    mScrubber->setEnabled(mTick->isEnabled());
    mKeys->setEnabled(mKeys->count() > 1);
}

void WorldRotationTimeline::refreshKeys()
{
    const QSignalBlocker blocker(mKeys);
    mKeys->clear();
    mKeys->addItem(tr("Go to key…"));
    if (mSequence.Tracks.IsEmpty() == false)
    {
        const sequence::SequenceTrackRecord& track = mSequence.Tracks[0];
        for (usize index = 0; index < track.KeyCount; ++index)
        {
            const uint64 tick = mSequence.RotationKeys[track.KeyOffset + index].Tick;
            if (tick >= mSequence.PlaybackStartTick && tick < mSequence.PlaybackEndTick)
            {
                mKeys->addItem(tr("Tick %1").arg(tick), QVariant::fromValue<qulonglong>(tick));
            }
        }
    }
}

void WorldRotationTimeline::restoreSource(const QByteArray& source)
{
    sequence::SequenceDocument document;
    sequence::SequenceContentError error;
    if (sequence::TryReadSequenceSource(GetView(source), document, error) != sequence::SequenceContentStatus::Success)
    {
        showStatus(GetSequenceError(error));
        return;
    }
    mHasSequence = true;
    mStagedRotation = {};
    mSource = source;
    mSequence = Move(document);
    const QString binding = mSequence.Bindings.IsEmpty() == false ? GetBoundEntity(mSequence.Bindings[0]) : QString{};
    if (mBoundEntity != binding)
    {
        mBoundEntity = binding;
        mBoundPlacement = {};
    }
    refreshBinding();
    const uint64 span = mSequence.PlaybackEndTick - 1 - mSequence.PlaybackStartTick;
    const uint64 frameStep = math::Max(uint64{1}, uint64{mSequence.TicksPerSecond} / PREVIEW_FRAMES_PER_SECOND);
    mSliderStepTicks = math::Max(frameStep, (span + MAX_SLIDER_STEPS - 1) / MAX_SLIDER_STEPS);
    mPlayheadTick = math::Clamp(mPlayheadTick, mSequence.PlaybackStartTick, mSequence.PlaybackEndTick - 1);
    const uint64 steps = (span + mSliderStepTicks - 1) / mSliderStepTicks;
    {
        const QSignalBlocker blocker(mScrubber);
        mScrubber->setRange(0, static_cast<int>(steps));
        const uint64 minimumInterval = (steps + MAX_RULER_DIVISIONS - 1) / MAX_RULER_DIVISIONS;
        const uint64 secondInterval = math::Min(MAX_SLIDER_STEPS, mSequence.TicksPerSecond / mSliderStepTicks);
        mScrubber->setTickInterval(static_cast<int>(math::Max(uint64{1}, math::Max(minimumInterval, secondInterval))));
        mScrubber->setValue(static_cast<int>((mPlayheadTick - mSequence.PlaybackStartTick) / mSliderStepTicks));
    }
    mTick->setText(QString::number(mPlayheadTick));
    refreshKeys();
    preparePreview();
    if (mIsPreviewing == true)
    {
        samplePreview();
    }
    refreshControls();
}

void WorldRotationTimeline::preparePreview()
{
    mPlan = {};
    if (mIsPreviewing == false || mWorldOrNull == nullptr || mSequence.Tracks.IsEmpty() == true ||
        mWorldOrNull->Entity(mBoundEntity).isEmpty() == true)
    {
        return;
    }
    sequence::SequenceDefinitionView definition;
    if (sequence::TryMakeSequenceDefinition(mSequence, definition) != sequence::SequenceContentStatus::Success)
    {
        return;
    }
    sequencer::SequenceSceneTarget target;
    const QByteArray legacyKey = mBoundEntity.toUtf8();
    if (mWorldOrNull->HasUuidRecords() == true)
    {
        if (TryParseEditorUuid(mBoundEntity, target.Object.Value) == false)
        {
            return;
        }
    }
    else
    {
        target.LegacyKey = GetView(legacyKey);
    }
    target.CanWriteLocalTransform = true;
    const sequencer::SequenceSceneCatalog catalog
    {
        .WorldDocument = mPreviewWorld.Document,
        .ContentDigest = mPreviewWorld.ContentDigest,
        .HasContentDigest = mPreviewWorld.HasContentDigest,
        .Targets = {&target, 1},
    };
    sequencer::SequenceDiagnostic diagnostic;
    static_cast<void>(sequencer::TryPrepareSequencePlan(definition.GetDefinition(), catalog, {}, mPlan, diagnostic));
}

void WorldRotationTimeline::seek(uint64 tick)
{
    mStagedRotation = {};
    mPlayheadTick = tick;
    mTick->setText(QString::number(tick));
    {
        const QSignalBlocker blocker(mScrubber);
        const uint64 offset = tick - mSequence.PlaybackStartTick;
        const uint64 step = (offset + mSliderStepTicks / 2) / mSliderStepTicks;
        mScrubber->setValue(tick == mSequence.PlaybackEndTick - 1 ? mScrubber->maximum() : static_cast<int>(step));
    }
    if (mIsPreviewing == true)
    {
        samplePreview();
    }
    else
    {
        startPreview();
    }
}

void WorldRotationTimeline::refreshBinding()
{
    mAffectedEntities.clear();
    const QString target = mBoundEntity.isEmpty() == true ? mSelected : mBoundEntity;
    if (mWorldOrNull == nullptr || mViewportOrNull == nullptr || target.isEmpty() == true)
    {
        return;
    }
    if (target == mSelected)
    {
        mBoundPlacement = mViewportOrNull->GetObjectInteraction().GetBasePlacement();
    }
    else
    {
        const QJsonObject placement = mWorldOrNull->GetObjectPlacement(mWorldOrNull->Entity(target));
        if (placement.isEmpty() == false)
        {
            mBoundPlacement = placement;
        }
    }
    QMultiHash<QString, QString> children;
    for (const QJsonValue& value : mWorldOrNull->Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString parent = mWorldOrNull->GetHierarchyParent(entity);
        if (parent.isEmpty() == false)
        {
            children.insert(parent, mWorldOrNull->GetEntityKey(entity));
        }
    }
    QStringList pending{target};
    while (pending.isEmpty() == false)
    {
        const QString entity = pending.takeLast();
        if (mAffectedEntities.contains(entity) == false)
        {
            mAffectedEntities.insert(entity);
            pending.append(children.values(entity));
        }
    }
}

void WorldRotationTimeline::samplePreview()
{
    if (mViewportOrNull == nullptr)
    {
        return;
    }
    if (mStagedRotation.isEmpty() == false)
    {
        applyRotation(WorldDocument::MakeScenePlacementRotation(mStagedRotation));
        mViewportOrNull->GetObjectInteraction().SetSequenceRotation(mStagedRotation);
        showStatus(tr("Set Rotation Key to keep this pose at tick %1.").arg(mPlayheadTick));
        return;
    }
    const uint64 tick = mPlayheadTick;
    sequencer::SequenceObjectSample sample;
    const bool hasSample =
        mSequence.Bindings.IsEmpty() == false &&
        sequencer::TryEvaluateSequenceObject(mPlan.GetSequence(), mSequence.Bindings[0].BindingId, {tick}, sample) ==
            sequencer::SequenceStatus::Success;
    if (hasSample == false || mBoundPlacement.isEmpty() == true)
    {
        mPreviewOrNull->SetSequencePreviewTransforms({});
        mViewportOrNull->GetObjectInteraction().SetSequenceRotation({});
        showStatus(mBoundEntity.isEmpty() == true
                       ? tr("Select a hinge and set a rotation key, or drag its Rotate gizmo.")
                       : tr("Select the sequence's bound entity in the World to restore its viewport preview."));
        return;
    }
    applyRotation(sample.TransformLocal.Rotation);
    if (mSelected == mBoundEntity)
    {
        mViewportOrNull->GetObjectInteraction().SetSequenceRotation(
            WorldDocument::MakeGizmoDegrees(sample.TransformLocal.Rotation));
    }
}

void WorldRotationTimeline::applyRotation(math::Quaternion rotationMesh)
{
    RenderPreview& preview = (*mPreviewOrNull);
    const RenderScene& scene = preview.Scene();
    math::Affine3 parentToWorld;
    const QString parent = mBoundPlacement.value(PARENT).toString();
    if (parent.isEmpty() == false && mWorldOrNull->IsTransformHinge(mWorldOrNull->Entity(parent)) == true)
    {
        parentToWorld = math::ToAffine3(mWorldOrNull->GetHingeToWorld(parent));
    }
    for (const PreviewObject& object : scene.Objects)
    {
        if (object.Id == parent)
        {
            parentToWorld = object.Transform;
            break;
        }
    }
    const math::Affine3 restToWorld =
        math::Compose(parentToWorld, WorldDocument::MakeSceneMeshToParent(mBoundPlacement));
    math::Affine3 worldToRest;
    if (math::TryInverse(restToWorld, worldToRest) != math::MathStatus::Success)
    {
        preview.SetSequencePreviewTransforms({});
        showStatus(tr("Give the hinge a nonzero scale before previewing its rotation."));
        return;
    }
    const math::Affine3 posedToWorld =
        math::Compose(parentToWorld, WorldDocument::MakeSceneMeshToParent(mBoundPlacement, rotationMesh));
    const math::Affine3 restWorldToPosedWorld = math::Compose(posedToWorld, worldToRest);
    QHash<QString, math::Affine3> transforms;
    for (const PreviewObject& object : scene.Objects)
    {
        if (mAffectedEntities.contains(object.Id) == true)
        {
            transforms.insert(object.Id, math::Compose(restWorldToPosedWorld, object.Transform));
        }
    }
    preview.SetSequencePreviewTransforms(transforms);
    const QString entityName =
        mWorldOrNull->GetQualifiedEntityName(mBoundEntity.isEmpty() == true ? mSelected : mBoundEntity);
    showStatus(transforms.isEmpty() == true
                   ? tr("The hinge has no visible geometry. Parent the door leaf to it and wait for the World to load.")
                   : tr("%1 · Requested tick %2 · %3 s")
                         .arg(entityName)
                         .arg(mPlayheadTick)
                         .arg(static_cast<float64>(mPlayheadTick) / mSequence.TicksPerSecond, 0, 'f', 2));
}

void WorldRotationTimeline::UpdateGesture(const QString& entity, const QJsonArray& degrees)
{
    if (mIsPreviewing == false || entity != mSelected || (mBoundEntity.isEmpty() == false && entity != mBoundEntity) ||
        mBoundPlacement.isEmpty() == true)
    {
        return;
    }
    if (degrees.size() == AXIS_COUNT)
    {
        mHasGesture = true;
        applyRotation(WorldDocument::MakeScenePlacementRotation(degrees));
    }
    else if (mHasGesture == true)
    {
        mHasGesture = false;
        samplePreview();
    }
}

bool WorldRotationTimeline::canEditRotation(const QString& entity) const
{
    return mIsPreviewing == true && canBindSelection() == true && entity == mSelected &&
           (mBoundEntity.isEmpty() == true || mBoundEntity == entity);
}

void WorldRotationTimeline::StageRotation(const QString& entity, const QJsonObject& placement)
{
    if (canEditRotation(entity) == false)
    {
        showStatus(tr("Select the sequence's hinge before posing a rotation key."));
        return;
    }
    const QJsonArray degrees = placement.value(ROTATION).toArray();
    if (degrees.size() != AXIS_COUNT)
    {
        return;
    }
    mStagedRotation = degrees;
    mHasGesture = false;
    samplePreview();
}

void WorldRotationTimeline::keyRotation()
{
    if (canEditRotation(mSelected) == false)
    {
        showStatus(tr("Select the sequence's hinge before setting a rotation key."));
        return;
    }
    const QJsonArray degrees = mViewportOrNull->GetObjectInteraction().GetCurrentPlacement().value(ROTATION).toArray();
    if (degrees.size() != AXIS_COUNT)
    {
        return;
    }
    const QString entity = mSelected;
    sequence::SequenceDocument candidate;
    sequence::SequenceContentError error;
    if (sequence::TryReadSequenceSource(GetView(mSource), candidate, error) != sequence::SequenceContentStatus::Success)
    {
        showStatus(GetSequenceError(error));
        return;
    }
    if (candidate.Bindings.IsEmpty() == true)
    {
        sequence::SequenceBindingRecord binding;
        binding.BindingId = OBJECT_BINDING;
        if (mWorldOrNull->HasUuidRecords() == true)
        {
            binding.Kind = sequencer::SequenceBindingKind::WorldObject;
            if (TryParseEditorUuid(entity, binding.Object.Value) == false)
            {
                showStatus(tr("Choose an entity with a valid World identity."));
                return;
            }
        }
        else
        {
            const QByteArray key = entity.toUtf8();
            binding.Kind = sequencer::SequenceBindingKind::LegacyWorldObject;
            if (binding.LegacyKey.Set(GetView(key)) == false)
            {
                showStatus(tr("Choose an entity with a valid World identity."));
                return;
            }
        }
        if (candidate.Bindings.TryAdd(binding) == false)
        {
            showStatus(tr("Free memory before adding the rotation binding."));
            return;
        }
    }
    sequencer::SequenceRotationKey key{mPlayheadTick, WorldDocument::MakeScenePlacementRotation(degrees)};
    if (candidate.Tracks.IsEmpty() == false)
    {
        const sequence::SequenceTrackRecord& track = candidate.Tracks[0];
        for (usize index = 0; index < track.KeyCount; ++index)
        {
            const sequencer::SequenceRotationKey& existing = candidate.RotationKeys[track.KeyOffset + index];
            if (existing.Tick == key.Tick)
            {
                key.Interpolation = existing.Interpolation;
                break;
            }
        }
    }
    const sequence::SequenceContentStatus result =
        candidate.Tracks.IsEmpty() == true
            ? sequence::TryAddSequenceObjectRotationTrack(candidate.Bindings[0].BindingId,
                                                          ROTATION_TRACK,
                                                          key,
                                                          candidate,
                                                          error)
            : sequence::TrySetSequenceObjectRotationKey(candidate.Tracks[0].TrackId, key, candidate, error);
    if (result != sequence::SequenceContentStatus::Success)
    {
        showStatus(GetSequenceError(error));
        return;
    }
    QByteArray source;
    QString message;
    if (TrySerialize(candidate, source, message) == false)
    {
        showStatus(message);
        return;
    }
    if (source != mSource)
    {
        mHistory.push(
            new SequenceEdit(tr("Key"), mSource, source, [this](const QByteArray& value) { restoreSource(value); }));
    }
}
} // namespace ludus::editor
