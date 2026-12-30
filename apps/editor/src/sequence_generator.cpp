#include "internal/world_sequence_timeline.h"

#include "internal/preview_viewport.h"
#include "internal/render_preview.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/matrix.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
using Key = sequence::SequenceKey;
using Channel = sequencer::SequenceChannel;
using Status = sequence::SequenceContentStatus;
constexpr int DEFAULT_BUDGET = 1024;
constexpr int TOLERANCE_DIGITS = 6;
constexpr float64 MIN_ERROR = 0.000001;
constexpr float64 DEFAULT_ERROR = 0.01;
constexpr float64 DEFAULT_ANGLE_ERROR = 0.1;
constexpr QLatin1StringView RESTS_FIELD(" rests=");
constexpr QLatin1StringView INSERTED_FIELD(" inserted=");
constexpr qsizetype DIGEST_CHARACTERS = 16;
constexpr int EXACT_DIGITS = 17;
constexpr float64 DEFAULT_AMOUNT = 0.2;
constexpr float64 MAX_DISTANCE = 1'000'000;
constexpr int DIALOG_WIDTH = 465;
constexpr int TEXT_HEIGHT = 122;
constexpr SequenceTimeUnit TICKS{ .Kind = SequenceTimeUnitKind::Ticks };

enum class Generator : int
{
    Poses,
    Sweep,
    Authored,
    Uniform,
    Ease,
    Anticipation,
    Relative,
};

bool ReadTime(const QString& text, uint32 rate, uint64& outTick)
{
    SequenceTimeText parsed;
    if (TryParseSequenceTime(text, rate, TICKS, parsed) != SequenceTimeParse::Exact || parsed.IsNegative == true)
    {
        return false;
    }
    outTick = parsed.Tick;
    return true;
}

/// Read one timed pose per line. A line keeps the stored components and blend of the offered key it came from: the
/// one at its time or, while no line was added or removed, the one at its position.
bool ReadControls(const QString& text,
                  const sequence::SequenceTrackRecord& track,
                  uint32 ticksPerSecond,
                  const Array<Key>& offered,
                  Array<Key>& outKeys,
                  QString& outError)
{
    const QStringList lines = text.split('\n'_L1, Qt::SkipEmptyParts);
    for (const QString& line : lines)
    {
        const qsizetype separator = line.indexOf(':'_L1);
        Key key{ .Channel = track.Channel };
        if (separator < 1 || ReadTime(line.left(separator), ticksPerSecond, key.Tick) == false ||
            (outKeys.IsEmpty() == false && key.Tick <= outKeys.GetLast().Tick))
        {
            outError = QObject::tr("Enter increasing times, one per line, followed by a colon and three values.");
            return false;
        }
        const QString value = line.mid(separator + 1).trimmed();
        const usize position = outKeys.GetSize();
        const Key* sameTimeOrNull = nullptr;
        for (const Key& candidate : offered)
        {
            if (candidate.Tick == key.Tick)
            {
                sameTimeOrNull = &candidate;
            }
        }
        const Key* samePositionOrNull = position < offered.GetSize() ? &offered[position] : nullptr;
        const uint64 tick = key.Tick;
        // Preserve exact stored components when only timing or other keys changed.
        if (sameTimeOrNull != nullptr && FormatSequenceValue(*sameTimeOrNull) == value)
        {
            key = *sameTimeOrNull;
        }
        else if (samePositionOrNull != nullptr && FormatSequenceValue(*samePositionOrNull) == value)
        {
            key = *samePositionOrNull;
        }
        else if (TryParseSequenceValue(value, key, outError) == false)
        {
            return false;
        }
        key.Tick = tick;
        const bool isSameList = lines.size() == static_cast<qsizetype>(offered.GetSize());
        const Key* blendOrNull = sameTimeOrNull == nullptr && isSameList == true ? samePositionOrNull : sameTimeOrNull;
        key.Interpolation =
            blendOrNull == nullptr ? sequencer::SequenceInterpolation::Linear : blendOrNull->Interpolation;
        if (outKeys.TryAdd(key) == false)
        {
            outError = QObject::tr("Free memory and retry the preview.");
            return false;
        }
    }
    if (outKeys.GetSize() < 2)
    {
        outError = QObject::tr("Enter at least two timed poses.");
        return false;
    }
    return true;
}

/// A dialog that grows to fit its wrapped report, which a fixed height would clip.
class GeneratorDialog final : public QDialog
{
public:
    using QDialog::QDialog;

protected:
    bool event(QEvent* event) override
    {
        const bool isHandled = QDialog::event(event);
        if (event->type() == QEvent::LayoutRequest && layout() != nullptr)
        {
            const int32 needed = layout()->totalHeightForWidth(width());
            if (needed > height())
            {
                resize(width(), needed);
            }
        }
        return isHandled;
    }
};

