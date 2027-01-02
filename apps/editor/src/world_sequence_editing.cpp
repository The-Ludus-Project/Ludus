#include "internal/world_sequence_timeline.h"

#include "internal/preview_viewport.h"
#include "internal/render_preview.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QActionGroup>
#include <QComboBox>
#include <QInputDialog>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>

#include <limits>
#include <string_view>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;
namespace
{
constexpr qsizetype AXIS_COUNT = 3;
constexpr float64 HALF_TURN_DEGREES = 180;
constexpr uint32 AUDIO_TIMEBASE = 48'000;
/// Keys a menu lists around the selected time.
constexpr qsizetype MAX_MENU_KEYS = 24;
constexpr int MAX_LISTED_CONFLICTS = 8;
constexpr usize MAX_TIMEBASE_REPAIRS = 4096;
constexpr uint64 LAST_TICK = std::numeric_limits<uint64>::max();

using Status = sequence::SequenceContentStatus;

math::Vector3 ReadVector(const QJsonArray& values)
{
    return {static_cast<float32>(values.at(0).toDouble()),
            static_cast<float32>(values.at(1).toDouble()),
            static_cast<float32>(values.at(2).toDouble())};
}

/// Placement member that a transform channel poses, or empty.
QString GetPlacementKey(sequencer::SequenceChannel channel)
{
    switch (channel)
    {
        case sequencer::SequenceChannel::Translation:
            return QStringLiteral("position");
        case sequencer::SequenceChannel::Rotation:
            return QStringLiteral("rotation");
        case sequencer::SequenceChannel::Scale:
            return QStringLiteral("scale");
        default:
            return {};
    }
}

sequence::SequenceKey MakePlacementKey(sequencer::SequenceChannel channel, const QJsonObject& placement, uint64 tick)
{
    sequence::SequenceKey key{ .Tick = tick, .Channel = channel };
    const QJsonArray axes = placement.value(GetPlacementKey(channel)).toArray();
    if (channel == sequencer::SequenceChannel::Rotation)
    {
        key.Rotation = WorldDocument::MakeScenePlacementRotation(axes);
    }
    else
    {
        key.Vector = ReadVector(axes);
    }
    return key;
}

/// Read the key at exactly this tick of a track that may no longer exist.
bool TryGetKeyAt(const sequence::SequenceDocument& document,
                 uint64 trackId, // NOLINT(bugprone-easily-swappable-parameters)
                 uint64 tick,
                 sequence::SequenceKey& outKey)
{
    const usize trackIndex = sequence::FindSequenceTrack(document, trackId);
    sequence::SequenceKey key;
    if (trackIndex >= document.Tracks.GetSize() ||
        sequence::TryGetSequenceKey(document, trackIndex, sequence::FindSequenceKey(document, trackIndex, tick), key) ==
            false ||
        key.Tick != tick)
    {
        return false;
    }
    outKey = key;
    return true;
}

/// Enabled track writing a channel of a binding, else a muted one, or the track count.
usize FindChannelTrack(const sequence::SequenceDocument& document,
                       uint64 bindingId,
                       sequencer::SequenceChannel channel) noexcept
{
    usize found = document.Tracks.GetSize();
    for (usize index = 0; index < document.Tracks.GetSize(); ++index)
    {
        const sequence::SequenceTrackRecord& track = document.Tracks[index];
        const bool isMatch = track.BindingId == bindingId && track.Channel == channel;
        if (isMatch == true && (found == document.Tracks.GetSize() || track.IsEnabled == true))
        {
            found = index;
        }
        if (isMatch == true && track.IsEnabled == true)
        {
            break;
        }
    }
    return found;
}

/// Set one key of a binding, adding the channel's track when it has none. An existing key keeps its blend.
Status TrySetChannelKey(uint64 bindingId,
                        sequence::SequenceKey key,
                        sequence::SequenceDocument& inoutDocument,
                        sequence::SequenceContentError& outError)
{
    const usize trackIndex = FindChannelTrack(inoutDocument, bindingId, key.Channel);
    if (trackIndex == inoutDocument.Tracks.GetSize())
    {
        sequence::SequenceTrackRecord track;
        track.TrackId = sequence::GetNextSequenceId(inoutDocument);
        track.BindingId = bindingId;
        track.Channel = key.Channel;
        return sequence::TryAddSequenceTrack(track, key, inoutDocument, outError);
    }
    const uint64 trackId = inoutDocument.Tracks[trackIndex].TrackId;
    sequence::SequenceKey existing;
    if (TryGetKeyAt(inoutDocument, trackId, key.Tick, existing) == true)
    {
        key.Interpolation = existing.Interpolation;
    }
    return sequence::TrySetSequenceKey(trackId, key, inoutDocument, outError);
}

/// Move a cut between its neighbours. The caller checks that range.
Status TryMoveCameraCut(uint64 tick, // NOLINT(bugprone-easily-swappable-parameters)
                        uint64 destination,
                        uint64 cameraBindingId,
                        sequence::SequenceDocument& inoutDocument,
                        sequence::SequenceContentError& outError)
{
    const Status status = sequence::TrySetSequenceCameraCut(destination, cameraBindingId, inoutDocument, outError);
    return status == Status::Success ? sequence::TryRemoveSequenceCameraCut(tick, inoutDocument, outError) : status;
}
} // namespace

bool WorldSequenceTimeline::canBindSelection() const
{
    return mCanEdit == true && mViewportOrNull.isNull() == false && mSelected.isEmpty() == false &&
           mViewportOrNull->GetObjectInteraction().GetBasePlacement().value("rotation"_L1).toArray().size() ==
               AXIS_COUNT &&
           mAdapter.FindTarget(mSelected) != sequencer::SEQUENCE_NO_INDEX;
}

QString WorldSequenceTimeline::getBoundEntity(const sequence::SequenceBindingRecord& binding) const
{
    if (binding.Kind == sequencer::SequenceBindingKind::SequenceCamera)
    {
        return {};
    }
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

uint64 WorldSequenceTimeline::findBinding(const QString& entity) const
{
    for (const sequence::SequenceBindingRecord& binding : mSession.GetDocument().Bindings)
    {
        if (entity.isEmpty() == false && binding.SubobjectKey == 0 && getBoundEntity(binding) == entity)
        {
            return binding.BindingId;
        }
    }
    return 0;
}

bool WorldSequenceTimeline::isMissing(const sequence::SequenceBindingRecord& binding) const
{
    return binding.Kind != sequencer::SequenceBindingKind::SequenceCamera && mWorldOrNull != nullptr &&
           mWorldOrNull->Entity(getBoundEntity(binding)).isEmpty() == true;
}

QString WorldSequenceTimeline::getBindingName(uint64 bindingId) const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize index = sequence::FindSequenceBinding(document, bindingId);
    if (index >= document.Bindings.GetSize())
    {
        return tr("Binding %1").arg(bindingId);
    }
    const sequence::SequenceBindingRecord& binding = document.Bindings[index];
    const std::string_view label = binding.Label.View();
    const QString labelText = QString::fromUtf8(label.data(), static_cast<qsizetype>(label.size()));
    if (binding.Kind == sequencer::SequenceBindingKind::SequenceCamera)
    {
        return labelText.isEmpty() == true ? tr("Camera %1").arg(bindingId) : labelText;
    }
    const QString entity = getBoundEntity(binding);
    if (isMissing(binding) == true || mWorldOrNull == nullptr)
    {
        // The World no longer knows the entity, so its saved label and identity are all that is left to recognise.
        return labelText.isEmpty() == true ? entity : tr("%1 (%2)").arg(labelText, entity);
    }
    return mWorldOrNull->GetQualifiedEntityName(entity);
}

