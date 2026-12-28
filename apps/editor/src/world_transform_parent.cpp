#include "internal/world_document.h"

#include "internal/builtin_world.h"
#include "internal/world_renderable.h"
#include "internal/world_virtual_detector.h"

#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>

namespace ludus::editor
{
using namespace foundation;
using namespace Qt::StringLiterals;
namespace
{
constexpr float32 MINIMUM_EULER_COSINE = 1e-6F;

QString ReadParent(const QJsonObject& components)
{
    return components.value(WORLD_TRANSFORM_PARENT).toObject().value("entity"_L1).toString();
}

QJsonObject ReadTransform(const QJsonObject& entity)
{
    return entity.value("components"_L1).toObject().value("transform"_L1).toObject();
}

QJsonArray ReadDegrees(const QJsonObject& transform)
{
    return {transform.value("rx"_L1), transform.value("ry"_L1), transform.value("rz"_L1)};
}

math::Vector3 ReadPosition(const QJsonObject& transform)
{
    return {static_cast<float32>(transform.value("x"_L1).toDouble()),
            static_cast<float32>(transform.value("y"_L1).toDouble()),
            static_cast<float32>(transform.value("z"_L1).toDouble())};
}

void RebaseTransform(QJsonObject& inoutTransform,
                     const math::TransformTRS& previousToWorld,
                     const math::TransformTRS& nextToWorld)
{
    const math::Quaternion worldToNext = math::Conjugate(nextToWorld.Rotation);
    const math::Vector3 positionWorld =
        previousToWorld.Translation + math::Rotate(previousToWorld.Rotation, ReadPosition(inoutTransform));
    const math::Vector3 positionNext = math::Rotate(worldToNext, positionWorld - nextToWorld.Translation);
    inoutTransform.insert("x"_L1, static_cast<float64>(positionNext.X));
    inoutTransform.insert("y"_L1, static_cast<float64>(positionNext.Y));
    inoutTransform.insert("z"_L1, static_cast<float64>(positionNext.Z));
    if (previousToWorld.Rotation != nextToWorld.Rotation)
    {
        const math::Quaternion local = WorldDocument::MakeScenePlacementRotation(ReadDegrees(inoutTransform));
        math::Quaternion rotationNext;
        static_cast<void>(math::TryNormalize(worldToNext * previousToWorld.Rotation * local, rotationNext));
        const QJsonArray degrees = WorldDocument::MakeGizmoDegrees(rotationNext);
        inoutTransform.insert("rx"_L1, degrees.at(0));
        inoutTransform.insert("ry"_L1, degrees.at(1));
        inoutTransform.insert("rz"_L1, degrees.at(2));
    }
}
} // namespace

// The World gizmo displays the same Rz * Ry * Rx convention as WorldDocument.
QJsonArray WorldDocument::MakeGizmoDegrees(math::Quaternion rotationMesh)
{
    const math::Matrix3 basis = math::ToMatrix3(rotationMesh);
    const float32 cosine =
        math::Sqrt(basis.Columns[0].X * basis.Columns[0].X + basis.Columns[0].Y * basis.Columns[0].Y);
    const float32 pitch = math::Atan2(-basis.Columns[0].Z, cosine);
    const bool hasUniqueRoll = cosine > MINIMUM_EULER_COSINE;
    const float32 roll = hasUniqueRoll == true ? math::Atan2(basis.Columns[1].Z, basis.Columns[2].Z) : 0;
    const float32 yaw = hasUniqueRoll == true ? math::Atan2(basis.Columns[0].Y, basis.Columns[0].X)
                                              : math::Atan2(-basis.Columns[1].X, basis.Columns[1].Y);
    return {static_cast<float64>(math::RadiansToDegrees(roll)),
            static_cast<float64>(math::RadiansToDegrees(pitch)),
            static_cast<float64>(math::RadiansToDegrees(yaw))};
}

bool WorldDocument::IsTransformHinge(const QJsonObject& entity) const
{
    const QJsonObject components = entity.value("components"_L1).toObject();
    return HasBuiltInSchema() == true && HasWorldSceneSlot(entity) == false &&
           components.value("transform"_L1).isObject() == true &&
           components.size() == (components.contains(WORLD_TRANSFORM_PARENT) == true ? 2 : 1);
}

bool WorldDocument::CanParentTransform(const QJsonObject& entity) const
{
    if (HasBuiltInSchema() == false || ReadTransform(entity).isEmpty() == true || HasWorldSceneSlot(entity) == true)
    {
        return false;
    }
    const QJsonObject components = entity.value("components"_L1).toObject();
    const QJsonObject light = components.value("light"_L1).toObject();
    if (light.value(WORLD_LIGHT_FIXTURE_MESH).toString().isEmpty() == false)
    {
        return false;
    }
    return IsTransformHinge(entity) == true ||
           ReadWorldRenderable(entity).Source == WorldRenderableSource::WorldAsset ||
           components.contains(GetAnalyticSurfaceComponentId()) == true ||
           components.contains(GetVirtualDetectorComponentId()) == true || light.value("kind"_L1) == "point"_L1;
}

QString WorldDocument::GetHierarchyParent(const QJsonObject& entity) const
{
    if (HasWorldSceneSlot(entity) == true)
    {
        return ReadWorldSceneSlot(entity).value("parent"_L1).toString();
    }
    return HasBuiltInSchema() == true ? ReadParent(entity.value("components"_L1).toObject()) : QString{};
}

bool WorldDocument::validateTransformParents(const QJsonArray& entities,
                                             const QString& keyMember,
                                             QString& outError) const
{
    QHash<QString, QJsonObject> hinges;
    QHash<QString, QString> parents;
    for (const QJsonValue value : entities)
    {
        const QJsonObject entity = value.toObject();
        const QString key = entity.value(keyMember).toString();
        if (IsTransformHinge(entity) == true)
        {
            hinges.insert(key, ReadTransform(entity));
        }
        const QJsonObject components = entity.value("components"_L1).toObject();
        if (components.contains(WORLD_TRANSFORM_PARENT) == false)
        {
            continue;
        }
        if (CanParentTransform(entity) == false || ReadParent(components).isEmpty() == true)
        {
            outError = QStringLiteral(
                           "Choose a hinge for %1, or remove Transform Parent. Only World primitives, optical objects "
                           "and hinges with a Transform can be parented.")
                           .arg(key);
            return false;
        }
        parents.insert(key, ReadParent(components));
    }
    // Validate the candidate, including forward references, before it can replace a drawable draft.
    QSet<QString> resolved;
    for (QHash<QString, QString>::const_iterator link = parents.constBegin(); link != parents.constEnd(); ++link)
    {
        QSet<QString> path;
        QString key = link.key();
        while (parents.contains(key) == true && resolved.contains(key) == false)
        {
            if (path.contains(key) == true)
            {
                outError = QStringLiteral("Transform parent cycle at %1. Choose a hinge outside the selection "
                                          "and its descendants.")
                               .arg(key);
                return false;
            }
            path.insert(key);
            key = parents.value(key);
            const QJsonObject hinge = hinges.value(key);
            if (hinge.isEmpty() == true || hinge.value("sx"_L1) != 1 || hinge.value("sy"_L1) != 1 ||
                hinge.value("sz"_L1) != 1)
            {
                outError = QStringLiteral("Invalid parent %1. Choose an existing Transform-only hinge with scale "
                                          "(1, 1, 1), or detach the children first.")
                               .arg(key);
                return false;
            }
        }
        resolved.unite(path);
    }
    return true;
}

math::TransformTRS WorldDocument::GetHingeToWorld(QString key) const
{
    math::TransformTRS result;
    while (key.isEmpty() == false)
    {
        const QJsonObject entity = Entity(key);
        const QJsonObject transform = ReadTransform(entity);
        const math::Quaternion rotation = MakeScenePlacementRotation(ReadDegrees(transform));
        result.Translation = ReadPosition(transform) + math::Rotate(rotation, result.Translation);
        static_cast<void>(math::TryNormalize(rotation * result.Rotation, result.Rotation));
        key = GetHierarchyParent(entity);
    }
    return result;
}

QJsonObject WorldDocument::MakeBoundPlacement(const QJsonObject& binding, const QJsonObject& components)
{
    const QJsonObject values = components.value(binding.value("component"_L1).toString()).toObject();
    if (binding.isEmpty() == true || values.isEmpty() == true)
    {
        return {};
    }
    // The preview descriptor's binding names each semantic transform property under "properties".
    const QJsonObject properties = binding.value("properties"_L1).toObject();
    const auto readAxes = [&](const QString& prefix) {
        QJsonArray axes;
        for (const QChar axis : {'x'_L1, 'y'_L1, 'z'_L1})
        {
            axes.append(values.value(properties.value(prefix + axis).toString()));
        }
        return axes;
    };
    return {{"basis"_L1, QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1}},
            {"position"_L1, readAxes({})},
            {"rotation"_L1, readAxes(QStringLiteral("r"))},
            {"scale"_L1, readAxes(QStringLiteral("s"))}};
}