/// Digest of every key whose tick is not listed, so any edit to an inserted key is recognised.
QString DigestInsertedKeys(const sequence::SequenceDocument& document, usize trackIndex, const QStringList& rests)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    const auto add = [&hash](float64 value) {
        // Adding zero folds negative zero, which has no separate spelling in a saved sequence.
        hash.addData(QByteArray::number(value + 0.0, 'g', EXACT_DIGITS) + ' ');
    };
    Key key;
    for (usize i = 0; sequence::TryGetSequenceKey(document, trackIndex, i, key) == true; ++i)
    {
        const QString tick = QString::number(key.Tick);
        if (rests.contains(tick) == true)
        {
            continue;
        }
        hash.addData(tick.toLatin1() + ' ' + QByteArray::number(static_cast<int>(key.Interpolation)) + ' ');
        for (const float32 value :
             {key.Vector.X, key.Vector.Y, key.Vector.Z, key.Rotation.X, key.Rotation.Y, key.Rotation.Z, key.Rotation.W})
        {
            add(static_cast<float64>(value));
        }
        add(key.PositionWorld.X);
        add(key.PositionWorld.Y);
        add(key.PositionWorld.Z);
    }
    return QString::fromLatin1(hash.result().toHex().first(DIGEST_CHARACTERS));
}

/// Times where a previously eased track rests. Easing the inserted keys too would stop at each one.
/// Returns an empty list if a rest or an inserted key was moved, added, removed or edited since, because leaving out
/// the other keys would then discard that edit. A changed value or blend at a rest is kept with its pose.
QStringList ReadRests(const sequence::SequenceDocument& document, usize trackIndex)
{
    const std::string_view notes = document.Tracks[trackIndex].Generation.View();
    const QString recipe = QString::fromUtf8(notes.data(), static_cast<qsizetype>(notes.size()));
    const qsizetype inserted = recipe.indexOf(INSERTED_FIELD);
    const qsizetype field = recipe.indexOf(RESTS_FIELD);
    if (recipe.startsWith("v1 ease"_L1) == false || inserted < 0 || field < inserted)
    {
        return {};
    }
    const QStringList rests = recipe.mid(field + RESTS_FIELD.size()).split(','_L1, Qt::SkipEmptyParts);
    for (const QString& rest : rests)
    {
        Key key;
        const uint64 tick = rest.toULongLong();
        const usize index = sequence::FindSequenceKey(document, trackIndex, tick);
        if (sequence::TryGetSequenceKey(document, trackIndex, index, key) == false || key.Tick != tick)
        {
            return {};
        }
    }
    const QString digest = recipe.mid(inserted + INSERTED_FIELD.size(), DIGEST_CHARACTERS);
    return digest == DigestInsertedKeys(document, trackIndex, rests) ? rests : QStringList();
}

bool GenerateRelative(const sequencer::PreparedSequenceScene& scene,
                      usize target,
                      const Key& offset,
                      const Key& rotation,
                      Array<Key>& inoutPositions,
                      Array<Key>& outRotations)
{
    Array<sequencer::SequenceTargetOverride> packet;
    if (scene.IsPrepared() == false || packet.TryResize(scene.GetOverrideCount()) == false)
    {
        return false;
    }
    for (Key& key : inoutPositions)
    {
        if (sequencer::TryExtractSequenceOverrides(scene, {key.Tick}, {packet.GetData(), packet.GetSize()}) !=
            sequencer::SequenceStatus::Success)
        {
            return false;
        }
        bool hasSubject = false;
        for (const sequencer::SequenceTargetOverride& sample : packet)
        {
            if (sample.TargetIndex != target || sample.HasTransform == false)
            {
                continue;
            }
            const math::Affine3& pose = sample.LocalToWorld;
            const math::Matrix3 basis{{pose.Columns[0], pose.Columns[1], pose.Columns[2]}};
            math::Quaternion orientation;
            if (math::TryToRotation(basis, orientation) != math::MathStatus::Success)
            {
                return false;
            }
            const math::Vector3 position = math::TransformPoint(pose, offset.Vector);
            key.PositionWorld = {static_cast<float64>(position.X),
                                 static_cast<float64>(position.Y),
                                 static_cast<float64>(position.Z)};
            if (outRotations.TryAdd(
            {
                .Tick = key.Tick,
                .Channel = Channel::CameraRotation,
                .Rotation = orientation * rotation.Rotation,
            }) == false)
            {
                return false;
            }
            hasSubject = true;
            break;
        }
        if (hasSubject == false)
        {
            return false;
        }
    }
    return true;
}