QString WorldSequenceTimeline::getTrackName(uint64 trackId) const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize index = sequence::FindSequenceTrack(document, trackId);
    if (index >= document.Tracks.GetSize())
    {
        return tr("Track %1").arg(trackId);
    }
    const sequence::SequenceTrackRecord& track = document.Tracks[index];
    return tr("%1 %2").arg(getBindingName(track.BindingId), GetSequenceTrackName(track));
}

QString WorldSequenceTimeline::formatTime(uint64 tick) const
{
    return FormatSequenceTime(tick, mSession.GetDocument().TicksPerSecond, mUnit);
}

QString WorldSequenceTimeline::describeInterval(uint64 tick) const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const SequenceItem& item = mRows->GetSelection();
    const bool hasTrack = item.Kind == SequenceItemKind::Track || item.Kind == SequenceItemKind::Key;
    const usize trackIndex =
        hasTrack == true ? sequence::FindSequenceTrack(document, item.Id) : document.Tracks.GetSize();
    if (trackIndex >= document.Tracks.GetSize())
    {
        return {};
    }
    bool hasPrevious = false;
    bool hasNext = false;
    uint64 previous = 0;
    uint64 next = 0;
    for (usize keyIndex = 0; keyIndex < document.Tracks[trackIndex].KeyCount && hasNext == false; ++keyIndex)
    {
        sequence::SequenceKey key;
        if (sequence::TryGetSequenceKey(document, trackIndex, keyIndex, key) == false)
        {
            break;
        }
        hasNext = key.Tick > tick;
        (hasNext == true ? next : previous) = key.Tick;
        hasPrevious = hasPrevious == true || hasNext == false;
    }
    if (hasPrevious == true && hasNext == true)
    {
        return tr(" (between keys at %1 and %2)").arg(formatTime(previous), formatTime(next));
    }
    return hasPrevious == true ? tr(" (last key at %1)").arg(formatTime(previous))
                               : tr(" (before the first key at %1)").arg(formatTime(next));
}

uint64 WorldSequenceTimeline::findTrack(uint64 bindingId, sequencer::SequenceChannel channel) const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize index = FindChannelTrack(document, bindingId, channel);
    return index < document.Tracks.GetSize() ? document.Tracks[index].TrackId : 0;
}

uint64 WorldSequenceTimeline::getActiveCamera() const
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const SequenceItem& item = mRows->GetSelection();
    uint64 bindingId = item.Kind == SequenceItemKind::Binding ? item.Id : 0;
    if (const usize track = sequence::FindSequenceTrack(document, item.Id);
        (item.Kind == SequenceItemKind::Track || item.Kind == SequenceItemKind::Key) &&
        track < document.Tracks.GetSize())
    {
        bindingId = document.Tracks[track].BindingId;
    }
    const usize binding = sequence::FindSequenceBinding(document, bindingId);
    if (bindingId != 0 && binding < document.Bindings.GetSize() &&
        document.Bindings[binding].Kind == sequencer::SequenceBindingKind::SequenceCamera)
    {
        return bindingId;
    }
    for (const sequencer::SequenceCameraInterval& interval : document.CameraSelection)
    {
        if (mPlayheadTick >= interval.StartTick && mPlayheadTick < interval.EndTick)
        {
            return interval.CameraBindingId;
        }
    }
    return 0;
}

bool WorldSequenceTimeline::tryGetSelectedKey(sequence::SequenceKey& outKey) const
{
    const SequenceItem& item = mRows->GetSelection();
    return item.Kind == SequenceItemKind::Key && TryGetKeyAt(mSession.GetDocument(), item.Id, item.Tick, outKey);
}

QString WorldSequenceTimeline::describeError(const sequence::SequenceContentError& error) const
{
    if (error.Sequence.Status == sequencer::SequenceStatus::ConflictingWriter)
    {
        return tr("%1 and %2 would both write the same channel.")
            .arg(getTrackName(error.Sequence.TrackId), getTrackName(error.Sequence.OtherTrackId));
    }
    if (error.Status == Status::Limit)
    {
        return tr("That time is outside the range a sequence can store.");
    }
    return GetSequenceFieldError(error);
}

bool WorldSequenceTimeline::applyEdit(const QString& name,
                                      const SequenceDocumentSession::Edit& edit,
                                      const QList<Repair>& repairs)
{
    sequence::SequenceContentError error;
    if (mSession.HasSequence() == false || mCanEdit == false)
    {
        return false;
    }
    if (mSession.TryEdit(name, edit, error) == false)
    {
        showProblem(describeError(error), repairs);
        return false;
    }
    clearProblem();
    return true;
}

bool WorldSequenceTimeline::tryMakeObjectBinding(const QString& entity, sequence::SequenceBindingRecord& outBinding)
{
    sequence::SequenceBindingRecord binding;
    const QByteArray key = entity.toUtf8();
    const QByteArray label = mWorldOrNull->GetQualifiedEntityName(entity).toUtf8().left(sequence::MAX_LABEL_BYTES);
    // The label only helps to recognise a missing target later, so an unusable one is left out.
    static_cast<void>(binding.Label.Set({label.constData(), static_cast<usize>(label.size())}));
    const bool hasUuids = mWorldOrNull->HasUuidRecords();
    binding.Kind = hasUuids == true ? sequencer::SequenceBindingKind::WorldObject
                                    : sequencer::SequenceBindingKind::LegacyWorldObject;
    const bool isValid = hasUuids == true ? TryMakeSequenceObjectId(entity, binding.Object)
                                          : binding.LegacyKey.Set({key.constData(), static_cast<usize>(key.size())});
    if (isValid == false)
    {
        showProblem(tr("Choose an entity with a valid World identity."));
        return false;
    }
    outBinding = binding;
    return true;
}

