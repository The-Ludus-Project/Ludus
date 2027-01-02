#include "internal/world_play_sequence.h"

#include "internal/builtin_world.h"
#include "internal/project_files.h"
#include "internal/render_scene.h"
#include "internal/world_document.h"

#include <ludus/content/scene_format/playable_world.h>
#include <ludus/content/sequence_content/sequence_content.h>

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSet>

namespace ludus::editor
{
namespace
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace sequence = content::sequence_content;
namespace sequencer = gameplay::sequencer;

QJsonArray EncodeFrame(const math::Affine3& frame)
{
    QJsonArray numbers;
    for (math::Vector3 column : frame.Columns)
    {
        numbers.append(static_cast<float64>(column.X));
        numbers.append(static_cast<float64>(column.Y));
        numbers.append(static_cast<float64>(column.Z));
    }
    numbers.append(static_cast<float64>(frame.Translation.X));
    numbers.append(static_cast<float64>(frame.Translation.Y));
    numbers.append(static_cast<float64>(frame.Translation.Z));
    return numbers;
}

bool HasRigidParentFrame(const math::Affine3& frame) noexcept
{
    if (math::IsFinite(frame) == false)
    {
        return false;
    }
    const auto widen = [](math::Vector3 value) noexcept {
        return math::Vector3d{static_cast<float64>(value.X),
                              static_cast<float64>(value.Y),
                              static_cast<float64>(value.Z)};
    };
    const math::Vector3d column0 = widen(frame.Columns[0]);
    const math::Vector3d column1 = widen(frame.Columns[1]);
    const math::Vector3d column2 = widen(frame.Columns[2]);
    const float64 lengthSquared0 = math::Dot(column0, column0);
    const float64 lengthSquared1 = math::Dot(column1, column1);
    const float64 lengthSquared2 = math::Dot(column2, column2);
    constexpr float64 FRAME_TOLERANCE = 1.0e-3;
    if (lengthSquared0 <= 0.0 || math::IsFinite(lengthSquared0) == false ||
        math::Abs(lengthSquared1 - lengthSquared0) > FRAME_TOLERANCE * lengthSquared0 ||
        math::Abs(lengthSquared2 - lengthSquared0) > FRAME_TOLERANCE * lengthSquared0)
    {
        return false;
    }
    return math::Abs(math::Dot(column0, column1)) <= FRAME_TOLERANCE * lengthSquared0 &&
           math::Abs(math::Dot(column1, column2)) <= FRAME_TOLERANCE * lengthSquared0 &&
           math::Abs(math::Dot(column2, column0)) <= FRAME_TOLERANCE * lengthSquared0;
}

bool TryParseUuid(const QString& text, identity::Uuid& outUuid)
{
    const QByteArray bytes = text.toLatin1();
    return identity::TryParseUuid(bytes.constData(),
                                  static_cast<usize>(bytes.size()),
                                  identity::UuidPolicy::RequireVersion4,
                                  outUuid) == identity::UuidStatus::Success;
}

/// Whether a clip holds only sequence cameras the player can show.
bool IsCameraClip(const sequence::SequenceDocument& clip) noexcept
{
    for (const sequence::SequenceBindingRecord& binding : clip.Bindings)
    {
        if (binding.Kind != sequencer::SequenceBindingKind::SequenceCamera ||
            binding.Camera.Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite)
        {
            return false;
        }
    }
    return clip.Bindings.IsEmpty() == false;
}

/// Read a clip with one rotation track of the entity or with cameras alone, saved for this World revision.
bool ResolveClip(const QByteArray& source,
                 const QByteArray& digest,
                 const WorldDocument& world,
                 const QString& entity,
                 sequence::SequenceDocument& outClip)
{
    sequence::SequenceContentError error;
    sequence::SequenceDocument clip;
    if (sequence::TryReadSequenceSource({source.constData(), static_cast<usize>(source.size())}, clip, error) !=
        sequence::SequenceContentStatus::Success)
    {
        return false;
    }
    if (IsCameraClip(clip) == false &&
        (clip.Tracks.GetSize() != 1 || clip.Bindings.GetSize() != 1 ||
         clip.Tracks[0].Channel != sequencer::SequenceChannel::Rotation || clip.Tracks[0].IsEnabled == false))
    {
        return false;
    }
    sequencer::SequenceSceneTarget target;
    target.CanWriteLocalTransform = true;
    sequencer::SequenceSceneCatalog catalog;
    const QByteArray legacyKey = entity.toUtf8();
    if (world.HasUuidRecords() == true)
    {
        if (TryParseUuid(world.Draft().value("document"_L1).toString(), catalog.WorldDocument.Value) == false ||
            TryParseUuid(entity, target.Object.Value) == false)
        {
            return false;
        }
    }
    else
    {
        target.LegacyKey = {legacyKey.constData(), static_cast<usize>(legacyKey.size())};
    }
    for (qsizetype index = 0; index < digest.size(); ++index)
    {
        catalog.ContentDigest[static_cast<usize>(index)] = static_cast<uint8>(digest.at(index));
    }
    catalog.HasContentDigest = true;
    catalog.Targets = {&target, 1};
    sequence::SequenceDefinitionView definition;
    sequencer::PreparedSequencePlan plan;
    sequencer::SequenceDiagnostic diagnostic;
    if (sequence::TryMakeSequenceDefinition(clip, definition) != sequence::SequenceContentStatus::Success ||
        sequencer::TryPrepareSequencePlan(definition.GetDefinition(),
                                          catalog,
                                          sequence::GetSequenceContentLimits(),
                                          plan,
                                          diagnostic) != sequencer::SequenceStatus::Success)
    {
        return false;
    }
    outClip = Move(clip);
    return true;
}
} // namespace