QJsonObject WorldDocument::GetObjectPlacement(const QJsonObject& entity) const
{
    if (CanParentTransform(entity) == false)
    {
        return ScenePlacement(entity);
    }
    const QJsonObject transform = ReadTransform(entity);
    return {{"basis"_L1, QJsonArray{1, 0, 0, 0, 1, 0, 0, 0, 1}},
            {"parent"_L1, GetHierarchyParent(entity)},
            {"position"_L1, QJsonArray{transform.value("x"_L1), transform.value("y"_L1), transform.value("z"_L1)}},
            {"rotation"_L1, ReadDegrees(transform)},
            {"scale"_L1, QJsonArray{transform.value("sx"_L1), transform.value("sy"_L1), transform.value("sz"_L1)}}};
}

bool WorldDocument::SetTransformParent(const QStringList& keys, const QString& parent, QString& outError)
{
    if (keys.isEmpty() == true || (parent.isEmpty() == false && IsTransformHinge(Entity(parent)) == false))
    {
        outError = QStringLiteral("Select World primitives and choose an existing Transform-only hinge.");
        return false;
    }
    const math::TransformTRS nextToWorld = GetHingeToWorld(parent);
    QJsonObject candidate = Draft();
    QJsonArray entities = candidate.value("entities"_L1).toArray();
    QSet<QString> remaining(keys.cbegin(), keys.cend());
    for (qsizetype index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities.at(index).toObject();
        const QString key = GetEntityKey(entity);
        if (remaining.remove(key) == false)
        {
            continue;
        }
        if (CanParentTransform(entity) == false)
        {
            outError =
                QStringLiteral("Select only World primitives, optical objects or hinges with a Transform. Check %1.")
                    .arg(key);
            return false;
        }
        const QString previous = GetHierarchyParent(entity);
        if (previous == parent)
        {
            continue;
        }
        QJsonObject components = entity.value("components"_L1).toObject();
        QJsonObject transform = ReadTransform(entity);
        RebaseTransform(transform, GetHingeToWorld(previous), nextToWorld);
        components.insert("transform"_L1, transform);
        if (parent.isEmpty() == true)
        {
            components.remove(WORLD_TRANSFORM_PARENT);
        }
        else
        {
            components.insert(WORLD_TRANSFORM_PARENT, QJsonObject{{"entity"_L1, parent}});
        }
        entity.insert("components"_L1, components);
        entities[index] = entity;
    }
    if (remaining.isEmpty() == false)
    {
        outError = QStringLiteral("An entity no longer exists. Select the children again.");
        return false;
    }
    candidate.insert("entities"_L1, entities);
    return commit(candidate, outError, "Set Transform Parent");
}
} // namespace ludus::editor