bool WorldSequenceTimeline::setObjectKeys(const QString& entity,
                                          const QList<sequence::SequenceKey>& keys,
                                          const QString& name)
{
    sequence::SequenceBindingRecord binding;
    uint64 bindingId = findBinding(entity);
    const bool isNew = bindingId == 0;
    if (isNew == true && tryMakeObjectBinding(entity, binding) == false)
    {
        return false;
    }
    bindingId = isNew == true ? sequence::GetNextSequenceId(mSession.GetDocument()) : bindingId;
    binding.BindingId = bindingId;
    const sequence::SequenceDocument& document = mSession.GetDocument();
    for (const sequence::SequenceKey& key : keys)
    {
        const usize index = FindChannelTrack(document, bindingId, key.Channel);
        if (index < document.Tracks.GetSize() && document.Tracks[index].IsEnabled == false)
        {
            // A key on a muted track would seem to do nothing.
            const uint64 trackId = document.Tracks[index].TrackId;
            showProblem(tr("%1 is muted, so a new key would not show.").arg(getTrackName(trackId)),
                        {{tr("Unmute and Set Key"), [this, entity, keys, name, trackId]() {
                              setTrackEnabled(trackId, true);
                              static_cast<void>(setObjectKeys(entity, keys, name));
                          }}});
            return false;
        }
    }
    const bool isSet =
        applyEdit(name, [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
            Status status =
                isNew == true ? sequence::TryAddSequenceBinding(binding, inoutDocument, outError) : Status::Success;
            for (const sequence::SequenceKey& key : keys)
            {
                status = status == Status::Success ? TrySetChannelKey(bindingId, key, inoutDocument, outError) : status;
            }
            return status;
        });
    if (isSet == true && keys.isEmpty() == false)
    {
        const uint64 trackId = findTrack(bindingId, keys.last().Channel);
        mRows->SetSelection({ .Kind = SequenceItemKind::Key, .Id = trackId, .Tick = keys.last().Tick });
        refreshKeyEditor();
        // An unchanged document sends no signal, but the staged pose is committed all the same.
        mStagedPlacement = {};
        samplePreview();
        refreshControls();
    }
    return isSet;
}

void WorldSequenceTimeline::setKey()
{
    if (mIsPreviewing == false || canBindSelection() == false)
    {
        showStatus(tr("Select an entity with a transform, then set a key."));
        return;
    }
    setPlaying(false);
    const QJsonObject placement = mViewportOrNull->GetObjectInteraction().GetCurrentPlacement();
    QList<sequence::SequenceKey> keys;
    for (const sequencer::SequenceChannel channel : {sequencer::SequenceChannel::Translation,
                                                     sequencer::SequenceChannel::Scale,
                                                     sequencer::SequenceChannel::Rotation})
    {
        const QString member = GetPlacementKey(channel);
        // A staged pose keys what it changed; otherwise the chosen channel keys the visible pose.
        if (mStagedPlacement.isEmpty() == false && placement.value(member) != mSampledPlacement.value(member))
        {
            keys.append(MakePlacementKey(channel, placement, mPlayheadTick));
        }
    }
    if (keys.isEmpty() == true)
    {
        const sequencer::SequenceChannel channel =
            static_cast<sequencer::SequenceChannel>(mChannel->currentData().toInt());
        if (channel == sequencer::SequenceChannel::Visibility)
        {
            keys.append(
            {
                .Tick = mPlayheadTick,
                .Channel = channel,
                .Interpolation = sequencer::SequenceInterpolation::Step,
                .IsVisible = mChannel->currentIndex() != mChannel->count() - 1,
            });
        }
        else
        {
            keys.append(MakePlacementKey(channel, placement, mPlayheadTick));
        }
    }
    if (setObjectKeys(mSelected, keys, tr("Key")) == true &&
        keys.last().Channel == sequencer::SequenceChannel::Rotation)
    {
        offerMiddleKey(findTrack(findBinding(mSelected), sequencer::SequenceChannel::Rotation),
                       placement.value("rotation"_L1).toArray());
    }
}

void WorldSequenceTimeline::offerMiddleKey(uint64 trackId, const QJsonArray& degrees)
{
    // The 270 degree example follows Hanson, Quaternion Applications, part I (SIGGRAPH Asia 2012 course), which
    // issue #1189 adapts: a quaternion pair blends along its shorter arc, so a longer turn needs a key on the way.
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize trackIndex = sequence::FindSequenceTrack(document, trackId);
    if (trackIndex >= document.Tracks.GetSize())
    {
        return;
    }
    const usize keyIndex = sequence::FindSequenceKey(document, trackIndex, mPlayheadTick);
    sequence::SequenceKey previous;
    if (keyIndex == 0 || sequence::TryGetSequenceKey(document, trackIndex, keyIndex - 1, previous) == false)
    {
        return;
    }
    const QJsonArray start = WorldDocument::MakeGizmoDegrees(previous.Rotation);
    QJsonArray middle;
    float64 largest = 0;
    for (qsizetype axis = 0; axis < AXIS_COUNT; ++axis)
    {
        const float64 turn = degrees.at(axis).toDouble() - start.at(axis).toDouble();
        largest = math::Max(largest, math::Abs(turn));
        middle.append(start.at(axis).toDouble() + turn / 2);
    }
    const uint64 halfway = previous.Tick + (mPlayheadTick - previous.Tick) / 2;
    const uint64 snapped = SnapSequenceFrame(halfway, document.TicksPerSecond, mUnit);
    const uint64 tick = snapped > previous.Tick ? snapped : halfway;
    if (largest < HALF_TURN_DEGREES || tick <= previous.Tick)
    {
        return;
    }
    const sequence::SequenceKey key
    {
        .Tick = tick,
        .Channel = sequencer::SequenceChannel::Rotation,
        .Rotation = WorldDocument::MakeScenePlacementRotation(middle),
    };
    showProblem(
        tr("The keys at %1 and %2 are %3° apart, and a blend always turns the shorter way. "
           "Add a key between them to turn the full angle.")
            .arg(formatTime(previous.Tick), formatTime(mPlayheadTick), FormatFloat32(static_cast<float32>(largest))),
        {{tr("Add Middle Key at %1").arg(formatTime(tick)), [this, trackId, key]() {
              applyEdit(
                  tr("Middle Key"),
                  [trackId, key](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TrySetSequenceKey(trackId, key, inoutDocument, outError);
                  });
          }}});
}

void WorldSequenceTimeline::keyWorldPosition()
{
    if (mIsPreviewing == false || canBindSelection() == false)
    {
        return;
    }
    setPlaying(false);
    const uint64 tick = mPlayheadTick;
    const QString entity = mSelected;
    const math::Affine3 parentToWorld = mSampledParentToWorld;
    const QJsonObject placement = mViewportOrNull->GetObjectInteraction().GetCurrentPlacement();
    const math::Vector3 positionWorld =
        math::TransformPoint(parentToWorld, ReadVector(placement.value("position"_L1).toArray()));
    bool isAccepted = false;
    const QString text = QInputDialog::getText(
        this,
        tr("Key World Position"),
        tr("World position of %1 at %2, in metres").arg(mWorldOrNull->GetQualifiedEntityName(entity), formatTime(tick)),
        QLineEdit::Normal,
        QStringLiteral("%1, %2, %3")
            .arg(FormatFloat32(positionWorld.X), FormatFloat32(positionWorld.Y), FormatFloat32(positionWorld.Z)),
        &isAccepted);
    math::Vector3d typed;
    math::Affine3 worldToParent;
    if (isAccepted == false || entity != mSelected || tick != mPlayheadTick)
    {
        return;
    }
    if (TryParseSequenceVector(text, typed) == false)
    {
        showProblem(tr("Enter a position as three distances in metres, such as 1, 0, -2.5."),
                    {{tr("Enter Again"), [this]() { keyWorldPosition(); }}});
        return;
    }
    if (math::TryInverse(parentToWorld, worldToParent) != math::MathStatus::Success)
    {
        showProblem(tr("The parent has no size at %1, so no position under it reaches that point. "
                       "Give the parent a nonzero scale.")
                        .arg(formatTime(tick)));
        return;
    }
    // The parent moves, so its pose at this exact tick decides the local value.
    const sequence::SequenceKey key
    {
        .Tick = tick,
        .Channel = sequencer::SequenceChannel::Translation,
        .Vector = math::TransformPoint(
            worldToParent,
            {static_cast<float32>(typed.X), static_cast<float32>(typed.Y), static_cast<float32>(typed.Z)}),
    };
    static_cast<void>(setObjectKeys(entity, {key}, tr("World Position Key")));
}