Status SetRotations(uint64 bindingId,
                    const Array<Key>& keys,
                    sequence::SequenceDocument& inoutDocument,
                    sequence::SequenceContentError& outError)
{
    uint64 id = 0;
    for (const sequence::SequenceTrackRecord& track : inoutDocument.Tracks)
    {
        if (track.BindingId == bindingId && track.Channel == Channel::CameraRotation && track.IsEnabled == true)
        {
            id = track.TrackId;
        }
    }
    if (id == 0)
    {
        id = sequence::GetNextSequenceId(inoutDocument);
        const sequence::SequenceTrackRecord row
        {
            .TrackId = id,
            .BindingId = bindingId,
            .Channel = Channel::CameraRotation,
        };
        const Status status = sequence::TryAddSequenceTrack(row, keys[0], inoutDocument, outError);
        if (status != Status::Success)
        {
            return status;
        }
    }
    return sequence::TryReplaceSequenceKeys(id, {keys.GetData(), keys.GetSize()}, inoutDocument, outError);
}
// Position bake already checked start + duration. Map the companion rotation at exact fractions only.
bool RetimeRotation(const sequence::SequenceTravel& travel,
                    const Array<Key>& controls,
                    uint64 binding,
                    sequence::SequenceDocument& inoutDocument,
                    uint64& outRotationId,
                    QString& outDetails)
{
    const uint64 start = controls[0].Tick;
    const uint64 duration = controls.GetLast().Tick - start;
    if (duration == travel.Duration)
    {
        return true;
    }
    for (usize index = 0; index < inoutDocument.Tracks.GetSize(); ++index)
    {
        const sequence::SequenceTrackRecord row = inoutDocument.Tracks[index];
        if (row.BindingId != binding || row.Channel != Channel::CameraRotation || row.IsEnabled == false ||
            row.KeyCount < 2)
        {
            continue;
        }
        Array<Key> keys;
        if (keys.TryResize(row.KeyCount) == false)
        {
            return false;
        }
        for (usize i = 0; i < row.KeyCount; ++i)
        {
            Key& key = keys[i];
            uint64 offset = 0;
            if (sequence::TryGetSequenceKey(inoutDocument, index, i, key) == false || key.Tick < start ||
                TryRetimeSequenceOffset(key.Tick - start, duration, travel.Duration, offset) == false)
            {
                return false;
            }
            key.Tick = start + offset;
        }
        sequence::SequenceContentError problem;
        if (sequence::TryReplaceSequenceKeys(row.TrackId, {keys.GetData(), keys.GetSize()}, inoutDocument, problem) !=
            Status::Success)
        {
            return false;
        }
        outRotationId = row.TrackId;
        outDetails = QObject::tr("Retimed %1 camera rotation keys to ticks %2–%3.")
                         .arg(row.KeyCount)
                         .arg(keys[0].Tick)
                         .arg(keys.GetLast().Tick);
        break;
    }
    return true;
}
} // namespace