bool EncodeWorldPlaySequences(const QString& root,
                              const QString& relativeWorld,
                              const WorldDocument& world,
                              const RenderScene& scene,
                              QJsonArray& inoutEntities,
                              QString& outError)
{
    const QString component = QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_SEQUENCE.data());
    QHash<QString, QString> parents;
    for (const QJsonValue& value : world.Draft().value("entities"_L1).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString parent = world.ScenePlacement(entity).value("parent"_L1).toString();
        if (parent.isEmpty() == false)
        {
            parents.insert(world.GetEntityKey(entity), parent);
        }
    }
    QHash<QString, qsizetype> objectIndices;
    for (qsizetype index = 0; index < scene.Objects.size(); ++index)
    {
        objectIndices.insert(scene.Objects.at(index).Id, index);
    }
    QSet<qsizetype> animatedObjects;
    const QSet<QString> colliders = GetWorldStaticColliderEntityIds(world);
    QByteArray worldDigest;
    for (qsizetype index = 0; index < inoutEntities.size(); ++index)
    {
        QJsonObject record = inoutEntities.at(index).toObject();
        const QString entity = record.value("id"_L1).toString();
        const QJsonObject authored = world.Entity(entity);
        const QJsonObject settings = authored.value("components"_L1).toObject().value(component).toObject();
        if (settings.isEmpty() == true)
        {
            continue;
        }
        const QString clipPath = settings.value("clip"_L1).toString();
        const QString prefix = QStringLiteral("%1 / Interact Sequence: ").arg(world.GetQualifiedEntityName(entity));
        if (clipPath.endsWith(".luseq.json"_L1) == false || QDir::isAbsolutePath(clipPath) == true ||
            QDir::cleanPath(clipPath) != clipPath)
        {
            outError = prefix + QStringLiteral("Choose a saved .luseq.json path relative to the project.");
            return false;
        }
        const QString projectRoot = QFileInfo(root).canonicalFilePath();
        QByteArray source;
        if (ProjectFiles::Read(projectRoot,
                               QDir(projectRoot).filePath(clipPath),
                               static_cast<int64>(sequence::MAX_SOURCE_BYTES),
                               source,
                               outError) == false)
        {
            outError.prepend(prefix);
            return false;
        }
        if (worldDigest.isEmpty() == true)
        {
            QByteArray savedWorld;
            if (ProjectFiles::Read(projectRoot,
                                   QDir(projectRoot).filePath(relativeWorld),
                                   WorldDocument::MAX_BYTES,
                                   savedWorld,
                                   outError) == false)
            {
                outError.prepend(prefix);
                return false;
            }
            worldDigest = QCryptographicHash::hash(savedWorld, QCryptographicHash::Sha256);
        }
        sequence::SequenceDocument clip;
        if (ResolveClip(source, worldDigest, world, entity, clip) == false)
        {
            outError = prefix + QStringLiteral(
                                    "Choose a clip with one enabled rotation track bound to this entity, or with only "
                                    "perspective sequence cameras. "
                                    "For a stale legacy binding, save the World and reopen %1 in "
                                    "Sequencer to review and rebind the original target.")
                                    .arg(clipPath);
            return false;
        }

        // A camera clip moves no object, so any entity can start it. Its transform marks where the player presses.
        const bool isCamera = IsCameraClip(clip);
        QJsonObject placement = world.ScenePlacement(authored);
        const bool isImportedMesh = placement.isEmpty() == false;
        const qsizetype target = objectIndices.value(entity, -1);
        const QString parent = placement.value("parent"_L1).toString();
        const qsizetype parentIndex = objectIndices.value(parent, -1);
        if ((isCamera == false && (target < 0 || isImportedMesh == false)) ||
            (parent.isEmpty() == false && parentIndex < 0))
        {
            outError = prefix + QStringLiteral("Attach this component to a visible imported mesh in the World.");
            return false;
        }
        const math::Affine3 parentToWorld =
            parentIndex >= 0 ? scene.Objects.at(parentIndex).Transform : math::Affine3{};
        // Remove scale from both pivot frames. The sampled delta then carries all existing object scales.
        placement.insert("scale"_L1, QJsonArray{1, 1, 1});
        const math::Affine3 entityToWorld = math::ToAffine3(world.GetHingeToWorld(entity));
        const math::Affine3 restFrameToWorld =
            isImportedMesh == true ? math::Compose(parentToWorld, WorldDocument::MakeSceneMeshToParent(placement))
                                   : entityToWorld;
        const math::Affine3 pivotToWorld =
            isImportedMesh == true
                ? math::Compose(parentToWorld, WorldDocument::MakeSceneMeshToParent(placement, math::Quaternion{}))
                : entityToWorld;
        math::Affine3 worldToRest;
        if (math::TryInverse(restFrameToWorld, worldToRest) != math::MathStatus::Success)
        {
            outError = prefix + QStringLiteral("Give the hinge and its parents invertible placements.");
            return false;
        }
        QJsonArray objects;
        const qsizetype objectCount = isCamera == true ? 0 : scene.Objects.size();
        for (qsizetype objectIndex = 0; objectIndex < objectCount; ++objectIndex)
        {
            QString ancestor = scene.Objects.at(objectIndex).Id;
            while (ancestor.isEmpty() == false && ancestor != entity)
            {
                ancestor = parents.value(ancestor);
            }
            if (ancestor != entity)
            {
                continue;
            }
            if (animatedObjects.contains(objectIndex) == true)
            {
                outError = prefix + QStringLiteral("Remove the overlapping Interact Sequence from this assembly.");
                return false;
            }
            const QJsonObject components =
                world.Entity(scene.Objects.at(objectIndex).Id).value("components"_L1).toObject();
            if (components.contains(QString::fromLatin1(content::scene_format::PLAYABLE_FLUID_SURFACE.data())) == true)
            {
                outError = prefix + QStringLiteral("Remove Fluid Surface from the animated assembly.");
                return false;
            }
            const QString objectId = scene.Objects.at(objectIndex).Id;
            if (colliders.contains(objectId) == true &&
                (HasRigidParentFrame(pivotToWorld) == false || HasRigidParentFrame(restFrameToWorld) == false))
            {
                outError = prefix +
                           QStringLiteral("Static Collider %1 cannot follow a non-uniformly scaled or sheared parent. "
                                          "Set the parent's scale to uniform values (such as 1, 1, 1), or remove "
                                          "Static Collider from that part.")
                               .arg(world.GetQualifiedEntityName(objectId));
                return false;
            }
            animatedObjects.insert(objectIndex);
            objects.append(static_cast<qint64>(objectIndex));
        }
        content::Bytes cooked;
        sequence::SequenceContentError error;
        if (sequence::TryCookSequence(clip, cooked, error) != sequence::SequenceContentStatus::Success)
        {
            outError = prefix + QStringLiteral("Save a valid clip before preparing Play.");
            return false;
        }
        const QByteArray bytes(reinterpret_cast<const char*>(cooked.Data().data()),
                               static_cast<qsizetype>(cooked.Data().size()));
        const QJsonObject payload{
            {"bytes"_L1, QString::fromLatin1(bytes.toHex())},
            {"sha256"_L1, QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex())}};
        QJsonObject encoded{{"clip"_L1, payload},
                            {"reach"_L1, settings.value("reach"_L1)},
                            {"objects"_L1, objects},
                            {"pivotToWorld"_L1, EncodeFrame(pivotToWorld)},
                            {"worldToRest"_L1, EncodeFrame(worldToRest)}};
        if (isCamera == false)
        {
            encoded.insert("target"_L1, static_cast<qint64>(target));
        }
        record.insert(component, encoded);
        inoutEntities[index] = record;
    }
    return true;
}
} // namespace ludus::editor