void WorldSequenceTimeline::applyPose()
{
    if (mIsPreviewing == false || canBindSelection() == false)
    {
        return;
    }
    const QString entity = mSelected;
    const QJsonObject placement = mViewportOrNull->GetObjectInteraction().GetCurrentPlacement();
    StopPreview();
    showStatus(tr("Applied the pose to the World as its own edit. Undo it in the World."));
    Q_EMIT ApplyPoseRequested(entity, placement);
}

void WorldSequenceTimeline::addCamera()
{
    if (mPreviewOrNull.isNull() == true)
    {
        return;
    }
    const sequence::SequenceDocument& document = mSession.GetDocument();
    int count = 1;
    for (const sequence::SequenceBindingRecord& existing : document.Bindings)
    {
        count += existing.Kind == sequencer::SequenceBindingKind::SequenceCamera ? 1 : 0;
    }
    sequence::SequenceBindingRecord binding;
    binding.BindingId = sequence::GetNextSequenceId(document);
    binding.Kind = sequencer::SequenceBindingKind::SequenceCamera;
    binding.Camera = mPreviewOrNull->GetVisibleCameraSample();
    // A view through a physical camera carries its resolved optics; a new camera starts with the lens alone.
    binding.Camera.Optics = {};
    const QByteArray label = tr("Camera %1").arg(count).toUtf8();
    static_cast<void>(binding.Label.Set({label.constData(), static_cast<usize>(label.size())}));
    if (applyEdit(tr("Add Camera"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryAddSequenceBinding(binding, inoutDocument, outError);
                  }) == true)
    {
        mRows->SetSelection({ .Kind = SequenceItemKind::Binding, .Id = binding.BindingId });
        refreshKeyEditor();
        refreshControls();
    }
}

void WorldSequenceTimeline::setCameraKey()
{
    const uint64 camera = getActiveCamera();
    if (camera == 0 || mPreviewOrNull.isNull() == true)
    {
        showProblem(tr("This sequence has no camera to key."),
                    {{tr("Add Camera from View"), [this]() { addCamera(); }}});
        return;
    }
    setPlaying(false);
    const gameplay::camera::CameraSample sample = mPreviewOrNull->GetVisibleCameraSample();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize bindingIndex = sequence::FindSequenceBinding(document, camera);
    const bool isPhysical =
        bindingIndex < document.Bindings.GetSize() && document.Bindings[bindingIndex].HasPhysicalSettings == true;
    QList<sequence::SequenceKey> keys{
        {
            .Tick = mPlayheadTick,
            .Channel = sequencer::SequenceChannel::CameraPosition,
            .PositionWorld = sample.Pose.Position,
        },
        {
            .Tick = mPlayheadTick,
            .Channel = sequencer::SequenceChannel::CameraRotation,
            .Rotation = sample.Pose.Orientation,
        },
    };
    if (isPhysical == false)
    {
        // Physical settings and their own tracks define the lens instead.
        keys.append({ .Tick = mPlayheadTick, .Channel = sequencer::SequenceChannel::CameraLens, .Lens = sample.Lens });
    }
    if (applyEdit(tr("Camera Key"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      Status status = Status::Success;
                      for (const sequence::SequenceKey& key : keys)
                      {
                          status = status == Status::Success ? TrySetChannelKey(camera, key, inoutDocument, outError)
                                                             : status;
                      }
                      return status;
                  }) == true)
    {
        const uint64 trackId = findTrack(camera, sequencer::SequenceChannel::CameraPosition);
        mRows->SetSelection({ .Kind = SequenceItemKind::Key, .Id = trackId, .Tick = mPlayheadTick });
        refreshKeyEditor();
        refreshControls();
    }
}

void WorldSequenceTimeline::cutToCamera()
{
    const uint64 camera = getActiveCamera();
    const uint64 tick = mPlayheadTick;
    if (camera == 0)
    {
        showProblem(tr("This sequence has no camera to cut to."),
                    {{tr("Add Camera from View"), [this]() { addCamera(); }}});
        return;
    }
    for (const sequencer::SequenceCameraInterval& interval : mSession.GetDocument().CameraSelection)
    {
        if (tick >= interval.StartTick && tick < interval.EndTick && interval.CameraBindingId == camera)
        {
            showProblem(tr("%1 is already shown at %2. Select another camera's row to cut to it.")
                            .arg(getBindingName(camera), formatTime(tick)));
            return;
        }
    }
    if (applyEdit(tr("Camera Cut"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TrySetSequenceCameraCut(tick, camera, inoutDocument, outError);
                  }) == true)
    {
        mRows->SetSelection({ .Kind = SequenceItemKind::CameraCut, .Tick = tick });
        refreshKeyEditor();
        refreshControls();
    }
}

void WorldSequenceTimeline::deleteSelection()
{
    const SequenceItem item = mRows->GetSelection();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    if (item.Kind == SequenceItemKind::CameraCut)
    {
        if (item.Tick == document.PlaybackStartTick)
        {
            showProblem(tr("The first camera has no cut to delete. Cut to another camera at %1 to replace it.")
                            .arg(formatTime(item.Tick)));
            return;
        }
        applyEdit(tr("Delete Cut"),
                  [item](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryRemoveSequenceCameraCut(item.Tick, inoutDocument, outError);
                  });
    }
    else if (item.Kind == SequenceItemKind::Binding)
    {
        for (const sequencer::SequenceCameraInterval& interval : document.CameraSelection)
        {
            if (interval.CameraBindingId == item.Id && document.CameraSelection.GetSize() > 1)
            {
                showProblem(tr("A cut still shows %1 at %2. Delete that cut, or cut to another camera there, first.")
                                .arg(getBindingName(item.Id), formatTime(interval.StartTick)));
                return;
            }
        }
        applyEdit(tr("Delete Binding"),
                  [item](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryRemoveSequenceBinding(item.Id, inoutDocument, outError);
                  });
    }
    else if (item.Kind == SequenceItemKind::Track || item.Kind == SequenceItemKind::Key)
    {
        const usize trackIndex = sequence::FindSequenceTrack(document, item.Id);
        // A track cannot be empty, so its last key takes the track with it.
        const bool isWholeTrack = item.Kind == SequenceItemKind::Track ||
                                  (trackIndex < document.Tracks.GetSize() && document.Tracks[trackIndex].KeyCount == 1);
        applyEdit(
            isWholeTrack == true ? tr("Delete Track") : tr("Delete Key"),
            [item, isWholeTrack](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                return isWholeTrack == true
                           ? sequence::TryRemoveSequenceTrack(item.Id, inoutDocument, outError)
                           : sequence::TryRemoveSequenceKey({item.Id, item.Tick}, inoutDocument, outError);
            });
    }
}