void WorldSequenceTimeline::generateKeys()
{
    const SequenceItem selection = mRows->GetSelection();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize index = sequence::FindSequenceTrack(document, selection.Id);
    if ((selection.Kind != SequenceItemKind::Track && selection.Kind != SequenceItemKind::Key) ||
        index >= document.Tracks.GetSize() || mHasPreparationProblem == true || mStagedPlacement.isEmpty() == false ||
        mViewMode == ViewMode::PilotCamera)
    {
        showProblem(tr("Finish any staged pose, leave Pilot and select a bound transform track in Preview."));
        return;
    }
    const sequence::SequenceTrackRecord track = document.Tracks[index];
    const bool isPosition = track.Channel == Channel::Translation || track.Channel == Channel::CameraPosition;
    if (track.IsEnabled == false || (isPosition == false && track.Channel != Channel::Scale &&
                                     track.Channel != Channel::Rotation && track.Channel != Channel::CameraRotation))
    {
        showProblem(tr("Select an enabled position, rotation or scale track."));
        return;
    }
    setPlaying(false);
    const QByteArray base = mSession.GetSource();
    const QByteArray world = mCapturedScene;
    const uint32 rate = document.TicksPerSecond;
    const uint64 tick = mPlayheadTick;
    GeneratorDialog dialog(this);
    dialog.setWindowTitle(tr("Generate editable keys · %1").arg(getTrackName(track.TrackId)));
    dialog.setMinimumWidth(DIALOG_WIDTH);
    QFormLayout layout(&dialog);
    QComboBox mode;
    mode.setObjectName(QStringLiteral("sequenceGeneratorMode"));
    mode.addItem(tr("Between poses"), static_cast<int>(Generator::Poses));
    mode.addItem(tr("Transform sweep · first to last"), static_cast<int>(Generator::Sweep));
    if (isPosition == true)
    {
        mode.addItem(tr("Travel along path · authored time"), static_cast<int>(Generator::Authored));
        mode.addItem(tr("Travel along path · constant speed"), static_cast<int>(Generator::Uniform));
        if (track.Channel == Channel::Translation)
        {
            mode.addItem(tr("Anticipation · before selected key"), static_cast<int>(Generator::Anticipation));
        }
        else
        {
            mode.addItem(tr("Camera relative to selected World object"), static_cast<int>(Generator::Relative));
        }
    }
    // Between the travel modes and the modes that need another selection, or last for rotation and scale.
    mode.insertItem(isPosition == true ? mode.count() - 1 : mode.count(),
                    tr("Ease between poses · rest at each"),
                    static_cast<int>(Generator::Ease));
    layout.addRow(tr("Generator"), &mode);
    QPlainTextEdit controls;
    controls.setObjectName(QStringLiteral("sequenceControls"));
    controls.setMaximumHeight(TEXT_HEIGHT);
    const QStringList rests = ReadRests(document, index);
    const bool isEditedEase = rests.isEmpty() == true && track.Generation.View().starts_with("v1 ease") == true;
    Array<Key> allKeys;
    Array<Key> restKeys;
    QStringList lines;
    QStringList restLines;
    Key first;
    Key last;
    for (usize i = 0; i < track.KeyCount; ++i)
    {
        if (sequence::TryGetSequenceKey(document, index, i, last) == false)
        {
            return;
        }
        if (i == 0)
        {
            first = last;
        }
        lines.append(QStringLiteral("%1: %2").arg(last.Tick).arg(FormatSequenceValue(last)));
        const bool isRest = rests.contains(QString::number(last.Tick));
        if (isRest == true)
        {
            restLines.append(lines.last());
        }
        if (allKeys.TryAdd(last) == false || (isRest == true && restKeys.TryAdd(last) == false))
        {
            showProblem(tr("Free memory and open the generator again."));
            return;
        }
    }
    const QString allPoses = lines.join('\n'_L1);
    const QString restPoses = restLines.size() < 2 ? allPoses : restLines.join('\n'_L1);
    controls.setPlainText(allPoses);
    layout.addRow(tr("Tick or seconds (2s)\nfollowed by X, Y, Z"), &controls);
    QLineEdit duration(QString::number(last.Tick - first.Tick));
    duration.setObjectName(QStringLiteral("sequenceGeneratorDuration"));
    layout.addRow(tr("Duration (ticks or s)"), &duration);
    QCheckBox retime(tr("Retime camera rotation with position"));
    retime.setChecked(true);
    layout.addRow(&retime);
    QDoubleSpinBox error;
    error.setDecimals(TOLERANCE_DIGITS);
    error.setRange(MIN_ERROR, MAX_DISTANCE);
    const bool isRotation = track.Channel == Channel::Rotation || track.Channel == Channel::CameraRotation;
    error.setValue(isRotation == true ? DEFAULT_ANGLE_ERROR : DEFAULT_ERROR);
    const QString unit =
        isRotation == true ? QStringLiteral("°") : (track.Channel == Channel::Scale ? QStringLiteral("×") : tr("m"));
    layout.addRow(tr("Bake error (%1)").arg(unit), &error);
    QSpinBox budget;
    budget.setRange(2, static_cast<int>(sequence::GetSequenceContentLimits().Sampler.MaxKeys));
    budget.setValue(DEFAULT_BUDGET);
    layout.addRow(tr("Max keys"), &budget);
    QLineEdit clearance;
    clearance.setObjectName(QStringLiteral("sequenceGeneratorClearance"));
    clearance.setPlaceholderText(tr("Optional · start X, end X, minimum Y"));
    layout.addRow(tr("Clearance (m)"), &clearance);
    QDoubleSpinBox amount;
    amount.setRange(0, 1);
    amount.setValue(DEFAULT_AMOUNT);
    layout.addRow(tr("Anticipation fraction"), &amount);
    QLineEdit offset(QStringLiteral("0, 1, 4"));
    QLineEdit orientation(QStringLiteral("0, 0, 0"));
    layout.addRow(tr("Local offset (m)"), &offset);
    layout.addRow(tr("Local rotation (°)"), &orientation);
    QLabel message;
    message.setWordWrap(true);
    message.setTextFormat(Qt::PlainText);
    message.setObjectName(QStringLiteral("sequenceGeneratorReport"));
    layout.addRow(&message);
    QCheckBox original(tr("Compare original at %1").arg(formatTime(tick)));
    original.setObjectName(QStringLiteral("sequenceGeneratorOriginal"));
    original.setEnabled(false);
    layout.addRow(&original);
    QLabel presentation;
    presentation.setObjectName(QStringLiteral("sequenceGeneratorPresentation"));
    presentation.setTextFormat(Qt::PlainText);
    presentation.setWordWrap(true);
    layout.addRow(&presentation);
    QTimer poll;
    poll.setInterval(mPresentationTimer.interval());
    uint64 requestedRevision = 0;
    QString requestedView;
    const auto showPresentation = [&]() {
        if (mViewportOrNull.isNull() == true)
        {
            poll.stop();
            return;
        }
        const uint64 visible = mViewportOrNull->GetPresentedWorldLightingFrame().SequenceRevision;
        if (visible == requestedRevision)
        {
            presentation.setText(tr("Showing %1 · revision %2").arg(requestedView).arg(visible));
            poll.stop();
        }
        else
        {
            presentation.setText(tr("Requested %1 · revision %2. Last presented revision %3.")
                                     .arg(requestedView)
                                     .arg(requestedRevision)
                                     .arg(visible));
        }
    };
    connect(&poll, &QTimer::timeout, &dialog, showPresentation);
    QDialogButtonBox buttons(QDialogButtonBox::Cancel);
    QPushButton* preview = buttons.addButton(tr("Preview"), QDialogButtonBox::ActionRole);
    QPushButton* apply = buttons.addButton(tr("Replace keys"), QDialogButtonBox::AcceptRole);
    preview->setObjectName(QStringLiteral("sequenceGeneratePreview"));
    apply->setObjectName(QStringLiteral("sequenceGenerateApply"));
    buttons.button(QDialogButtonBox::Cancel)->setDefault(true);
    layout.addRow(&buttons);
    QByteArray candidate;
    SequencePreviewSample sample;
    const auto invalidate = [&]() {
        // Keep the last validated comparison available while repairing a rejected draft.
        apply->setEnabled(false);
        message.setText(tr("Preview to inspect the replacement before applying it."));
    };
    const auto changeMode = [&]() {
        const Generator generator = static_cast<Generator>(mode.currentData().toInt());
        const bool isTravel = generator == Generator::Uniform || generator == Generator::Authored;
        layout.setRowVisible(&duration, isTravel == true || generator == Generator::Anticipation);
        layout.setRowVisible(&retime, isTravel == true && track.Channel == Channel::CameraPosition);
        layout.setRowVisible(&budget, isTravel == true || generator == Generator::Ease);
        layout.setRowVisible(&error, isTravel == true || generator == Generator::Ease);
        layout.setRowVisible(&clearance, isTravel);
        layout.setRowVisible(&amount, generator == Generator::Anticipation);
        layout.setRowVisible(&offset, generator == Generator::Relative);
        layout.setRowVisible(&orientation, generator == Generator::Relative);
        controls.setReadOnly(generator == Generator::Anticipation);
        // Offer the poses of an earlier ease again, but never replace text the author changed.
        const QString& offered = generator == Generator::Ease ? restPoses : allPoses;
        if (controls.toPlainText() == (generator == Generator::Ease ? allPoses : restPoses))
        {
            controls.setPlainText(offered);
        }
        if (generator == Generator::Ease && isEditedEase == true)
        {
            message.setText(tr("This track was eased before and its original poses are not recorded, or its keys were "
                               "edited since. Every key is listed. Remove the lines the motion should pass through, "
                               "then Preview."));
        }
        invalidate();
    };
    connect(&mode, &QComboBox::currentIndexChanged, &dialog, changeMode);
    connect(&controls, &QPlainTextEdit::textChanged, &dialog, invalidate);
    for (QLineEdit* field : {&duration, &offset, &orientation, &clearance})
    {
        connect(field, &QLineEdit::textChanged, &dialog, invalidate);
    }
    connect(&retime, &QCheckBox::toggled, &dialog, invalidate);
    connect(&amount, &QDoubleSpinBox::valueChanged, &dialog, invalidate);
    connect(&error, &QDoubleSpinBox::valueChanged, &dialog, invalidate);
    connect(&budget, &QSpinBox::valueChanged, &dialog, invalidate);
    changeMode();
    const auto current = [&]() {
        return base == mSession.GetSource() && world == mCapturedScene && tick == mPlayheadTick &&
               mIsPreviewing == true && mPreviewOrNull.isNull() == false && mHasPreparationProblem == false;
    };
    const auto compare = [&]() {
        if (current() == true && candidate.isEmpty() == false)
        {
            SequencePreviewSample shown = original.isChecked() == true ? mSample : sample;
            shown.HasCamera = shown.HasCamera == true && mViewMode == ViewMode::SequenceCamera;
            mPreviewOrNull->SetSequencePreview(shown);
            requestedRevision = mPreviewOrNull->GetSequencePreviewRevision();
            requestedView = original.isChecked() == true ? tr("original") : tr("last valid candidate");
            poll.start();
            showPresentation();
        }
    };
    connect(&original, &QCheckBox::toggled, &dialog, compare);
    connect(preview, &QPushButton::clicked, &dialog, [&]() {
        invalidate();
        if (current() == false)
        {
            message.setText(tr("The World or sequence changed. Cancel and reopen this preview."));
            return;
        }
        sequence::SequenceDocument draft;
        sequence::SequenceContentError problem;
        const Generator generator = static_cast<Generator>(mode.currentData().toInt());
        if (sequence::TryReadSequenceSource({base.constData(), static_cast<usize>(base.size())}, draft, problem) !=
            Status::Success)
        {
            message.setText(GetSequenceFieldError(problem));
            return;
        }
        QString reason;
        Array<Key> keys;
        const Array<Key>& offered = generator == Generator::Ease && restKeys.GetSize() >= 2 ? restKeys : allKeys;
        if (ReadControls(controls.toPlainText(), track, rate, offered, keys, reason) == false)
        {
            message.setText(reason);
            return;
        }
        bool hasStep = false;
        for (Key& key : keys)
        {
            if (generator != Generator::Ease)
            {
                key.Interpolation = sequencer::SequenceInterpolation::Linear;
            }
            hasStep = hasStep == true || key.Interpolation == sequencer::SequenceInterpolation::Step;
        }
        uint64 ticks = 0;
        const bool isTravel = generator == Generator::Authored || generator == Generator::Uniform;
        if ((isTravel == true || generator == Generator::Anticipation) &&
            (ReadTime(duration.text(), rate, ticks) == false || ticks == 0))
        {
            message.setText(tr("Choose a positive duration landing on a whole tick."));
            return;
        }
        Status status = Status::Success;
        QString details;
        uint64 rotationId = 0;
        const QByteArray revision = QCryptographicHash::hash(base, QCryptographicHash::Sha256).toHex();
        QString recipe = QStringLiteral("v1 %1 source=%2")
                             .arg(generator == Generator::Sweep ? QStringLiteral("sweep") : QStringLiteral("poses"),
                                  QString::fromLatin1(revision));
        if (generator == Generator::Anticipation)
        {
            const usize pin = sequence::FindSequenceKey(draft, index, selection.Tick);
            if (selection.Kind != SequenceItemKind::Key || pin == 0 || pin >= keys.GetSize() - 1 ||
                keys[pin].Tick != selection.Tick || ticks < 2 || ticks >= selection.Tick - keys[pin - 1].Tick)
            {
                message.setText(
                    tr("Select an interior key and use at least two lead ticks starting after the previous key."));
                return;
            }
            recipe = QStringLiteral("v1 anticipation source=%1 pin=%2 duration=%3 fraction=%4")
                         .arg(QString::fromLatin1(revision))
                         .arg(selection.Tick)
                         .arg(ticks)
                         .arg(amount.value());
            Key anchor = keys[pin];
            anchor.Tick -= ticks;
            sequencer::SequenceObjectSample previous;
            if (sequencer::TryEvaluateSequenceObject(mAccepted.Scene.GetPlan().GetSequence(),
                                                     track.BindingId,
                                                     {anchor.Tick},
                                                     previous) != sequencer::SequenceStatus::Success)
            {
                message.setText(tr("Rebind the moving object and preview again."));
                return;
            }
            anchor.Vector = previous.TransformLocal.Translation;
            Key lead = keys[pin];
            lead.Tick -= ticks / 2;
            lead.Vector = lead.Vector - (keys[pin + 1].Vector - lead.Vector) * static_cast<float32>(amount.value());
            status = sequence::TrySetSequenceKey(track.TrackId, anchor, draft, problem);
            if (status == Status::Success)
            {
                status = sequence::TrySetSequenceKey(track.TrackId, lead, draft, problem);
            }
            details = tr("Insert at %1. Main motion remains pinned at %2.").arg(lead.Tick).arg(selection.Tick);
        }
        else
        {
            if (generator == Generator::Sweep && keys.GetSize() > 2)
            {
                keys.RemoveRange(1, keys.GetSize() - 1);
            }
            if (generator == Generator::Relative)
            {
                Key local{ .Channel = Channel::Translation };
                Key angles{ .Channel = Channel::Rotation };
                Array<Key> rotations;
                if (findBinding(mSelected) == 0 || TryParseSequenceValue(offset.text(), local, reason) == false ||
                    TryParseSequenceValue(orientation.text(), angles, reason) == false ||
                    GenerateRelative(mAccepted.Scene,
                                     mAccepted.Adapter.FindTarget(mSelected),
                                     local,
                                     angles,
                                     keys,
                                     rotations) == false)
                {
                    message.setText(reason.isEmpty() == true
                                        ? tr("Select a bound moving object with unit scale and check its key times.")
                                        : reason);
                    return;
                }
                recipe = QStringLiteral("v1 relative source=%1 subject=%2 offset=%3 degrees=%4")
                             .arg(QString::fromLatin1(revision))
                             .arg(findBinding(mSelected))
                             .arg(offset.text(), orientation.text());
                status = SetRotations(track.BindingId, rotations, draft, problem);
                details = tr("Also replace camera rotation with %1 subject-relative keys.").arg(rotations.GetSize());
            }
            if (status == Status::Success)
            {
                status =
                    sequence::TryReplaceSequenceKeys(track.TrackId, {keys.GetData(), keys.GetSize()}, draft, problem);
            }
        }
        if (generator == Generator::Ease && status == Status::Success)
        {
            const sequence::SequenceEase settings
            {
                .TrackId = track.TrackId,
                .MaximumError = isRotation == true ? math::DegreesToRadians(error.value()) : error.value(),
                .MaxKeys = static_cast<usize>(budget.value()),
            };
            sequence::SequenceEaseReport report;
            status = sequence::TryEaseSequenceKeys(settings, draft, report, problem);
            if (status != Status::Success)
            {
                const std::string_view repair = problem.Reason.View();
                message.setText(tr("%1 Ticks %2–%3")
                                    .arg(QString::fromUtf8(repair.data(), static_cast<qsizetype>(repair.size())))
                                    .arg(report.FirstTick)
                                    .arg(report.LastTick));
                return;
            }
            recipe = QStringLiteral("v1 ease source=%1 error=%2").arg(QString::fromLatin1(revision)).arg(error.value());
            QStringList ticksAtRest;
            for (const Key& key : keys)
            {
                ticksAtRest.append(QString::number(key.Tick));
            }
            // A long list does not fit in the notes. The next ease then offers every key, as for other tracks.
            const QString field =
                INSERTED_FIELD + DigestInsertedKeys(draft, index, ticksAtRest) + RESTS_FIELD + ticksAtRest.join(','_L1);
            if (recipe.size() + field.size() <= static_cast<qsizetype>(content::MAX_MESSAGE_BYTES))
            {
                recipe += field;
            }
            const float64 bound =
                isRotation == true ? math::RadiansToDegrees(report.MaximumError) : report.MaximumError;
            details = tr("Rests at %1 poses · error ≤ %2 %3.").arg(keys.GetSize()).arg(bound).arg(unit);
        }
        if (isTravel == true && status == Status::Success)
        {
            const QByteArray hash =
                QCryptographicHash::hash(controls.toPlainText().toUtf8(), QCryptographicHash::Sha256);
            sequence::SequenceTravel settings
            {
                .TrackId = track.TrackId,
                .Duration = ticks,
                .Timing = generator == Generator::Uniform ? sequence::TravelTiming::ConstantSpeed
                                                          : sequence::TravelTiming::Authored,
                .PositionError = error.value(),
                .MaxKeys = static_cast<usize>(budget.value()),
            };
            (void)TryReadLittleEndian(
                {reinterpret_cast<const uint8*>(hash.constData()), static_cast<usize>(hash.size())},
                settings.Revision);
            if (clearance.text().trimmed().isEmpty() == false)
            {
                math::Vector3d limits;
                if (TryParseSequenceVector(clearance.text(), limits) == false)
                {
                    message.setText(tr("Enter start X, end X and minimum Y in track coordinates."));
                    return;
                }
                settings.ShouldCheckClearance = true;
                settings.StartX = limits.X;
                settings.EndX = limits.Y;
                settings.MinimumY = limits.Z;
            }
            sequence::SequenceTravelReport report;
            status = sequence::TryBakeSequenceTravel(settings, draft, report, problem);
            if (status != Status::Success)
            {
                const std::string_view repair = problem.Reason.View();
                message.setText(tr("%1 Control %2 · ticks %3–%4")
                                    .arg(QString::fromUtf8(repair.data(), static_cast<qsizetype>(repair.size())))
                                    .arg(report.Control + 1)
                                    .arg(report.FirstTick)
                                    .arg(report.LastTick));
                return;
            }
            recipe = QStringLiteral("v1 travel source=%1 path=%2 mode=%3 duration=%4 error=%5 budget=%6 clearance=%7")
                         .arg(QString::fromLatin1(revision))
                         .arg(report.Revision)
                         .arg(generator == Generator::Uniform ? QStringLiteral("constant") : QStringLiteral("authored"))
                         .arg(ticks)
                         .arg(error.value())
                         .arg(budget.value())
                         .arg(clearance.text());
            QString orientationReport = tr("Rotation unchanged.");
            if (track.Channel == Channel::CameraPosition && retime.isChecked() == true &&
                RetimeRotation(settings, keys, track.BindingId, draft, rotationId, orientationReport) == false)
            {
                message.setText(tr("Keep rotation keys within the path span and choose a duration that puts them on "
                                   "whole ticks, or clear Retime camera rotation."));
                return;
            }
            if (rotationId != 0)
            {
                recipe += QStringLiteral(" rotation=%1").arg(rotationId);
            }
            details = tr("Path %1 · %2 m · error ≤ %3 m. %4")
                          .arg(report.Revision)
                          .arg(report.Length)
                          .arg(report.MaximumError)
                          .arg(orientationReport);
        }
        if (status != Status::Success)
        {
            message.setText(GetSequenceFieldError(problem));
            return;
        }
        const QByteArray bytes = recipe.toUtf8();
        for (sequence::SequenceTrackRecord& row : draft.Tracks)
        {
            const bool isRelativeRotation = generator == Generator::Relative && row.BindingId == track.BindingId &&
                                            row.Channel == Channel::CameraRotation && row.IsEnabled == true;
            if ((row.TrackId == track.TrackId || row.TrackId == rotationId || isRelativeRotation == true) &&
                row.Generation.Set({bytes.constData(), static_cast<usize>(bytes.size())}) == false)
            {
                message.setText(tr("Shorten the numeric inputs so the generation notes fit in the sequence."));
                return;
            }
        }
        sequence::SequenceDefinitionView definition;
        sequencer::PreparedSequenceScene scene;
        sequencer::SequenceDiagnostic diagnostic;
        Array<sequencer::SequenceTargetOverride> packet;
        if (sequence::TryMakeSequenceDefinition(draft, definition) != Status::Success ||
            sequencer::TryPrepareSequenceScene(definition.GetDefinition(),
                                               mAdapter.GetCatalog(),
                                               { .Limits = sequence::GetSequenceContentLimits() },
                                               scene,
                                               diagnostic) != sequencer::SequenceStatus::Success ||
            packet.TryResize(scene.GetOverrideCount()) == false ||
            sequencer::TryExtractSequenceOverrides(scene, {tick}, {packet.GetData(), packet.GetSize()}) !=
                sequencer::SequenceStatus::Success)
        {
            message.setText(tr("Rebind missing targets and check the playback range before previewing."));
            return;
        }
        SequencePreviewSample next;
        SequenceSceneAdapter::PreviewLimits limits;
        mAdapter.MakePreview({packet.GetData(), packet.GetSize()}, next, limits);
        if (limits.Collapsed.isEmpty() == false || limits.HiddenInWorld.isEmpty() == false ||
            limits.MovedFoliage.isEmpty() == false)
        {
            message.setText(tr("Restore a visible mesh with nonzero scale and keep planted terrain stationary."));
            return;
        }
        sequencer::SequenceCameraSelection camera;
        if (sequencer::TryEvaluateSequenceCameraSelection(scene.GetPlan(), {tick}, camera) ==
            sequencer::SequenceStatus::Success)
        {
            next.HasCamera =
                sequencer::TryEvaluateSequenceCamera(scene.GetPlan().GetSequence(),
                                                     camera.CameraBindingId,
                                                     {tick},
                                                     { .ViewportAspect = mPreviewOrNull->GetViewportAspect() },
                                                     next.Camera) == sequencer::SequenceStatus::Success;
            if (next.HasCamera == false)
            {
                message.setText(tr("Check the active camera and its lens at this tick."));
                return;
            }
        }
        QByteArray serialized;
        if (TrySerializeSequence(draft, serialized, reason) == false)
        {
            message.setText(reason);
            return;
        }
        candidate = Move(serialized);
        sample = Move(next);
        const usize count = draft.Tracks[index].KeyCount;
        Key begin;
        Key end;
        (void)sequence::TryGetSequenceKey(draft, index, 0, begin);
        (void)sequence::TryGetSequenceKey(draft, index, count - 1, end);
        message.setText(tr("%1 · %2 → %3 keys · ticks %4–%5 · %6. %7")
                            .arg(GetSequenceTrackName(track))
                            .arg(track.KeyCount)
                            .arg(count)
                            .arg(begin.Tick)
                            .arg(end.Tick)
                            .arg(hasStep == true ? tr("linear and step") : tr("linear"), details));
        original.setEnabled(true);
        apply->setEnabled(true);
        compare();
    });
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(apply, &QPushButton::clicked, &dialog, [&]() {
        if (current() == true && candidate.isEmpty() == false)
        {
            dialog.accept();
        }
        else
        {
            message.setText(tr("Cancel and preview the current revision again."));
        }
    });
    const bool isAccepted = dialog.exec() == QDialog::Accepted;
    if (current() == true && isAccepted == true && apply->isEnabled() == true)
    {
        applyEdit(tr("Generate editable keys"),
                  [&candidate](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryReadSequenceSource(
                          {candidate.constData(), static_cast<usize>(candidate.size())},
                          inoutDocument,
                          outError);
                  });
    }
    samplePreview();
}
} // namespace ludus::editor