bool WorldSequenceTimeline::confirmChange(const QString& title, // NOLINT(bugprone-easily-swappable-parameters)
                                          const QString& question,
                                          const QString& details,
                                          const QString& action)
{
    QMessageBox dialog(QMessageBox::Question, title, {}, QMessageBox::Cancel, this);
    dialog.setTextFormat(Qt::PlainText);
    dialog.setText(question);
    dialog.setInformativeText(details);
    const QPushButton* accept = dialog.addButton(action, QMessageBox::AcceptRole);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.exec();
    return dialog.clickedButton() == accept;
}

WorldSequenceTimeline::Repair WorldSequenceTimeline::makeRemoveBindingRepair(uint64 bindingId)
{
    const auto remove = [this, bindingId]() {
        applyEdit(tr("Remove Binding"),
                  [bindingId](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryRemoveSequenceBinding(bindingId, inoutDocument, outError);
                  });
    };
    const auto confirm = [this, bindingId]() {
        QStringList tracks;
        for (const sequence::SequenceTrackRecord& track : mSession.GetDocument().Tracks)
        {
            if (track.BindingId == bindingId)
            {
                const QString keys = track.KeyCount == 1 ? tr("1 key") : tr("%1 keys").arg(track.KeyCount);
                tracks.append(tr("%1 (%2)").arg(GetSequenceTrackName(track), keys));
            }
        }
        return confirmChange(tr("Remove Tracks"),
                             tr("Remove %1 from this sequence?").arg(getBindingName(bindingId)),
                             tr("These tracks and their keys are deleted:\n%1").arg(tracks.join('\n'_L1)),
                             tr("Remove Tracks"));
    };
    return {tr("Remove Its Tracks"), remove, confirm};
}

void WorldSequenceTimeline::moveItem(const SequenceItem& item, uint64 destination)
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    SequenceItem moved = item;
    moved.Tick = destination;
    bool isMoved = false;
    if (item.Kind == SequenceItemKind::CameraCut)
    {
        uint64 previous = 0;
        uint64 next = 0;
        uint64 camera = 0;
        for (usize index = 1; index < document.CameraSelection.GetSize(); ++index)
        {
            if (document.CameraSelection[index].StartTick == item.Tick)
            {
                previous = document.CameraSelection[index - 1].StartTick;
                next = document.CameraSelection[index].EndTick;
                camera = document.CameraSelection[index].CameraBindingId;
            }
        }
        if (camera == 0)
        {
            showProblem(tr("The first camera always starts the sequence. Change the playback range to move it."));
            return;
        }
        if (destination <= previous || destination >= next)
        {
            showProblem(tr("This cut can move only between %1 and %2, where its neighbours are.")
                            .arg(formatTime(previous), formatTime(next)));
            return;
        }
        isMoved = applyEdit(tr("Move Cut"),
                            [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                                return TryMoveCameraCut(item.Tick, destination, camera, inoutDocument, outError);
                            });
    }
    else if (item.Kind == SequenceItemKind::Key)
    {
        sequence::SequenceKey occupant;
        if (destination != item.Tick && TryGetKeyAt(document, item.Id, destination, occupant) == true)
        {
            uint64 free = destination;
            while (TryGetKeyAt(document, item.Id, free, occupant) == true)
            {
                const uint64 following = StepSequenceFrame(free, document.TicksPerSecond, mUnit, true);
                free = following > free ? following : free + 1;
            }
            const Repair replace{
                tr("Replace That Key"),
                [this, item, destination, moved]() {
                    if (applyEdit(
                            tr("Replace Key"),
                            [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                                const Status status =
                                    sequence::TryRemoveSequenceKey({item.Id, destination}, inoutDocument, outError);
                                return status == Status::Success ? sequence::TryMoveSequenceKey({item.Id, item.Tick},
                                                                                                destination,
                                                                                                inoutDocument,
                                                                                                outError)
                                                                 : status;
                            }) == true)
                    {
                        mRows->SetSelection(moved);
                        refreshKeyEditor();
                    }
                },
                [this, item, destination]() {
                    return confirmChange(tr("Replace Key"),
                                         tr("Replace a key of %1?").arg(getTrackName(item.Id)),
                                         tr("The key at %1 is deleted, and the key at %2 takes its place.")
                                             .arg(formatTime(destination), formatTime(item.Tick)),
                                         tr("Replace Key"));
                }};
            const Repair shift{tr("Move to %1").arg(formatTime(free)), [this, item, free]() { moveItem(item, free); }};
            showProblem(tr("%1 already has a key at %2.").arg(getTrackName(item.Id), formatTime(destination)),
                        {shift, replace});
            return;
        }
        isMoved = applyEdit(
            tr("Move Key"),
            [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                return sequence::TryMoveSequenceKey({item.Id, item.Tick}, destination, inoutDocument, outError);
            });
    }
    if (isMoved == true)
    {
        mRows->SetSelection(moved);
        refreshKeyEditor();
        refreshControls();
        refreshPresentation();
    }
}

void WorldSequenceTimeline::shiftTrack()
{
    askShift(false);
}

void WorldSequenceTimeline::shiftFromKey()
{
    askShift(true);
}

void WorldSequenceTimeline::askShift(bool isFromKey)
{
    const SequenceItem item = mRows->GetSelection();
    const bool isKey = item.Kind == SequenceItemKind::Key;
    if (isKey == false && (item.Kind != SequenceItemKind::Track || isFromKey == true))
    {
        showProblem(isFromKey == true ? tr("Select the first key to shift.") : tr("Select the track to shift."));
        return;
    }
    const uint64 first = isFromKey == true ? item.Tick : 0;
    bool isAccepted = false;
    const QString text = QInputDialog::getText(
        this,
        tr("Shift Keys"),
        isFromKey == true ? tr("Shift the keys of %1 from %2 by a time such as 0.5 s or -12 f")
                                .arg(getTrackName(item.Id), formatTime(first))
                          : tr("Shift every key of %1 by a time such as 0.5 s or -12 f").arg(getTrackName(item.Id)),
        QLineEdit::Normal,
        {},
        &isAccepted);
    if (isAccepted == false)
    {
        return;
    }
    SequenceTimeText offset;
    const Repair again{tr("Enter Again"), [this, isFromKey]() { askShift(isFromKey); }};
    const uint32 ticksPerSecond = mSession.GetDocument().TicksPerSecond;
    if (TryParseSequenceTime(text, ticksPerSecond, mUnit, offset) != SequenceTimeParse::Exact ||
        offset.Tick > static_cast<uint64>(std::numeric_limits<int64>::max()))
    {
        showProblem(tr("%1 is not a time that lands on a whole tick.").arg(text), {again});
        return;
    }
    const int64 ticks = offset.IsNegative == true ? -static_cast<int64>(offset.Tick) : static_cast<int64>(offset.Tick);
    if (applyEdit(tr("Shift Keys"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryShiftSequenceKeys(item.Id, first, LAST_TICK, ticks, inoutDocument, outError);
                  },
                  {again}) == true &&
        isKey == true)
    {
        SequenceItem moved = item;
        moved.Tick = static_cast<uint64>(static_cast<int64>(item.Tick) + ticks);
        mRows->SetSelection(moved);
        refreshKeyEditor();
    }
}

void WorldSequenceTimeline::toggleTrack()
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize trackIndex = sequence::FindSequenceTrack(document, mRows->GetSelection().Id);
    if (trackIndex < document.Tracks.GetSize())
    {
        setTrackEnabled(document.Tracks[trackIndex].TrackId, document.Tracks[trackIndex].IsEnabled == false);
    }
}

void WorldSequenceTimeline::setTrackEnabled(uint64 trackId, bool isEnabled)
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize trackIndex = sequence::FindSequenceTrack(document, trackId);
    QList<Repair> repairs;
    for (const sequence::SequenceTrackRecord& other : document.Tracks)
    {
        if (isEnabled == true && trackIndex < document.Tracks.GetSize() && other.IsEnabled == true &&
            other.TrackId != trackId && other.BindingId == document.Tracks[trackIndex].BindingId &&
            other.Channel == document.Tracks[trackIndex].Channel)
        {
            const uint64 otherId = other.TrackId;
            repairs.append(
                {tr("Mute %1 Instead").arg(getTrackName(otherId)), [this, trackId, otherId]() {
                     applyEdit(
                         tr("Switch Track"),
                         [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                             const Status status =
                                 sequence::TrySetSequenceTrackEnabled(otherId, false, inoutDocument, outError);
                             return status == Status::Success
                                        ? sequence::TrySetSequenceTrackEnabled(trackId, true, inoutDocument, outError)
                                        : status;
                         });
                 }});
        }
    }
    applyEdit(
        isEnabled == true ? tr("Unmute Track") : tr("Mute Track"),
        [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
            return sequence::TrySetSequenceTrackEnabled(trackId, isEnabled, inoutDocument, outError);
        },
        repairs);
}

void WorldSequenceTimeline::duplicateTrack()
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize sourceIndex = sequence::FindSequenceTrack(document, mRows->GetSelection().Id);
    if (sourceIndex >= document.Tracks.GetSize())
    {
        showProblem(tr("Select the track to duplicate."));
        return;
    }
    sequence::SequenceTrackRecord track = document.Tracks[sourceIndex];
    int take = 2;
    for (const sequence::SequenceTrackRecord& other : document.Tracks)
    {
        take += other.TrackId != track.TrackId && other.BindingId == track.BindingId && other.Channel == track.Channel
                    ? 1
                    : 0;
    }
    const QByteArray label = tr("Take %1").arg(take).toUtf8();
    static_cast<void>(track.Label.Set({label.constData(), static_cast<usize>(label.size())}));
    track.TrackId = sequence::GetNextSequenceId(document);
    track.IsEnabled = false;
    if (applyEdit(tr("Duplicate Track"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      Status status = Status::Success;
                      const usize keyCount = inoutDocument.Tracks[sourceIndex].KeyCount;
                      for (usize index = 0; index < keyCount && status == Status::Success; ++index)
                      {
                          sequence::SequenceKey key;
                          static_cast<void>(sequence::TryGetSequenceKey(inoutDocument, sourceIndex, index, key));
                          status = index == 0
                                       ? sequence::TryAddSequenceTrack(track, key, inoutDocument, outError)
                                       : sequence::TrySetSequenceKey(track.TrackId, key, inoutDocument, outError);
                      }
                      return status;
                  }) == true)
    {
        mRows->SetSelection({ .Kind = SequenceItemKind::Track, .Id = track.TrackId });
        refreshKeyEditor();
        refreshControls();
    }
}

void WorldSequenceTimeline::moveTrackUp()
{
    moveTrack(true);
}

void WorldSequenceTimeline::moveTrackDown()
{
    moveTrack(false);
}

void WorldSequenceTimeline::moveTrack(bool isUp)
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const usize count = document.Tracks.GetSize();
    const usize index = sequence::FindSequenceTrack(document, mRows->GetSelection().Id);
    usize destination = count;
    for (usize other = 0; other < count && index < count; ++other)
    {
        const bool isBefore = other < index;
        if (other == index || document.Tracks[other].BindingId != document.Tracks[index].BindingId || isBefore != isUp)
        {
            continue;
        }
        // The nearest neighbour in the same group: the last one before, or the first one after.
        destination = isUp == true || destination == count ? other : destination;
    }
    if (destination < count)
    {
        const uint64 trackId = document.Tracks[index].TrackId;
        applyEdit(tr("Reorder Track"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TryReorderSequenceTrack(trackId, destination, inoutDocument, outError);
                  });
    }
}

void WorldSequenceTimeline::rebindSelection()
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    const SequenceItem& item = mRows->GetSelection();
    const usize trackIndex = sequence::FindSequenceTrack(document, item.Id);
    const uint64 bindingId = item.Kind != SequenceItemKind::Binding && trackIndex < document.Tracks.GetSize()
                                 ? document.Tracks[trackIndex].BindingId
                                 : item.Id;
    sequence::SequenceBindingRecord target;
    if (canBindSelection() == false || tryMakeObjectBinding(mSelected, target) == false)
    {
        return;
    }
    if (const uint64 existing = findBinding(mSelected); existing != 0 && existing != bindingId)
    {
        showProblem(tr("%1 already has tracks in this sequence. Select an entity without tracks.")
                        .arg(getBindingName(existing)));
        return;
    }
    applyEdit(tr("Rebind"), [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
        return sequence::TryRetargetSequenceBinding(bindingId, target, inoutDocument, outError);
    });
}

void WorldSequenceTimeline::focusKeyEditor()
{
    if (mKeyEditor->isEnabled() == true)
    {
        mKeyTime->setFocus(Qt::OtherFocusReason);
        mKeyTime->selectAll();
    }
}

void WorldSequenceTimeline::applyKeyTime()
{
    const SequenceItem item = mRows->GetSelection();
    const uint32 ticksPerSecond = mSession.GetDocument().TicksPerSecond;
    if (mKeyTime->text() == formatTime(item.Tick))
    {
        return;
    }
    SequenceTimeText time;
    const SequenceTimeParse parsed = TryParseSequenceTime(mKeyTime->text(), ticksPerSecond, mUnit, time);
    if (parsed == SequenceTimeParse::Invalid || time.IsNegative == true)
    {
        showProblem(tr("Enter a time from zero on, such as 1.5 s, 36 f or 1000 t."));
        return;
    }
    if (parsed == SequenceTimeParse::BetweenTicks)
    {
        showProblem(tr("That time falls between two ticks of this sequence's timebase."),
                    {{tr("Use Tick %1").arg(time.Tick), [this, item, time]() { moveItem(item, time.Tick); }}});
        return;
    }
    moveItem(item, time.Tick);
}

void WorldSequenceTimeline::applyKeyValue()
{
    const SequenceItem item = mRows->GetSelection();
    sequence::SequenceKey key;
    if (tryGetSelectedKey(key) == false || mKeyValue->text() == FormatSequenceValue(key))
    {
        return;
    }
    const QString text = mKeyValue->text();
    QString error;
    if (TryParseSequenceValue(text, key, error) == false)
    {
        showProblem(error);
        return;
    }
    if (applyEdit(tr("Edit Key"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TrySetSequenceKey(item.Id, key, inoutDocument, outError);
                  }) == true)
    {
        math::Vector3d degrees;
        if (key.Channel == sequencer::SequenceChannel::Rotation && item.Tick == mPlayheadTick &&
            TryParseSequenceVector(text, degrees) == true)
        {
            offerMiddleKey(item.Id, {degrees.X, degrees.Y, degrees.Z});
        }
    }
}

void WorldSequenceTimeline::applyKeyBlend()
{
    const SequenceItem item = mRows->GetSelection();
    sequence::SequenceKey key;
    if (tryGetSelectedKey(key) == true)
    {
        key.Interpolation = static_cast<sequencer::SequenceInterpolation>(mKeyBlend->currentData().toInt());
        applyEdit(tr("Change Blend"),
                  [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                      return sequence::TrySetSequenceKey(item.Id, key, inoutDocument, outError);
                  });
    }
}

void WorldSequenceTimeline::askPlaybackRange()
{
    const sequence::SequenceDocument& document = mSession.GetDocument();
    bool isAccepted = false;
    const QString text = QInputDialog::getText(this,
                                               tr("Playback Range"),
                                               tr("Start and exclusive end, such as 0 s to 2 s"),
                                               QLineEdit::Normal,
                                               tr("%1 to %2")
                                                   .arg(QString::number(document.PlaybackStartTick) + " t"_L1,
                                                        QString::number(document.PlaybackEndTick) + " t"_L1),
                                               &isAccepted);
    if (isAccepted == false)
    {
        return;
    }
    const Repair again{tr("Enter Again"), [this]() { askPlaybackRange(); }};
    const QStringList parts = text.split(tr("to"));
    SequenceTimeText start;
    SequenceTimeText end;
    if (parts.size() != 2 ||
        TryParseSequenceTime(parts.at(0), document.TicksPerSecond, mUnit, start) != SequenceTimeParse::Exact ||
        TryParseSequenceTime(parts.at(1), document.TicksPerSecond, mUnit, end) != SequenceTimeParse::Exact ||
        start.IsNegative == true || end.IsNegative == true || end.Tick <= start.Tick)
    {
        showProblem(tr("Enter two times on whole ticks, the end after the start."), {again});
        return;
    }
    for (usize index = 1; index < document.CameraSelection.GetSize(); ++index)
    {
        const uint64 cut = document.CameraSelection[index].StartTick;
        if (cut <= start.Tick || cut >= end.Tick)
        {
            showProblem(
                tr("The camera cut at %1 would fall outside that range. Move or delete it first.").arg(formatTime(cut)),
                {again});
            return;
        }
    }
    applyEdit(tr("Playback Range"),
              [&](sequence::SequenceDocument& inoutDocument, sequence::SequenceContentError& outError) {
                  return sequence::TrySetSequencePlaybackRange(start.Tick, end.Tick, inoutDocument, outError);
              });
}

void WorldSequenceTimeline::convertTimebase(uint32 ticksPerSecond)
{
    if (ticksPerSecond == mSession.GetDocument().TicksPerSecond)
    {
        return;
    }
    QStringList moves;
    bool isRepairable = true;
    // Try on copies until every time lands, collecting what would have to move. Nothing is accepted here.
    const SequenceDocumentSession::Edit convert = [&](sequence::SequenceDocument& inoutDocument,
                                                      sequence::SequenceContentError& outError) {
        moves.clear();
        for (usize attempt = 0; attempt < MAX_TIMEBASE_REPAIRS; ++attempt)
        {
            sequence::SequenceTimebaseConflict conflict;
            const Status status =
                sequence::TryConvertSequenceTimebase(ticksPerSecond, inoutDocument, conflict, outError);
            if (status == Status::Success || (conflict.TrackId == 0 && conflict.Tick == conflict.NearestTick))
            {
                return status;
            }
            const uint32 oldRate = inoutDocument.TicksPerSecond;
            const SequenceTimeUnit ticks{ .Kind = SequenceTimeUnitKind::Ticks };
            const auto describe = [&](const QString& name) {
                moves.append(tr("%1: %2 to %3")
                                 .arg(name,
                                      FormatSequenceTime(conflict.Tick, oldRate, ticks),
                                      FormatSequenceTime(conflict.NearestTick, oldRate, ticks)));
            };
            Status moved = Status::Malformed;
            if (conflict.TrackId != 0)
            {
                describe(getTrackName(conflict.TrackId));
                moved = sequence::TryMoveSequenceKey({conflict.TrackId, conflict.Tick},
                                                     conflict.NearestTick,
                                                     inoutDocument,
                                                     outError);
            }
            else if (conflict.Tick == inoutDocument.PlaybackStartTick)
            {
                describe(tr("Range start"));
                moved = sequence::TrySetSequencePlaybackRange(conflict.NearestTick,
                                                              inoutDocument.PlaybackEndTick,
                                                              inoutDocument,
                                                              outError);
            }
            else if (conflict.Tick == inoutDocument.PlaybackEndTick)
            {
                describe(tr("Range end"));
                moved = sequence::TrySetSequencePlaybackRange(inoutDocument.PlaybackStartTick,
                                                              conflict.NearestTick,
                                                              inoutDocument,
                                                              outError);
            }
            else
            {
                describe(tr("Camera cut"));
                for (const sequencer::SequenceCameraInterval& interval : inoutDocument.CameraSelection)
                {
                    if (interval.StartTick == conflict.Tick)
                    {
                        moved = TryMoveCameraCut(conflict.Tick,
                                                 conflict.NearestTick,
                                                 interval.CameraBindingId,
                                                 inoutDocument,
                                                 outError);
                        break;
                    }
                }
            }
            if (moved != Status::Success)
            {
                isRepairable = false;
                return moved;
            }
        }
        isRepairable = false;
        return Status::Limit;
    };
    // The first pass decides whether the conversion is exact, by refusing as soon as a time had to move.
    sequence::SequenceContentError error;
    const auto convertExactly = [&](sequence::SequenceDocument& inoutDocument,
                                    sequence::SequenceContentError& outError) {
        const Status status = convert(inoutDocument, outError);
        return status == Status::Success && moves.isEmpty() == false ? Status::InvalidSequence : status;
    };
    if (mSession.TryEdit(tr("Convert Timebase"), convertExactly, error) == true)
    {
        clearProblem();
        return;
    }
    if (isRepairable == false || moves.isEmpty() == true)
    {
        showProblem(moves.isEmpty() == true
                        ? describeError(error)
                        : tr("%1 cannot move to the new timebase without meeting another key or cut. Move it first.")
                              .arg(moves.last()));
        return;
    }
    const QStringList listed = moves.first(math::Min(static_cast<qsizetype>(MAX_LISTED_CONFLICTS), moves.size()));
    if (confirmChange(
            tr("Convert Timebase"),
            tr("Some times do not land on a whole tick at %1 ticks per second.").arg(ticksPerSecond),
            tr("Move each to the nearest time that does, then convert:\n%1%2")
                .arg(listed.join('\n'_L1),
                     moves.size() > listed.size() ? tr("\nand %1 more").arg(moves.size() - listed.size()) : QString()),
            tr("Adjust and Convert")) == true)
    {
        applyEdit(tr("Convert Timebase"), convert);
    }
}

void WorldSequenceTimeline::askTimebase()
{
    bool isAccepted = false;
    const int ticksPerSecond = QInputDialog::getInt(this,
                                                    tr("Convert Timebase"),
                                                    tr("Ticks per second"),
                                                    static_cast<int>(mSession.GetDocument().TicksPerSecond),
                                                    1,
                                                    std::numeric_limits<int>::max(),
                                                    1,
                                                    &isAccepted);
    if (isAccepted == true)
    {
        convertTimebase(static_cast<uint32>(ticksPerSecond));
    }
}

void WorldSequenceTimeline::setUnit(const SequenceTimeUnit& unit)
{
    mUnit = unit;
    mRows->SetUnit(unit);
    mEditedItem = {};
    refreshKeyEditor();
    refreshScrubber();
    refreshPresentation();
}

void WorldSequenceTimeline::fillKeyMenu(QMenu& inoutMenu)
{
    inoutMenu.addActions(mEditActions);
    inoutMenu.addSeparator();
    QAction* generate = inoutMenu.addAction(tr("Generate editable keys…"), this, &WorldSequenceTimeline::generateKeys);
    generate->setObjectName(QStringLiteral("worldSequenceGenerate"));
    generate->setEnabled(mCanEdit == true && mIsPreviewing == true);
    QAction* take = inoutMenu.addAction(tr("Import camera take…"), this, &WorldSequenceTimeline::chooseCameraTake);
    take->setObjectName(QStringLiteral("worldSequenceImportTake"));
    take->setEnabled(mCanEdit == true && mIsPreviewing == true);
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QAction* render = inoutMenu.addAction(tr("Render image sequence…"), this, &WorldSequenceTimeline::exportSequence);
    render->setObjectName(QStringLiteral("worldSequenceRender"));
    render->setEnabled(mIsPreviewing == true);
#endif
    fillAlignMenu(*inoutMenu.addMenu(tr("Align to Key")));
}

void WorldSequenceTimeline::fillAlignMenu(QMenu& inoutMenu)
{
    const SequenceItem item = mRows->GetSelection();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    inoutMenu.setEnabled(item.Kind == SequenceItemKind::Key && mCanEdit == true);
    for (usize trackIndex = 0; trackIndex < document.Tracks.GetSize() && inoutMenu.isEnabled() == true; ++trackIndex)
    {
        const sequence::SequenceTrackRecord& track = document.Tracks[trackIndex];
        if (track.TrackId == item.Id)
        {
            continue;
        }
        QMenu* keys = inoutMenu.addMenu(getTrackName(track.TrackId));
        // Long tracks list the keys that follow the first one near the selected time.
        usize first = 0;
        sequence::SequenceKey key;
        while (first + static_cast<usize>(MAX_MENU_KEYS) < track.KeyCount &&
               sequence::TryGetSequenceKey(document, trackIndex, first + static_cast<usize>(MAX_MENU_KEYS / 2), key) ==
                   true &&
               key.Tick < item.Tick)
        {
            ++first;
        }
        for (usize index = first; index < math::Min(track.KeyCount, first + static_cast<usize>(MAX_MENU_KEYS)); ++index)
        {
            if (sequence::TryGetSequenceKey(document, trackIndex, index, key) == true)
            {
                const uint64 tick = key.Tick;
                connect(keys->addAction(tr("Key %1 · %2").arg(index + 1).arg(formatTime(tick))),
                        &QAction::triggered,
                        this,
                        [this, item, tick]() { moveItem(item, tick); });
            }
        }
    }
}

void WorldSequenceTimeline::fillTimingMenu(QMenu& inoutMenu)
{
    const bool hasSequence = mSession.HasSequence();
    const sequence::SequenceDocument& document = mSession.GetDocument();
    inoutMenu.addActions(mSequenceActions.mid(TRANSPORT_ACTIONS));
    inoutMenu.addSeparator();
    QMenu* units = inoutMenu.addMenu(tr("Show Times As"));
    QActionGroup* group = new QActionGroup(units);
    for (const SequenceTimeUnit& unit : GetSequenceTimeUnits())
    {
        QAction* action = units->addAction(DescribeSequenceTimeUnit(unit));
        action->setCheckable(true);
        action->setChecked(DescribeSequenceTimeUnit(unit) == DescribeSequenceTimeUnit(mUnit));
        group->addAction(action);
        connect(action, &QAction::triggered, this, [this, unit]() { setUnit(unit); });
    }
    QAction* loop = inoutMenu.addAction(tr("Loop Playback"));
    loop->setObjectName(QStringLiteral("worldSequenceLoop"));
    loop->setCheckable(true);
    loop->setChecked(mIsLooping);
    connect(loop, &QAction::toggled, this, [this](bool isLooping) { mIsLooping = isLooping; });
    QAction* range = inoutMenu.addAction(tr("Playback Range…"));
    range->setEnabled(hasSequence == true && mCanEdit == true);
    connect(range, &QAction::triggered, this, &WorldSequenceTimeline::askPlaybackRange);
    QMenu* timebase = inoutMenu.addMenu(tr("Timebase: %1 ticks per second").arg(document.TicksPerSecond));
    timebase->setEnabled(hasSequence == true && mCanEdit == true);
    connect(
        timebase->addAction(tr("Convert to Flicks (%1, exact at every common rate)").arg(sequencer::FLICKS_PER_SECOND)),
        &QAction::triggered,
        this,
        [this]() { convertTimebase(sequencer::FLICKS_PER_SECOND); });
    connect(timebase->addAction(tr("Convert to %1").arg(AUDIO_TIMEBASE)), &QAction::triggered, this, [this]() {
        convertTimebase(AUDIO_TIMEBASE);
    });
    connect(timebase->addAction(tr("Convert To…")), &QAction::triggered, this, &WorldSequenceTimeline::askTimebase);
}

void WorldSequenceTimeline::StagePlacement(const QString& entity, const QJsonObject& placement)
{
    if (mIsPreviewing == false || entity != mSelected || canBindSelection() == false)
    {
        showStatus(tr("Select one entity with a transform before posing a key."));
        return;
    }
    mStagedPlacement = placement;
    mHasGesture = false;
    for (int index = 0; index < mChannel->count(); ++index)
    {
        const QString member =
            GetPlacementKey(static_cast<sequencer::SequenceChannel>(mChannel->itemData(index).toInt()));
        if (member.isEmpty() == false && placement.value(member) != mSampledPlacement.value(member))
        {
            mChannel->setCurrentIndex(index);
            break;
        }
    }
    samplePreview();
}

void WorldSequenceTimeline::UpdateGesture(const QString& entity, const QJsonObject& placement)
{
    if (mIsPreviewing == false || entity != mSelected || canBindSelection() == false)
    {
        return;
    }
    if (placement.isEmpty() == false)
    {
        // The drag poses the time under the playhead when it began, whatever the screen still shows.
        setPlaying(false);
        mHasGesture = true;
        showStagedPose(placement);
    }
    else if (mHasGesture == true)
    {
        mHasGesture = false;
        samplePreview();
    }
}
} // namespace ludus::editor
