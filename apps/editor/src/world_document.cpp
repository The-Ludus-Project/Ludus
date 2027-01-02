#include "internal/world_document.h"
#include "internal/world_static_groom.h"

#include "internal/builtin_world.h"
#include "internal/editor_identity.h"
#include "internal/material_inspection.h"
#include "internal/world_absorbing_medium.h"
#include "internal/world_ambience_zones.h"
#include "internal/world_aperture.h"
#include "internal/world_camera.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_coverage.h"
#include "internal/world_demo_support.h"
#include "internal/world_environment_comparison.h"
#include "internal/world_import_plan.h"
#include "internal/world_light_flicker.h"
#include "internal/world_map.h"
#include "internal/world_material_creation.h"
#include "internal/world_planar_mask.h"
#include "internal/world_planar_screen.h"
#include "internal/world_probe_volume.h"
#include "internal/world_project_tags.h"
#include "internal/world_renderable.h"
#include "internal/world_terrain.h"
#include "internal/world_virtual_detector.h"
#include "internal/world_visibility.h"
#include "internal/world_weather_start.h"

#include <ludus/content/content.h>
#include <ludus/content/identity_records/migration_manifest.h>
#include <ludus/content/identity_records/world_records.h>
#include <ludus/content/scene_cook/best_effort_import.h>
#include <ludus/content/scene_format/cooked_world_lighting.h>
#include <ludus/content/scene_format/luscn.h>
#include <ludus/content/scene_format/playable_world.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/base/parse_number.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/quaternion.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>

#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>

namespace ludus::editor
{
namespace
{
bool Fail(QString& error, const QString& message)
{
    error = message;
    return false;
}
bool Id(const QString& text)
{
    if (text.isEmpty() || text.size() > 64)
    {
        return false;
    }
    for (const auto ch : text)
    {
        const auto c = ch.unicode();
        if ((c < 'a' || c > 'z') && (c < 'A' || c > 'Z') && (c < '0' || c > '9') && c != '_' && c != '-' && c != '.' &&
            c != ':')
        {
            return false;
        }
    }
    return true;
}
bool ResourceId(const QJsonValue& value, const QString& kind)
{
    const auto text = value.toString();
    const auto prefix = kind + QLatin1Char('/');
    const auto uuid = text.mid(prefix.size());
    return value.isString() && text.startsWith(prefix) && uuid.size() == 36 &&
           QUuid(uuid).toString(QUuid::WithoutBraces) == uuid;
}
/// Whether a slot's source_node record names an import, a key and known components, as SceneCook writes it.
bool IsSourceNodeValid(const QJsonValue& value)
{
    const QJsonObject source = value.toObject();
    const QJsonValue key = source.value(QStringLiteral("key"));
    const QJsonValue components = source.value(QStringLiteral("components"));
    constexpr qsizetype SOURCE_NODE_FIELDS = 3;
    if (source.size() != SOURCE_NODE_FIELDS ||
        ResourceId(source.value(QStringLiteral("import")), QStringLiteral("scene")) == false ||
        key.toString().isEmpty() == true ||
        key.toString().toUtf8().size() > static_cast<qsizetype>(content::scene_cook::MAX_SOURCE_KEY_BYTES) ||
        components.isArray() == false)
    {
        return false;
    }
    QSet<QString> seen;
    for (const QJsonValue component : components.toArray())
    {
        const QByteArray name = component.toString().toUtf8();
        bool isKnown = false;
        for (const content::scene_cook::SourceComponentDefinition& definition : content::scene_cook::SOURCE_COMPONENTS)
        {
            isKnown =
                isKnown == true ||
                definition.Name == std::string_view(name.constData(), static_cast<foundation::usize>(name.size()));
        }
        if (isKnown == false || seen.contains(component.toString()) == true)
        {
            return false;
        }
        seen.insert(component.toString());
    }
    return true;
}
bool Text(const QJsonValue& value, foundation::int64 limit)
{
    if (value.isString() == false)
    {
        return false;
    }
    const auto text = value.toString();
    return text.toUtf8().size() <= limit && text.contains(QChar(0)) == false &&
           QString::fromUtf8(text.toUtf8()) == text;
}
namespace identity_records = content::identity_records;
/// Longest label minted for a new version-2 entity: it fits the world-demo sample's
/// 32-byte name field with its terminator, and the 64-character World ID rule.
constexpr qsizetype MAX_MINTED_LABEL_CHARACTERS = 31;
/// Bytes per KiB, for reporting the World size limit in the unit users read.
constexpr foundation::int64 BYTES_PER_KIBIBYTE = 1024;
/// Longest UTF-8 schema, component, property, asset, enum choice, entity or scene label.
constexpr foundation::int64 MAX_LABEL_BYTES = 128;
/// Component definitions one schema may have, including those the default schema gains when it loads.
constexpr qsizetype MAX_SCHEMA_COMPONENTS = 32;
/// Asset declarations one schema may have.
constexpr qsizetype MAX_SCHEMA_ASSETS = 4096;
/// Longest UTF-8 component or property help text.
constexpr foundation::int64 MAX_HELP_BYTES = 512;
/// Longest UTF-8 property unit.
constexpr foundation::int64 MAX_UNIT_BYTES = 32;
/// Most named choices of one enum property.
constexpr qsizetype MAX_ENUM_CHOICES = 64;
/// Members of a `scene_transform` binding: component, translation, rotation and scale.
constexpr qsizetype SCENE_TRANSFORM_BINDING_FIELD_COUNT = 4;
/// Components of a vector: transform binding axes, camera vectors and placement vectors.
constexpr qsizetype VECTOR_COMPONENT_COUNT = 3;
/// Elements of a 3x3 placement basis.
constexpr qsizetype BASIS_ELEMENT_COUNT = 9;
/// Largest magnitude of a reference scene camera coordinate.
constexpr double MAX_CAMERA_COORDINATE = 1e12;
/// Largest magnitude of an instance placement value.
constexpr double MAX_PLACEMENT_VALUE = 1000000;
/// Root `version` value of a World document of envelope version `version`.
QJsonValue MakeVersionValue(foundation::uint64 version)
{
    return QJsonValue(static_cast<qint64>(version));
}
/// Member holding an entity's key: the version-2 `uuid` or the version-1 `id`.
QString GetKeyMember(bool hasUuidRecords)
{
    return hasUuidRecords == true ? QStringLiteral("uuid") : QStringLiteral("id");
}
/// Member holding an entity's readable label: the version-2 `label` or the version-1 `id`.
QString GetLabelMember(bool hasUuidRecords)
{
    return hasUuidRecords == true ? QStringLiteral("label") : QStringLiteral("id");
}
/// Canonical lowercase text of a nonnil version-4 UUID, as the identity records write it.
bool IsUuidText(const QJsonValue& value)
{
    namespace identity = foundation::identity;
    if (value.isString() == false)
    {
        return false;
    }
    const QByteArray text = value.toString().toLatin1();
    identity::Uuid uuid;
    if (identity::TryParseUuid(text.constData(),
                               static_cast<foundation::usize>(text.size()),
                               identity::UuidPolicy::RequireVersion4,
                               uuid) != identity::UuidStatus::Success)
    {
        return false;
    }
    foundation::StaticArray<char, identity::UUID_TEXT_BUFFER_BYTES> canonical{};
    return identity::FormatUuid(uuid, canonical.GetData(), canonical.GetSize()) == identity::UuidStatus::Success &&
           text == QByteArray(canonical.GetData(), static_cast<qsizetype>(identity::UUID_TEXT_LENGTH));
}
/// Mint a SourceObjectId for a new version-2 entity. Like the migration manifest,
/// each candidate is checked against every identity of the World and replaced at
/// most MAX_UUID_GENERATION_ATTEMPTS times in total.
bool TryMintObjectUuid(const foundation::identity::EntropySource& entropy,
                       QString& outError,
                       const QJsonObject& world,
                       QString& outUuid)
{
    QSet<QString> used{world.value(QStringLiteral("document")).toString()};
    for (const QJsonValue value : world.value(QStringLiteral("entities")).toArray())
    {
        used.insert(value.toObject().value(QStringLiteral("uuid")).toString());
    }
    for (foundation::usize attempt = 0; attempt < identity_records::MAX_UUID_GENERATION_ATTEMPTS; ++attempt)
    {
        QString candidate;
        if (TryGenerateUuidText(entropy, candidate) == false)
        {
            return Fail(outError, DescribeEntropyUnavailable());
        }
        if (used.contains(candidate) == false)
        {
            outUuid = foundation::Move(candidate);
            return true;
        }
    }
    return Fail(outError,
                QStringLiteral("Could not generate an identity that is unique in this World. Nothing was changed."));
}
/// Remove the trailing separators a truncated label may end with.
QString TrimLabel(QString label)
{
    while (label.endsWith(QLatin1Char('-')) == true)
    {
        label.chop(1);
    }
    return label;
}
/// Derive a readable label for a new version-2 entity from its display name: the
/// name's ASCII letters (lowercased) and digits, with each other run of characters
/// replaced by one `-`. `-2`, `-3`, ... make it unique among the World's labels.
QString MakeUniqueLabel(const QJsonObject& world, const QString& name)
{
    QString base;
    bool isSeparatorPending = false;
    for (const QChar character : name)
    {
        const foundation::uint16 code = character.unicode();
        const foundation::uint16 lower =
            code >= 'A' && code <= 'Z' ? static_cast<foundation::uint16>(code - 'A' + 'a') : code;
        const bool isLabelCharacter = (lower >= 'a' && lower <= 'z') || (lower >= '0' && lower <= '9');
        if (isLabelCharacter == false)
        {
            isSeparatorPending = true;
            continue;
        }
        if (isSeparatorPending == true && base.isEmpty() == false)
        {
            base.append(QLatin1Char('-'));
        }
        isSeparatorPending = false;
        base.append(QChar(lower));
    }
    base = TrimLabel(base.left(MAX_MINTED_LABEL_CHARACTERS));
    if (base.isEmpty() == true)
    {
        base = QStringLiteral("entity");
    }
    QSet<QString> used;
    for (const QJsonValue value : world.value(QStringLiteral("entities")).toArray())
    {
        used.insert(value.toObject().value(QStringLiteral("label")).toString());
    }
    QString candidate = base;
    for (foundation::int32 suffix = 2; used.contains(candidate) == true; ++suffix)
    {
        const QString tail = QLatin1Char('-') + QString::number(suffix);
        candidate = TrimLabel(base.left(MAX_MINTED_LABEL_CHARACTERS - tail.size())) + tail;
    }
    return candidate;
}
// Mint a fresh entity ID. World-demo IDs keep their legacy `entity-` prefix and
// the first ENTITY_UUID_CHARACTERS of the UUID text, so that they fit the
// sample's 32-byte name field with its terminator.
bool TryGenerateEntityId(const foundation::identity::EntropySource& entropy, bool isWorldDemo, QString& outId)
{
    constexpr qsizetype ENTITY_UUID_CHARACTERS = 24;
    QString uuid;
    if (TryGenerateUuidText(entropy, uuid) == false)
    {
        return false;
    }
    outId = isWorldDemo == true ? QStringLiteral("entity-") + uuid.left(ENTITY_UUID_CHARACTERS) : uuid;
    return true;
}
bool Fields(const QJsonObject& object, const QStringList& allowed)
{
    for (auto i = object.begin(); i != object.end(); ++i)
    {
        if (allowed.contains(i.key()) == false)
        {
            return false;
        }
    }
    return true;
}
/// Whether a property's optional "when" ({"kind": ["point", "spot"]}) or "unit_for"
/// ({"kind": {"point": "cd", "directional": "lx"}}) names one sibling enum and lists its choices.
bool IsPropertyCondition(const QJsonValue& value, bool isUnitMap)
{
    if (value.isUndefined() == true)
    {
        return true;
    }
    const QJsonObject condition = value.toObject();
    if (value.isObject() == false || condition.size() != 1 || Id(condition.begin().key()) == false)
    {
        return false;
    }
    const QJsonValue choices = condition.begin().value();
    if (isUnitMap == true)
    {
        const QJsonObject units = choices.toObject();
        if (choices.isObject() == false || units.isEmpty() == true || units.size() > MAX_ENUM_CHOICES)
        {
            return false;
        }
        for (const QString& choice : units.keys())
        {
            if (Text(QJsonValue(choice), MAX_LABEL_BYTES) == false ||
                Text(units.value(choice), MAX_UNIT_BYTES) == false)
            {
                return false;
            }
        }
        return true;
    }
    const QJsonArray list = choices.toArray();
    if (choices.isArray() == false || list.isEmpty() == true || list.size() > MAX_ENUM_CHOICES)
    {
        return false;
    }
    for (const QJsonValue choice : list)
    {
        if (Text(choice, MAX_LABEL_BYTES) == false)
        {
            return false;
        }
    }
    return true;
}
/// Display hints the bundled default schema gains in memory only, so the bytes that World recovery fingerprints
/// keep are unchanged: kind-specific light fields, the intensity unit for each kind, and Canadian display labels.
void AddBuiltInDisplayHints(QJsonArray& inoutComponents)
{
    const QString kind = QStringLiteral("kind");
    for (qsizetype i = 0; i < inoutComponents.size(); ++i)
    {
        QJsonObject component = inoutComponents[i].toObject();
        const QString componentId = component.value(QStringLiteral("id")).toString();
        QJsonArray properties = component.value(QStringLiteral("properties")).toArray();
        for (qsizetype j = 0; j < properties.size(); ++j)
        {
            QJsonObject property = properties[j].toObject();
            const QString propertyId = property.value(QStringLiteral("id")).toString();
            if (componentId == QStringLiteral("light") && propertyId == QStringLiteral("range"))
            {
                property.insert(QStringLiteral("when"),
                                QJsonObject{{kind, QJsonArray{QStringLiteral("point"), QStringLiteral("spot")}}});
            }
            else if (componentId == QStringLiteral("light") &&
                     (propertyId == QStringLiteral("innerAngle") || propertyId == QStringLiteral("outerAngle")))
            {
                property.insert(QStringLiteral("when"), QJsonObject{{kind, QJsonArray{QStringLiteral("spot")}}});
            }
            else if (componentId == QStringLiteral("light") && propertyId == QStringLiteral("intensity"))
            {
                property.insert(QStringLiteral("unit_for"),
                                QJsonObject{{kind,
                                             QJsonObject{{QStringLiteral("point"), QStringLiteral("cd")},
                                                         {QStringLiteral("spot"), QStringLiteral("cd")},
                                                         {QStringLiteral("directional"), QStringLiteral("lx")}}}});
            }
            else if (componentId == QStringLiteral("renderable") && propertyId == QStringLiteral("texture"))
            {
                property.insert(QStringLiteral("label"), QStringLiteral("Colour texture"));
            }
            else if (componentId == QStringLiteral("renderable") && propertyId == QStringLiteral("visible"))
            {
                // The bundled schema's bytes stay fixed; Play honours this property as well as the viewport.
                property.insert(QStringLiteral("label"), QStringLiteral("Visible"));
                property.insert(QStringLiteral("help"),
                                QStringLiteral("Hidden meshes are left out of the viewport and Play, and do not "
                                               "collide. The entity list's eye sets this too."));
            }
            properties[j] = property;
        }
        component.insert(QStringLiteral("properties"), properties);
        inoutComponents[i] = component;
    }
}
/// Add Interact Behavior's optional Door after its target Light, in memory only like the display hints.
void AddBuiltInBehaviorDoor(QJsonArray& inoutComponents)
{
    const QString behaviorId = QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data());
    for (qsizetype i = 0; i < inoutComponents.size(); ++i)
    {
        QJsonObject component = inoutComponents[i].toObject();
        if (component.value(QStringLiteral("id")) != QJsonValue(behaviorId))
        {
            continue;
        }
        QJsonArray properties = component.value(QStringLiteral("properties")).toArray();
        qsizetype position = 0;
        while (position < properties.size() &&
               properties[position].toObject().value(QStringLiteral("id")) != QJsonValue(QStringLiteral("light")))
        {
            ++position;
        }
        properties.insert(
            qMin(position + 1, properties.size()),
            QJsonObject{
                {QStringLiteral("id"), QString::fromLatin1(content::scene_format::PLAYABLE_BEHAVIOR_DOOR.data())},
                {QStringLiteral("label"), QStringLiteral("Door")},
                {QStringLiteral("type"), QStringLiteral("entity")},
                {QStringLiteral("default"), QString()},
                {QStringLiteral("unit"), QString()},
                {QStringLiteral("help"),
                 QStringLiteral("Optional. Choose a visible entity with a Static Collider that the "
                                "script can open. Opening removes it until Play restarts.")},
            });
        component.insert(QStringLiteral("properties"), properties);
        inoutComponents[i] = component;
        return;
    }
}
bool ValidateEncodedObject(const QByteArray& bytes, foundation::int64 limit, QString& outError)
{
    namespace parsing = foundation::parsing;
    if (bytes.isEmpty() || bytes.size() > limit)
    {
        return Fail(outError, QStringLiteral("Document exceeds its byte limit or is empty."));
    }
    // The Ludus parser supplies bounded depth and duplicate-key rejection before
    // private Qt presentation values are created; Qt alone collapses duplicates.
    parsing::JsonDocument document;
    parsing::ParseError diagnostic;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = static_cast<foundation::usize>(limit);
    limits.MaxObjectMembers = 64;
    limits.MaxArrayElements = 4096;
    limits.MaxValues = 131072;
    limits.MaxStringBytes = 2048;
    if (document.Read({bytes.constData(), static_cast<foundation::usize>(bytes.size())}, diagnostic, limits) !=
            parsing::ParseStatus::Ok ||
        document.Root().Object() == false)
    {
        return Fail(outError, QStringLiteral("Invalid JSON, duplicate keys, or document limits exceeded."));
    }
    return true;
}
bool Decode(const QByteArray& bytes, foundation::int64 limit, QJsonObject& outObject, QString& outError)
{
    if (ValidateEncodedObject(bytes, limit, outError) == false)
    {
        return false;
    }
    outObject = QJsonDocument::fromJson(bytes).object();
    return true;
}
bool Value(const QJsonObject& p, const QJsonValue& value, QString& error)
{
    const auto type = p.value(QStringLiteral("type")).toString();
    bool valid = false;
    if (type == QStringLiteral("boolean"))
    {
        valid = value.isBool();
    }
    else if (type == QStringLiteral("number") || type == QStringLiteral("integer"))
    {
        const auto n = value.toDouble();
        valid = value.isDouble() && foundation::math::IsFinite(n) && n >= p.value(QStringLiteral("min")).toDouble() &&
                n <= p.value(QStringLiteral("max")).toDouble();
        if (valid && type == QStringLiteral("integer"))
        {
            valid = n == static_cast<foundation::float64>(static_cast<foundation::int32>(n));
        }
        if (valid == false)
        {
            // Enough digits to show an authored bound such as 1000000 without an exponent.
            constexpr foundation::int32 BOUND_DIGITS = 10;
            const QString format = type == QStringLiteral("integer")
                                       ? QStringLiteral("%1: enter a whole number from %2 to %3.")
                                       : QStringLiteral("%1: enter a number from %2 to %3.");
            return Fail(error,
                        format.arg(p.value(QStringLiteral("label")).toString(),
                                   QString::number(p.value(QStringLiteral("min")).toDouble(), 'g', BOUND_DIGITS),
                                   QString::number(p.value(QStringLiteral("max")).toDouble(), 'g', BOUND_DIGITS)));
        }
    }
    else if (type == WORLD_NUMBER_LIST_TYPE)
    {
        const QJsonArray elements = value.toArray();
        if (value.isArray() == false || elements.size() > MAX_WORLD_NUMBER_LIST_ELEMENTS)
        {
            return Fail(error,
                        QStringLiteral("%1: use a list of at most %2 keyed numbers.")
                            .arg(p.value(QStringLiteral("label")).toString())
                            .arg(MAX_WORLD_NUMBER_LIST_ELEMENTS));
        }
        QJsonObject elementProperty = p;
        elementProperty.insert(QStringLiteral("type"), QStringLiteral("number"));
        QSet<QString> keys;
        for (const QJsonValue entry : elements)
        {
            const QJsonObject element = entry.toObject();
            const QString key = element.value(WORLD_NUMBER_LIST_KEY).toString();
            if (element.size() != 2 || Id(key) == false || keys.contains(key) == true)
            {
                return Fail(error,
                            QStringLiteral("Use a distinct stable key and a value for every number list element."));
            }
            elementProperty.insert(QStringLiteral("label"),
                                   QStringLiteral("%1 [%2]").arg(p.value(QStringLiteral("label")).toString(), key));
            if (Value(elementProperty, element.value(WORLD_NUMBER_LIST_VALUE), error) == false)
            {
                return false;
            }
            keys.insert(key);
        }
        valid = true;
    }
    else if (type == QStringLiteral("string"))
    {
        valid = Text(value, 512);
    }
    else if (type == QStringLiteral("enum"))
    {
        valid = value.isString() && p.value(QStringLiteral("choices")).toArray().contains(value);
    }
    else if (type == QStringLiteral("entity") || type == QStringLiteral("asset"))
    {
        valid = value.isString() && (value.toString().isEmpty() || Id(value.toString()));
    }
    else if (type == GetWorldCoveragePropertyType())
    {
        WorldCoverage coverage;
        QString detail;
        if (ParseWorldCoverage(value, coverage, detail) == false)
        {
            return Fail(error, p.value(QStringLiteral("label")).toString() + QStringLiteral(": ") + detail);
        }
        valid = true;
    }
    return valid || Fail(error,
                         QStringLiteral("%1: value does not match its type, choices or bounds.")
                             .arg(p.value(QStringLiteral("label")).toString()));
}
/// One `disabled_lights` entry: exactly a known `kind` and a nonzero 16-digit lowercase hex `source`.
bool TryReadLightSwitch(const QJsonValue& value, LightSourceKey& outKey)
{
    const QJsonObject entry = value.toObject();
    LightSourceKey key;
    if (value.isObject() == false || entry.size() != 2 ||
        Fields(entry, {QStringLiteral("kind"), QStringLiteral("source")}) == false ||
        TryParseLightSourceKind(entry.value(QStringLiteral("kind")).toString(), key.Kind) == false ||
        TryParseLightSourceId(entry.value(QStringLiteral("source")).toString(), key.SourceId) == false ||
        key.SourceId == 0)
    {
        return false;
    }
    outKey = key;
    return true;
}
/// The root `disabled_lights` list: only beside a scene level, bounded, with unique valid entries.
bool IsLightSwitchListValid(const QJsonObject& candidate, QString& outError)
{
    const QJsonValue value = candidate.value(QStringLiteral("disabled_lights"));
    const QJsonArray entries = value.toArray();
    if (candidate.contains(QStringLiteral("scene")) == false || value.isArray() == false ||
        static_cast<foundation::usize>(entries.size()) > GetMaxDisabledLightSources())
    {
        return Fail(outError,
                    QStringLiteral("Disabled lights need an imported scene and at most %1 sources.")
                        .arg(GetMaxDisabledLightSources()));
    }
    LightSwitchSet seen;
    for (const QJsonValue entry : entries)
    {
        LightSourceKey key;
        if (TryReadLightSwitch(entry, key) == false || seen.IsDisabled(key) == true)
        {
            return Fail(outError,
                        QStringLiteral("Every disabled light names a unique emitter or light by its 16-digit "
                                       "lowercase hexadecimal source ID."));
        }
        seen.Disabled.append(key);
    }
    return true;
}
QJsonObject Defaults(const QJsonObject& component)
{
    QJsonObject out;
    for (const auto value : component.value(QStringLiteral("properties")).toArray())
    {
        const auto p = value.toObject();
        // Coverage is optional: a new renderable leaves it absent until the author chooses one.
        if (p.value(QStringLiteral("type")).toString() == GetWorldCoveragePropertyType())
        {
            continue;
        }
        out.insert(p.value(QStringLiteral("id")).toString(), p.value(QStringLiteral("default")));
    }
    return out;
}
/// Validate a coating instance: a coated diffuse's {alpha, eta, thickness}, or a coated conductor's coat with its
/// conductor_alpha and RGB conductor_eta and conductor_k.
[[nodiscard]] bool ValidateCoating(const QJsonValue& value, QString& outError)
{
    const QJsonObject coating = value.toObject();
    const foundation::BorrowedView<const CoatingField> fields = GetCoatingFields(coating);
    const bool hasConductor = fields.GetSize() > COATED_DIFFUSE_COATING_FIELD_COUNT;
    const qsizetype members = hasConductor == true ? static_cast<qsizetype>(COATED_CONDUCTOR_COATING_MEMBER_COUNT)
                                                   : static_cast<qsizetype>(COATED_DIFFUSE_COATING_FIELD_COUNT);
    if (value.isObject() == false || coating.size() != members)
    {
        return Fail(outError,
                    hasConductor == true
                        ? QStringLiteral("A coated conductor's coating instance needs the coat's GGX alpha, IOR and "
                                         "optical thickness, and the conductor's GGX alpha, RGB IOR and RGB "
                                         "extinction.")
                        : QStringLiteral("A coating instance needs GGX alpha, IOR and optical thickness."));
    }
    for (const CoatingField& field : fields)
    {
        if (Value(field.MakeNumberProperty(), field.Read(coating), outError) == false)
        {
            return false;
        }
    }
    return true;
}

/// Validate a slot's "hair_card" object: every strand control within its bounds and an optional mask cutoff.
[[nodiscard]] bool ValidateHairCard(const QJsonValue& value, QString& outError)
{
    const QJsonObject hair = value.toObject();
    constexpr qsizetype CONTROL_COUNT = sizeof(HAIR_CARD_FIELDS) / sizeof(HairCardField);
    const QString cutoffKey = QString::fromLatin1(HAIR_CARD_CUTOFF_KEY);
    const bool hasCutoff = hair.contains(cutoffKey);
    if (value.isObject() == false || hair.size() != CONTROL_COUNT + (hasCutoff == true ? 1 : 0))
    {
        return Fail(outError,
                    QStringLiteral("A hair card needs a strand direction, two highlight shifts and two highlight "
                                   "weights, and at most a mask cutoff."));
    }
    for (const HairCardField& field : HAIR_CARD_FIELDS)
    {
        if (Value(field.MakeNumberProperty(), hair.value(QString::fromLatin1(field.Key)), outError) == false)
        {
            return false;
        }
    }
    return hasCutoff == false || Value(MakeHairCardCutoffProperty(), hair.value(cutoffKey), outError) == true;
}

/// Validate a slot's "skin" object: a scattering distance of three numbers in [0, MAX_SKIN_SCATTERING_DISTANCE]
/// metres, and optionally a base colour of three numbers in [0, 1] and a roughness in [MIN_AUTHORED_ROUGHNESS, 1].
[[nodiscard]] bool ValidateSkin(const QJsonValue& value, QString& outError)
{
    const QJsonObject skin = value.toObject();
    const QJsonValue distance = skin.value(QString::fromLatin1(SKIN_DISTANCE_KEY));
    const QString baseColorKey = QString::fromLatin1(SKIN_BASE_COLOR_KEY);
    const QString roughnessKey = QString::fromLatin1(SKIN_ROUGHNESS_KEY);
    const bool hasBaseColor = skin.contains(baseColorKey);
    const bool hasRoughness = skin.contains(roughnessKey);
    const qsizetype members = 1 + (hasBaseColor == true ? 1 : 0) + (hasRoughness == true ? 1 : 0);
    const qsizetype channelCount = static_cast<qsizetype>(content::scene_format::MATERIAL_RGB_CHANNELS);
    if (value.isObject() == false || skin.size() != members || distance.isArray() == false ||
        distance.toArray().size() != channelCount)
    {
        return Fail(outError,
                    QStringLiteral("A skin slot needs a red, green and blue scattering distance, and may hold only a "
                                   "base colour and a roughness besides."));
    }
    const QJsonArray channels = distance.toArray();
    for (const SkinDistanceField& field : SKIN_DISTANCE_FIELDS)
    {
        const QJsonValue channel = channels.at(static_cast<qsizetype>(field.Channel));
        const foundation::float64 metres = channel.toDouble(-1);
        if (channel.isDouble() == false || (metres >= 0) == false ||
            metres > static_cast<foundation::float64>(content::scene_format::MAX_SKIN_SCATTERING_DISTANCE))
        {
            return Fail(outError,
                        QStringLiteral("%1: enter a finite value from 0 to %2.")
                            .arg(QString::fromUtf8(field.Label),
                                 QString::number(static_cast<foundation::float64>(
                                                     content::scene_format::MAX_SKIN_SCATTERING_DISTANCE) *
                                                 MILLIMETRES_PER_METRE)));
        }
    }
    const QJsonArray baseColor = skin.value(baseColorKey).toArray();
    if (hasBaseColor == true && baseColor.size() != channelCount)
    {
        return Fail(outError, QStringLiteral("A skin slot's base colour needs a red, green and blue value."));
    }
    for (const SkinSurfaceField& field : SKIN_SURFACE_FIELDS)
    {
        const bool isPresent = field.IsRoughness() == true ? hasRoughness : hasBaseColor;
        if (isPresent == false)
        {
            continue;
        }
        const QJsonValue number = field.IsRoughness() == true ? skin.value(roughnessKey)
                                                              : baseColor.at(static_cast<qsizetype>(field.Channel));
        const QJsonObject property = field.MakeNumberProperty();
        const foundation::float64 minimum = property.value(QStringLiteral("min")).toDouble();
        const foundation::float64 maximum = property.value(QStringLiteral("max")).toDouble();
        const foundation::float64 parsed = number.toDouble(-1);
        if (number.isDouble() == false || (parsed >= minimum) == false || parsed > maximum)
        {
            return Fail(outError,
                        QStringLiteral("%1: enter a finite value from %2 to %3.")
                            .arg(QString::fromUtf8(field.Label), QString::number(minimum), QString::number(maximum)));
        }
    }
    return true;
}

QString GetMappedMaterialId(const QJsonObject& placement, const QJsonObject& level)
{
    const QString source = placement.value(QStringLiteral("material")).toString();
    return level.value(QStringLiteral("material_mappings")).toObject().value(source).toString(source);
}
} // namespace
bool WorldDocument::LoadSchema(const QByteArray& bytes, QString& outError, const QString& projectRoot)
{
    QString& error = outError;
    if (Loaded_)
    {
        return Fail(error, QStringLiteral("Close the current world before loading another schema."));
    }
    QJsonObject schema;
    if (Decode(bytes, MAX_SCHEMA_BYTES, schema, error) == false)
    {
        return false;
    }
    if (Fields(schema,
               {QStringLiteral("version"),
                QStringLiteral("id"),
                QStringLiteral("label"),
                QStringLiteral("components"),
                QStringLiteral("assets"),
                QStringLiteral("scene_transform")}) == false ||
        schema.value(QStringLiteral("version")) != QJsonValue(1) ||
        Id(schema.value(QStringLiteral("id")).toString()) == false ||
        Text(schema.value(QStringLiteral("label")), MAX_LABEL_BYTES) == false ||
        schema.value(QStringLiteral("components")).isArray() == false ||
        schema.value(QStringLiteral("assets")).isArray() == false)
    {
        return Fail(error, QStringLiteral("Schema needs version 1, stable id, label, components and assets arrays."));
    }
    QJsonArray components = schema.value(QStringLiteral("components")).toArray();
    bool isBuiltInSchema = false;
    if (schema.value(QStringLiteral("id")) == QJsonValue(QStringLiteral("ludus.world.default.v1")))
    {
        QByteArray bundledSchema;
        if (ReadBuiltInWorldAsset(QStringLiteral("world.schema.json"), bundledSchema, error) == false)
        {
            return false;
        }
        if (bytes == bundledSchema)
        {
            // Extend the in-memory schema while retaining the base bytes used by World recovery fingerprints.
            QByteArray terrainBytes;
            QJsonObject terrainComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("terrain.component.json"), terrainBytes, error) == false ||
                Decode(terrainBytes, MAX_SCHEMA_BYTES, terrainComponent, error) == false)
            {
                return false;
            }
            AddBuiltInDisplayHints(components);
            AddBuiltInBehaviorDoor(components);
            const QJsonArray celestialProperties = MakeWorldCelestialProperties();
            constexpr int DETECTOR_WAVELENGTH_LIMIT = 1000;
            for (qsizetype i = 0; i < components.size(); ++i)
            {
                QJsonObject component = components[i].toObject();
                if (component.value(QStringLiteral("id")) != QJsonValue(QStringLiteral("light")))
                {
                    continue;
                }
                QJsonArray properties = component.value(QStringLiteral("properties")).toArray();
                properties.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("wavelength")},
                    {QStringLiteral("label"), QStringLiteral("Source wavelength")},
                    {QStringLiteral("type"), QStringLiteral("number")},
                    {QStringLiteral("default"), 0},
                    {QStringLiteral("min"), 0},
                    {QStringLiteral("max"), DETECTOR_WAVELENGTH_LIMIT},
                    {QStringLiteral("unit"), QStringLiteral("m")},
                    {QStringLiteral("help"),
                     QStringLiteral(
                         "Zero uses the Virtual Detector wavelength. Otherwise match both values before measuring.")}});
                for (const QJsonValue property : celestialProperties)
                {
                    properties.append(property);
                }
                properties.append(
                    QJsonObject{{QStringLiteral("id"), QString(WORLD_LIGHT_FIXTURE_MESH)},
                                {QStringLiteral("label"), QStringLiteral("Fixture mesh")},
                                {QStringLiteral("type"), QStringLiteral("entity")},
                                {QStringLiteral("default"), QString()},
                                {QStringLiteral("unit"), QString()},
                                {QStringLiteral("help"),
                                 QStringLiteral("Attach this Point or Spot to a Display-only mesh. Its Transform "
                                                "uses fixture-local position and rotation.")}});
                properties.append(QJsonObject{
                    {QStringLiteral("id"), QString(WORLD_LIGHT_FIXTURE_GLOW)},
                    {QStringLiteral("label"), QStringLiteral("Glow follows light")},
                    {QStringLiteral("type"), QStringLiteral("boolean")},
                    {QStringLiteral("default"), false},
                    {QStringLiteral("unit"), QString()},
                    {QStringLiteral("help"),
                     QStringLiteral("Dim the Fixture mesh's glow with this light when Flicker, a switch or a script "
                                    "changes it in Play. Off keeps the glow constant.")}});
                properties.append(QJsonObject{
                    {QStringLiteral("id"), QString(WORLD_RASTER_SHADOWS)},
                    {QStringLiteral("label"), QStringLiteral("Raster Shadows")},
                    {QStringLiteral("type"), QStringLiteral("boolean")},
                    {QStringLiteral("default"), true},
                    {QStringLiteral("unit"), QString()},
                    {QStringLiteral("help"),
                     QStringLiteral(
                         "Allow this light to receive a raster shadow map. The default Raster graph "
                         "assigns maps to the two brightest eligible directional lights, such as a Sun and Moon. "
                         "Ray-traced visibility and baked lighting use scene geometry.")},
                });
                properties.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("staticTransform")},
                    {QStringLiteral("label"), QStringLiteral("Static Transform")},
                    {QStringLiteral("type"), QStringLiteral("boolean")},
                    {QStringLiteral("default"), false},
                    {QStringLiteral("unit"), QString()},
                    {QStringLiteral("help"), QStringLiteral("This light's transform stays fixed during play.")},
                });
                properties.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("bakeAlwaysOn")},
                    {QStringLiteral("label"), QStringLiteral("Bake always-on lighting")},
                    {QStringLiteral("type"), QStringLiteral("boolean")},
                    {QStringLiteral("default"), false},
                    {QStringLiteral("unit"), QString()},
                    {QStringLiteral("help"),
                     QStringLiteral("Bake this enabled light's diffuse contribution into "
                                    "the native Lit viewport's shared chart.")},
                });
                component.insert(QStringLiteral("properties"), properties);
                components[i] = component;
                break;
            }
            QByteArray atmosphereBytes;
            QJsonObject atmosphereComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("atmosphere.component.json"), atmosphereBytes, error) == false ||
                Decode(atmosphereBytes, MAX_SCHEMA_BYTES, atmosphereComponent, error) == false)
            {
                return false;
            }
            components.append(terrainComponent);
            QByteArray flashlightBytes;
            QJsonObject flashlightComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("flashlight.component.json"), flashlightBytes, error) == false ||
                Decode(flashlightBytes, MAX_SCHEMA_BYTES, flashlightComponent, error) == false)
            {
                return false;
            }
            components.append(flashlightComponent);
            QByteArray apertureBytes;
            QJsonObject apertureComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("aperture.component.json"), apertureBytes, error) == false ||
                Decode(apertureBytes, MAX_SCHEMA_BYTES, apertureComponent, error) == false)
            {
                return false;
            }
            components.append(apertureComponent);
            QByteArray analyticBytes;
            QJsonObject analyticComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("analytic_surface.component.json"), analyticBytes, error) ==
                    false ||
                Decode(analyticBytes, MAX_SCHEMA_BYTES, analyticComponent, error) == false)
            {
                return false;
            }
            components.append(analyticComponent);
            QByteArray voxelBytes;
            QJsonObject voxelComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("voxel.component.json"), voxelBytes, error) == false ||
                Decode(voxelBytes, MAX_SCHEMA_BYTES, voxelComponent, error) == false)
            {
                return false;
            }
            components.append(voxelComponent);
            QByteArray humanBytes;
            QJsonObject humanComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("generated_human.component.json"), humanBytes, error) == false ||
                Decode(humanBytes, MAX_SCHEMA_BYTES, humanComponent, error) == false)
            {
                return false;
            }
            components.append(humanComponent);
            QByteArray fieldBytes;
            QJsonObject fieldComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("distance_field.component.json"), fieldBytes, error) == false ||
                Decode(fieldBytes, MAX_SCHEMA_BYTES, fieldComponent, error) == false)
            {
                return false;
            }
            components.append(fieldComponent);
            QByteArray detectorBytes;
            QJsonObject detectorComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("virtual_detector.component.json"), detectorBytes, error) ==
                    false ||
                Decode(detectorBytes, MAX_SCHEMA_BYTES, detectorComponent, error) == false)
            {
                return false;
            }
            components.append(detectorComponent);
            QByteArray mediumBytes;
            QJsonObject mediumComponent;
            if (ReadBuiltInWorldAsset(QStringLiteral("absorbing_medium.component.json"), mediumBytes, error) == false ||
                Decode(mediumBytes, MAX_SCHEMA_BYTES, mediumComponent, error) == false)
            {
                return false;
            }
            ApplyAbsorbingMediumLimits(mediumComponent);
            components.append(mediumComponent);
            components.append(atmosphereComponent);
            AppendGiProbeComponents(components);
            const QJsonObject parentProperty{
                {QStringLiteral("id"), QStringLiteral("entity")},
                {QStringLiteral("label"), QStringLiteral("Parent")},
                {QStringLiteral("type"), QStringLiteral("entity")},
                {QStringLiteral("default"), QString()},
                {QStringLiteral("unit"), QString()},
                {QStringLiteral("help"), QStringLiteral("Choose a hinge in the World hierarchy.")}};
            components.append(
                QJsonObject{{QStringLiteral("id"), QString(WORLD_TRANSFORM_PARENT)},
                            {QStringLiteral("label"), QStringLiteral("Transform Parent")},
                            {QStringLiteral("help"), QStringLiteral("The Transform is local to this hinge.")},
                            {QStringLiteral("required"), false},
                            {QStringLiteral("properties"), QJsonArray{parentProperty}}});
            components.append(QJsonObject{
                {QStringLiteral("id"), GetStaticColliderComponentId()},
                {QStringLiteral("label"), QStringLiteral("Static Collider")},
                {QStringLiteral("help"),
                 QStringLiteral("Use this entity's visible mesh triangles as a solid surface in Explore as Player.")},
                {QStringLiteral("required"), false},
                {QStringLiteral("properties"), QJsonArray{}},
            });
            components.append(QJsonObject{
                {QStringLiteral("id"), GetAlwaysLoadedComponentId()},
                {QStringLiteral("label"), QStringLiteral("Always Loaded")},
                {QStringLiteral("help"),
                 QStringLiteral("Keep this entity loaded everywhere instead of placing it in the World's cells. Use it "
                                "for landmarks and for entities that distant ones require.")},
                {QStringLiteral("required"), false},
                {QStringLiteral("properties"), QJsonArray{}},
            });
            namespace format = content::scene_format;
            const auto fluidNumber = [](const QString& id,
                                        const QString& label,
                                        const QString& help,
                                        const QString& unit,
                                        foundation::float64 initial,
                                        foundation::float64 minimum,
                                        foundation::float64 maximum) {
                return QJsonObject{{QStringLiteral("id"), id},
                                   {QStringLiteral("label"), label},
                                   {QStringLiteral("help"), help},
                                   {QStringLiteral("type"), QStringLiteral("number")},
                                   {QStringLiteral("unit"), unit},
                                   {QStringLiteral("default"), initial},
                                   {QStringLiteral("min"), minimum},
                                   {QStringLiteral("max"), maximum}};
            };
            components.append(QJsonObject{
                {QStringLiteral("id"), QString::fromLatin1(format::PLAYABLE_FLUID_SURFACE.data())},
                {QStringLiteral("label"), QStringLiteral("Fluid Surface")},
                {QStringLiteral("help"),
                 QStringLiteral("Attach to a flat rectangular XZ mesh, such as Plane. "
                                "Raster Play simulates waves across its surface. "
                                "Keep Static Collider off the water.")},
                {QStringLiteral("required"), false},
                {QStringLiteral("properties"),
                 QJsonArray{
                     QJsonObject{
                         {QStringLiteral("id"), QString::fromLatin1(format::PLAYABLE_FLUID_PROCEDURAL_WATER)},
                         {QStringLiteral("label"), QStringLiteral("Procedural Water")},
                         {QStringLiteral("help"),
                          QStringLiteral("Use texture-free water optics in Raster Play. Leave unchecked to use the "
                                         "entity's assigned material.")},
                         {QStringLiteral("type"), QStringLiteral("boolean")},
                         {QStringLiteral("default"), false},
                         {QStringLiteral("unit"), QString()},
                     },
                     fluidNumber(QStringLiteral("restingDepth"),
                                 QStringLiteral("Resting depth"),
                                 QStringLiteral("Depth of the shallow-water model. Depth affects wave speed."),
                                 QStringLiteral("m"),
                                 format::DEFAULT_PLAYABLE_FLUID_DEPTH,
                                 format::MIN_PLAYABLE_FLUID_DEPTH,
                                 format::MAX_PLAYABLE_FLUID_DEPTH),
                     fluidNumber(QStringLiteral("initialRipple"),
                                 QStringLiteral("Initial ripple"),
                                 QStringLiteral("Initial wave amplitude. Use at most one quarter of resting depth."),
                                 QStringLiteral("m"),
                                 format::DEFAULT_PLAYABLE_FLUID_RIPPLE_METRES,
                                 0,
                                 format::MAX_PLAYABLE_FLUID_RIPPLE_METRES),
                     fluidNumber(QStringLiteral("damping"),
                                 QStringLiteral("Damping"),
                                 QStringLiteral("Rate at which wave motion fades."),
                                 QStringLiteral("1/s"),
                                 format::DEFAULT_PLAYABLE_FLUID_DAMPING,
                                 0,
                                 format::MAX_PLAYABLE_FLUID_DAMPING)}}});
            schema.insert(QStringLiteral("components"), components);
            isBuiltInSchema = true;
        }
    }
    if (components.size() > MAX_SCHEMA_COMPONENTS ||
        schema.value(QStringLiteral("assets")).toArray().size() > MAX_SCHEMA_ASSETS)
    {
        return Fail(error,
                    QStringLiteral("Schema supports 0–%1 components and at most %2 declared assets.")
                        .arg(MAX_SCHEMA_COMPONENTS)
                        .arg(MAX_SCHEMA_ASSETS));
    }
    QSet<QString> ids;
    for (const auto value : components)
    {
        const auto c = value.toObject();
        const auto id = c.value(QStringLiteral("id")).toString();
        if (value.isObject() == false ||
            Fields(c,
                   {QStringLiteral("id"),
                    QStringLiteral("label"),
                    QStringLiteral("help"),
                    QStringLiteral("required"),
                    QStringLiteral("properties")}) == false ||
            Id(id) == false || ids.contains(id) || Text(c.value(QStringLiteral("label")), MAX_LABEL_BYTES) == false ||
            Text(c.value(QStringLiteral("help")), MAX_HELP_BYTES) == false ||
            c.value(QStringLiteral("required")).isBool() == false ||
            c.value(QStringLiteral("properties")).isArray() == false)
        {
            return Fail(error, QStringLiteral("Invalid or duplicate component definition: %1").arg(id));
        }
        ids.insert(id);
        const auto properties = c.value(QStringLiteral("properties")).toArray();
        if (properties.size() > 32)
        {
            return Fail(error, QStringLiteral("Each component supports at most 32 properties."));
        }
        QSet<QString> propertiesSeen;
        for (const auto field : properties)
        {
            const auto p = field.toObject();
            const auto key = p.value(QStringLiteral("id")).toString();
            const auto type = p.value(QStringLiteral("type")).toString();
            if (field.isObject() == false ||
                Fields(p,
                       {QStringLiteral("id"),
                        QStringLiteral("label"),
                        QStringLiteral("type"),
                        QStringLiteral("default"),
                        QStringLiteral("min"),
                        QStringLiteral("max"),
                        QStringLiteral("choices"),
                        QStringLiteral("help"),
                        QStringLiteral("unit"),
                        QStringLiteral("asset_kind"),
                        QStringLiteral("when"),
                        QStringLiteral("unit_for")}) == false ||
                IsPropertyCondition(p.value(QStringLiteral("when")), false) == false ||
                IsPropertyCondition(p.value(QStringLiteral("unit_for")), true) == false || Id(key) == false ||
                propertiesSeen.contains(key) || Text(p.value(QStringLiteral("label")), MAX_LABEL_BYTES) == false ||
                Text(p.value(QStringLiteral("help")), MAX_HELP_BYTES) == false ||
                Text(p.value(QStringLiteral("unit")), MAX_UNIT_BYTES) == false)
            {
                return Fail(error, QStringLiteral("Invalid or duplicate property definition: %1.%2").arg(id, key));
            }
            propertiesSeen.insert(key);
            if (type == QStringLiteral("number") || type == QStringLiteral("integer") || type == WORLD_NUMBER_LIST_TYPE)
            {
                const auto low = p.value(QStringLiteral("min"));
                const auto high = p.value(QStringLiteral("max"));
                const auto limit =
                    type == QStringLiteral("integer") ? foundation::float64{2147483647} : foundation::float64{1e30};
                if (low.isDouble() == false || high.isDouble() == false ||
                    foundation::math::IsFinite(low.toDouble()) == false ||
                    foundation::math::IsFinite(high.toDouble()) == false || low.toDouble() > high.toDouble() ||
                    low.toDouble() < -limit || high.toDouble() > limit)
                {
                    return Fail(error, QStringLiteral("Numeric properties need finite, ordered min/max bounds."));
                }
            }
            if (type == QStringLiteral("enum"))
            {
                const auto choices = p.value(QStringLiteral("choices")).toArray();
                QSet<QString> unique;
                if (p.value(QStringLiteral("choices")).isArray() == false || choices.isEmpty() ||
                    choices.size() > MAX_ENUM_CHOICES)
                {
                    return Fail(error, QStringLiteral("Enums need 1–64 named choices."));
                }
                for (const auto choice : choices)
                {
                    if (Text(choice, MAX_LABEL_BYTES) == false || unique.contains(choice.toString()))
                    {
                        return Fail(error, QStringLiteral("Invalid or duplicate enum choice."));
                    }
                    unique.insert(choice.toString());
                }
            }
            if ((type == QStringLiteral("asset") && Id(p.value(QStringLiteral("asset_kind")).toString()) == false) ||
                (type != QStringLiteral("asset") && p.contains(QStringLiteral("asset_kind"))))
            {
                return Fail(error,
                            QStringLiteral("Asset properties need an asset_kind; other property types must omit it."));
            }
            if (Value(p, p.value(QStringLiteral("default")), error) == false)
            {
                return false;
            }
            if ((type == QStringLiteral("entity") || type == QStringLiteral("asset")) &&
                p.value(QStringLiteral("default")) != QJsonValue(QString()))
            {
                return Fail(
                    error,
                    QStringLiteral("Reference defaults must be empty; assign an explicit reference after creation."));
            }
        }
    }
    ids.clear();
    for (const auto value : schema.value(QStringLiteral("assets")).toArray())
    {
        const auto asset = value.toObject();
        const auto id = asset.value(QStringLiteral("id")).toString();
        if (value.isObject() == false ||
            Fields(asset, {QStringLiteral("id"), QStringLiteral("label"), QStringLiteral("kind")}) == false ||
            Id(id) == false || ids.contains(id) ||
            Text(asset.value(QStringLiteral("label")), MAX_LABEL_BYTES) == false ||
            Id(asset.value(QStringLiteral("kind")).toString()) == false)
        {
            return Fail(error, QStringLiteral("Invalid or duplicate declared asset."));
        }
        ids.insert(id);
    }
    if (schema.contains(QStringLiteral("scene_transform")))
    {
        const auto binding = schema.value(QStringLiteral("scene_transform")).toObject();
        if (schema.value(QStringLiteral("scene_transform")).isObject() == false ||
            binding.size() != SCENE_TRANSFORM_BINDING_FIELD_COUNT ||
            Fields(binding,
                   {QStringLiteral("component"),
                    QStringLiteral("position"),
                    QStringLiteral("rotation"),
                    QStringLiteral("scale")}) == false)
        {
            return Fail(error, QStringLiteral("Invalid scene transform binding."));
        }
        QJsonObject definition;
        for (const auto value : components)
        {
            if (value.toObject().value(QStringLiteral("id")) == binding.value(QStringLiteral("component")))
            {
                definition = value.toObject();
                break;
            }
        }
        if (definition.value(QStringLiteral("required")).toBool() == false)
        {
            return Fail(error, QStringLiteral("Scene transform binding needs a required component."));
        }
        QSet<QString> names;
        for (const auto& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            const auto axes = binding.value(key).toArray();
            if (binding.value(key).isArray() == false || axes.size() != VECTOR_COMPONENT_COUNT)
            {
                return Fail(error, QStringLiteral("Scene transform bindings need three property IDs per group."));
            }
            for (const auto axis : axes)
            {
                QJsonObject property;
                for (const auto field : definition.value(QStringLiteral("properties")).toArray())
                {
                    if (field.toObject().value(QStringLiteral("id")) == axis)
                    {
                        property = field.toObject();
                        break;
                    }
                }
                if (axis.isString() == false || names.contains(axis.toString()) ||
                    property.value(QStringLiteral("type")) != QJsonValue(QStringLiteral("number")))
                {
                    return Fail(error, QStringLiteral("Scene placement needs nine distinct numeric properties."));
                }
                names.insert(axis.toString());
            }
        }
    }
    QByteArray tagBytes;
    if (ReadProjectTags(projectRoot, tagBytes, outError) == false)
    {
        return false;
    }
    WorldDocument definition;
    definition.Schema_ = foundation::Move(schema);
    if (tagBytes.isEmpty() == false)
    {
        QJsonObject tags;
        if (Decode(tagBytes, MAX_SCHEMA_BYTES, tags, outError) == false ||
            Fields(tags, {QStringLiteral("version"), QStringLiteral("tags")}) == false ||
            tags.value(QStringLiteral("version")) != QJsonValue(1) ||
            tags.value(QStringLiteral("tags")).isArray() == false)
        {
            return Fail(outError, QStringLiteral("Restore authoring/world.tags.json with version 1 and a tags array."));
        }
        for (const QJsonValue tag : tags.value(QStringLiteral("tags")).toArray())
        {
            if (definition.AddProjectTag(tag.toString(), outError) == false)
            {
                return false;
            }
        }
    }
    Schema_ = foundation::Move(definition.Schema_);
    mProjectTags = foundation::Move(definition.mProjectTags);
    mIsBuiltInSchema = isBuiltInSchema;
    error.clear();
    return true;
}
bool WorldDocument::AddProjectTag(const QString& id, QString& outError)
{
    QJsonArray components = Schema_.value(QStringLiteral("components")).toArray();
    if (HasSchema() == false || Id(id) == false || id.startsWith(QLatin1Char('.')) == true ||
        id.endsWith(QLatin1Char('.')) == true || id.contains(QStringLiteral("..")) == true ||
        id.contains(QLatin1Char(':')) == true || Component(id).isEmpty() == false)
    {
        return Fail(outError,
                    QStringLiteral("Choose a unique tag ID of 1–%1 letters, digits, underscores or hyphens. "
                                   "Separate groups with dots. Check “%2”.")
                        .arg(identity_records::MAX_LEGACY_ID_BYTES)
                        .arg(id));
    }
    if (components.size() >= MAX_SCHEMA_COMPONENTS)
    {
        return Fail(
            outError,
            QStringLiteral("This schema already has %1 components. Reuse an existing tag.").arg(MAX_SCHEMA_COMPONENTS));
    }
    components.append(QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("label"), id},
        {QStringLiteral("help"), QStringLiteral("Project tag. Remove this component to leave the match set.")},
        {QStringLiteral("required"), false},
        {QStringLiteral("properties"), QJsonArray{}}});
    Schema_.insert(QStringLiteral("components"), components);
    mProjectTags.append(id);
    outError.clear();
    return true;
}
QJsonObject WorldDocument::Component(const QString& id) const
{
    for (const auto value : Schema_.value(QStringLiteral("components")).toArray())
    {
        const auto c = value.toObject();
        if (c.value(QStringLiteral("id")).toString() == id)
        {
            return c;
        }
    }
    return {};
}
bool WorldDocument::HasUuidRecords() const
{
    return Draft_.value(QStringLiteral("version")) == MakeVersionValue(identity_records::WORLD_RECORD_VERSION_2);
}
QString WorldDocument::GetEntityKey(const QJsonObject& entity) const
{
    return entity.value(GetKeyMember(HasUuidRecords())).toString();
}
QString WorldDocument::GetEntityLabel(const QJsonObject& entity) const
{
    return entity.value(GetLabelMember(HasUuidRecords())).toString();
}
QStringList WorldDocument::GetEntityChoiceNames(const QList<QJsonObject>& entities) const
{
    QStringList names;
    QStringList labels;
    for (const QJsonObject& entity : entities)
    {
        const QString name = entity.value(QStringLiteral("name")).toString();
        const QString label = GetEntityLabel(entity);
        names.append(name.isEmpty() == true ? label : name);
        labels.append(label);
    }
    return MakeChoiceNames(names, labels);
}
QStringList MakeChoiceNames(const QStringList& names, const QStringList& labels)
{
    LUDUS_ASSERT(names.size() == labels.size());
    QHash<QString, foundation::int32> nameCounts;
    for (const QString& name : names)
    {
        ++nameCounts[name];
    }
    QStringList choices;
    choices.reserve(names.size());
    for (qsizetype i = 0; i < names.size(); ++i)
    {
        choices.append(nameCounts.value(names[i]) > 1 ? QStringLiteral("%1 (%2)").arg(names[i], labels[i]) : names[i]);
    }
    return choices;
}
QString WorldDocument::FindEntityKey(const QString& label) const
{
    for (const QJsonValue value : Draft_.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        if (GetEntityLabel(entity) == label)
        {
            return GetEntityKey(entity);
        }
    }
    return {};
}
QJsonObject WorldDocument::Entity(const QString& id) const
{
    for (const auto value : Draft_.value(QStringLiteral("entities")).toArray())
    {
        const auto e = value.toObject();
        if (GetEntityKey(e) == id)
        {
            return e;
        }
    }
    return {};
}
bool WorldDocument::Validate(const QJsonObject& candidate, QString& outError, QString* outInvalidEntityOrNull) const
{
    return validateCandidate(candidate, outError, outInvalidEntityOrNull, nullptr);
}

bool WorldDocument::validateCandidate(const QJsonObject& candidate,
                                      QString& outError,
                                      QString* outInvalidEntityOrNull,
                                      WorldPlanarScreens* outScreensOrNull) const
{
    QString& error = outError;
    if (outInvalidEntityOrNull != nullptr)
    {
        outInvalidEntityOrNull->clear();
    }
    const QJsonValue version = candidate.value(QStringLiteral("version"));
    const bool hasUuidRecords = version == MakeVersionValue(identity_records::WORLD_RECORD_VERSION_2);
    const bool hasScopedIds = version == MakeVersionValue(identity_records::WORLD_RECORD_VERSION_1);
    if (hasUuidRecords == true && candidate.contains(QStringLiteral("scene")) == true)
    {
        return Fail(error, QStringLiteral("Version-2 World records do not support the scene extension yet."));
    }
    const QStringList rootFields = hasUuidRecords == true
                                       ? QStringList{QStringLiteral("version"),
                                                     QStringLiteral("schema"),
                                                     QStringLiteral("document"),
                                                     QStringLiteral("entities"),
                                                     QString(WORLD_EARTH_OBSERVER),
                                                     QString(WORLD_CLIMATE),
                                                     QString(WORLD_WEATHER_START),
                                                     QString(WORLD_RAIN),
                                                     QString(WORLD_ENVIRONMENT_COMPARISON),
                                                     QString(WORLD_MAP_AREAS),
                                                     QStringLiteral("ambience"),
                                                     QString(WORLD_AMBIENCE_ZONES),
                                                     QString(WORLD_SCATTER_GENERATION),
                                                     QString(WORLD_STATIC_GROOM),
                                                     QString::fromLatin1(content::scene_format::WORLD_COOKED_LIGHTING)}
                                       : QStringList{QStringLiteral("version"),
                                                     QStringLiteral("schema"),
                                                     QStringLiteral("entities"),
                                                     QStringLiteral("scene"),
                                                     QStringLiteral("disabled_lights"),
                                                     QStringLiteral("shared_coatings"),
                                                     QString(WORLD_EARTH_OBSERVER),
                                                     QString(WORLD_CLIMATE),
                                                     QString(WORLD_WEATHER_START),
                                                     QString(WORLD_RAIN),
                                                     QString(WORLD_ENVIRONMENT_COMPARISON),
                                                     QString(WORLD_MAP_AREAS),
                                                     QStringLiteral("ambience"),
                                                     QString(WORLD_AMBIENCE_ZONES),
                                                     QString(WORLD_SCATTER_GENERATION),
                                                     QString(WORLD_STATIC_GROOM),
                                                     QString::fromLatin1(content::scene_format::WORLD_COOKED_LIGHTING)};
    if (HasSchema() == false || (hasScopedIds == false && hasUuidRecords == false) ||
        Fields(candidate, rootFields) == false ||
        candidate.value(QStringLiteral("schema")) != Schema_.value(QStringLiteral("id")) ||
        candidate.value(QStringLiteral("entities")).isArray() == false)
    {
        return Fail(error, QStringLiteral("World version/schema does not match this project's authoring contract."));
    }
    if (candidate.contains(QStringLiteral("ambience")) == true)
    {
        const QJsonObject binding = candidate.value(QStringLiteral("ambience")).toObject();
        const QByteArray cue = binding.value(QStringLiteral("cue")).toString().toUtf8();
        const foundation::float64 gain = binding.value(QStringLiteral("gain")).toDouble(-1);
        const foundation::int64 fade = binding.value(QStringLiteral("fadeMilliseconds")).toInteger(-1);
        const QJsonValue scope = binding.value(QStringLiteral("scope"));
        if (scope.isUndefined() == false &&
            scope.toString() != QLatin1StringView(content::scene_format::PLAYABLE_AMBIENCE_SESSION))
        {
            return Fail(
                error,
                QStringLiteral("Set ambience scope to \"session\" or remove scope to play only in this World."));
        }
        if (HasBuiltInSchema() == false ||
            Fields(binding,
                   {QStringLiteral("cue"),
                    QStringLiteral("gain"),
                    QStringLiteral("fadeMilliseconds"),
                    QStringLiteral("scope")}) == false ||
            content::ValidId({cue.constData(), static_cast<foundation::usize>(cue.size())}) == false || gain < 0 ||
            gain > 1 || fade < 0 || fade > content::scene_format::MAX_AMBIENCE_FADE_MILLISECONDS)
        {
            return Fail(error,
                        QStringLiteral("Use a built-in World, a valid ambience music ID, gain from 0 to 1 and a whole "
                                       "fade from 0 to %1 ms.")
                            .arg(content::scene_format::MAX_AMBIENCE_FADE_MILLISECONDS));
        }
    }
    // Zones can be large, so an edit of something else does not read them again.
    if (candidate.contains(WORLD_AMBIENCE_ZONES) == true &&
        (candidate.value(WORLD_AMBIENCE_ZONES) != Draft_.value(WORLD_AMBIENCE_ZONES) ||
         candidate.value(QStringLiteral("ambience")) != Draft_.value(QStringLiteral("ambience"))))
    {
        QString problem;
        if (HasBuiltInSchema() == false || candidate.value(WORLD_AMBIENCE_ZONES).isObject() == false)
        {
            return Fail(error, QStringLiteral("Ambience zones need a built-in World and a zone document."));
        }
        if (ValidateWorldAmbienceZones(candidate, problem) == false)
        {
            return Fail(error, problem);
        }
    }
    const QJsonValue bakedLighting = candidate.value(QLatin1StringView(content::scene_format::WORLD_COOKED_LIGHTING));
    if (bakedLighting.isUndefined() == false && (HasBuiltInSchema() == false || bakedLighting.isBool() == false))
    {
        return Fail(error, QStringLiteral("Set shipBakedLighting to true or false in a built-in World."));
    }
    const QString document = candidate.value(QStringLiteral("document")).toString();
    if (hasUuidRecords == true && IsUuidText(candidate.value(QStringLiteral("document"))) == false)
    {
        return Fail(error, QStringLiteral("A version-2 World needs a nonnil version-4 document UUID."));
    }
    const auto entities = candidate.value(QStringLiteral("entities")).toArray();
    const QByteArray encoded =
        entities.size() <= MAX_ENTITIES ? QJsonDocument(candidate).toJson(QJsonDocument::Compact) : QByteArray{};
    if (entities.size() > MAX_ENTITIES || encoded.size() + 1 > MAX_BYTES)
    {
        return Fail(error,
                    QStringLiteral("World supports at most %1 entities and %2 KiB.")
                        .arg(MAX_ENTITIES)
                        .arg(MAX_BYTES / BYTES_PER_KIBIBYTE));
    }
    const QJsonValue earthObserver = candidate.value(WORLD_EARTH_OBSERVER);
    if (earthObserver.isUndefined() == false &&
        (mIsBuiltInSchema == false || IsWorldEarthObserverValid(earthObserver) == false))
    {
        return Fail(error,
                    QStringLiteral("The World's Earth date, time and location must be numbers within the Earth "
                                   "preset ranges. Set them on an Earth Sun or Earth Moon light."));
    }
    if (candidate.contains(WORLD_STATIC_GROOM) == true)
    {
        if (mIsBuiltInSchema == false || candidate.contains(QStringLiteral("scene")) == true)
        {
            return Fail(error,
                        QStringLiteral("Use staticGroom in a default World without an imported scene. "
                                       "Move the groom to a separate World for reference capture."));
        }
        content::scene_cook::StaticGroomSettings settings;
        if (ParseWorldGroom(candidate.value(WORLD_STATIC_GROOM).toObject(), settings, outError) == false)
        {
            return false;
        }
    }
    const QJsonValue scatterGeneration = candidate.value(WORLD_SCATTER_GENERATION);
    if (scatterGeneration.isUndefined() == false)
    {
        // The game owns the member's layout; the Editor checks it with the game's own reader.
        const QByteArray member = QJsonDocument(scatterGeneration.toObject()).toJson(QJsonDocument::Compact);
        if (Schema_.value(QStringLiteral("id")) != QJsonValue(GetWorldDemoSchemaId()))
        {
            return Fail(error,
                        QStringLiteral("Saved scatter generation needs the World-demo schema. Remove the "
                                       "scatter_generation member or open the World in a World-demo project."));
        }
        const WorldDemoSupport* supportOrNull = GetWorldDemoSupportOrNull();
        if (supportOrNull == nullptr)
        {
            return Fail(error, DescribeWorldDemoUnavailable());
        }
        if (scatterGeneration.isObject() == false || supportOrNull->IsScatterGenerationValid(member) == false)
        {
            return Fail(error,
                        QStringLiteral("The World's saved scatter generation is invalid. Publish the room's scatter "
                                       "again from the Scatter tab to replace it."));
        }
    }
    const QJsonValue mapAreas = candidate.value(WORLD_MAP_AREAS);
    if (mapAreas.isUndefined() == false)
    {
        QList<WorldMapArea> areas;
        QString areasError;
        if (mIsBuiltInSchema == false)
        {
            return Fail(
                error,
                QStringLiteral("Map areas need the built-in World schema. Remove the mapAreas member or use the "
                               "default World authoring contract."));
        }
        if (ReadWorldMapAreas(mapAreas, areas, areasError) == false)
        {
            return Fail(error, areasError);
        }
    }
    const QJsonValue climate = candidate.value(WORLD_CLIMATE);
    if (climate.isUndefined() == false)
    {
        if (mIsBuiltInSchema == false)
        {
            return Fail(error,
                        QStringLiteral("Regional climate needs the built-in World schema. Remove the climate member or "
                                       "use the default World authoring contract."));
        }
        foundation::Array<foundation::uint8> cooked;
        QString climateError;
        if (TryCookWorldClimate(climate, cooked, climateError) == false)
        {
            return Fail(error, QStringLiteral("World climate: %1").arg(climateError));
        }
    }
    if (candidate.contains(WORLD_RAIN) == true)
    {
        first_person::PlayableRain rain;
        if (mIsBuiltInSchema == false)
        {
            return Fail(error,
                        QStringLiteral("Use the built-in World schema to author rain or remove the rain member."));
        }
        if (TryReadWorldRain(candidate.value(WORLD_RAIN), rain, error) == false)
        {
            return false;
        }
    }
    if (candidate.contains(WORLD_WEATHER_START) == true)
    {
        gameplay::weather::WeatherSimulation simulation;
        QString startError;
        if (mIsBuiltInSchema == false || TryMountWorldStartWeather(candidate, simulation, startError) == false)
        {
            return Fail(error,
                        QStringLiteral("Starting weather: %1")
                            .arg(mIsBuiltInSchema == false
                                     ? QStringLiteral("it needs the built-in World schema. Remove the weather_start "
                                                      "member or use the default World authoring contract.")
                                     : startError));
        }
    }
    if (candidate.contains(WORLD_ENVIRONMENT_COMPARISON) == true)
    {
        WorldEnvironmentComparison comparison;
        QString comparisonError;
        if (TryReadWorldEnvironmentComparison(candidate.value(WORLD_ENVIRONMENT_COMPARISON),
                                              comparison,
                                              comparisonError) == false)
        {
            return Fail(error, comparisonError);
        }
    }
    const QJsonValue sharedCoatings = candidate.value(QStringLiteral("shared_coatings"));
    if (sharedCoatings.isUndefined() == false)
    {
        const QJsonObject instances = sharedCoatings.toObject();
        if (candidate.contains(QStringLiteral("scene")) == false || sharedCoatings.isObject() == false ||
            instances.size() > static_cast<qsizetype>(content::scene_format::IMPORT_LIMITS.Materials))
        {
            return Fail(error, QStringLiteral("Invalid shared coating instances. Check the World's scene and table."));
        }
        for (QJsonObject::const_iterator instance = instances.constBegin(); instance != instances.constEnd();
             ++instance)
        {
            if (ResourceId(QJsonValue(instance.key()), QStringLiteral("material")) == false)
            {
                return Fail(error, QStringLiteral("A shared coating must name an imported material resource ID."));
            }
            if (ValidateCoating(instance.value(), error) == false)
            {
                return false;
            }
        }
    }
    // Entity keys: version-2 UUIDs or version-1 IDs, the values entity-typed properties hold.
    QSet<QString> ids;
    QSet<QString> labels;
    // Name of each Display-only mesh entity by key.
    QHash<QString, QString> displayFixtureMeshes;
    // Name of the light that each lamp's glow follows.
    QHash<QString, QString> fixtureGlowLights;
    QSet<QString> assets;
    for (const auto value : Schema_.value(QStringLiteral("assets")).toArray())
    {
        assets.insert(value.toObject().value(QStringLiteral("id")).toString());
    }
    for (const QJsonValue value : entities)
    {
        const QJsonObject e = value.toObject();
        const QString id = e.value(GetKeyMember(hasUuidRecords)).toString();
        const QString label = e.value(GetLabelMember(hasUuidRecords)).toString();
        // A version-2 entity is named by its UUID; its label stays a unique, valid scoped ID.
        const bool hasIdentity = hasUuidRecords == true
                                     ? Fields(e,
                                              {QStringLiteral("uuid"),
                                               QStringLiteral("label"),
                                               QStringLiteral("name"),
                                               QStringLiteral("components")}) == true &&
                                           IsUuidText(e.value(QStringLiteral("uuid"))) == true && id != document &&
                                           Id(label) == true && labels.contains(label) == false
                                     : Fields(e,
                                              {QStringLiteral("id"),
                                               QStringLiteral("name"),
                                               QStringLiteral("components"),
                                               QStringLiteral("scene"),
                                               QString(WORLD_ENTITY_VISIBLE)}) == true &&
                                           Id(id) == true;
        if (value.isObject() == false || hasIdentity == false || ids.contains(id) == true ||
            Text(e.value(QStringLiteral("name")), WorldDocument::MAX_NAME_BYTES) == false ||
            e.value(QStringLiteral("name")).toString().trimmed().isEmpty() == true ||
            e.value(QStringLiteral("components")).isObject() == false)
        {
            return Fail(
                error,
                hasUuidRecords == true
                    ? QStringLiteral("Every entity needs a unique UUID and label, a name and components object.")
                    : QStringLiteral("Every entity needs a unique stable ID, name and components object."));
        }
        if (IsWorldEntityVisibleMemberValid(e, error) == false)
        {
            return false;
        }
        ids.insert(id);
        labels.insert(label);
        if (ReadWorldSceneSlot(e).value(QStringLiteral("emission_mode")) == QJsonValue(QStringLiteral("display_only")))
        {
            displayFixtureMeshes.insert(id, e.value(QStringLiteral("name")).toString());
        }
    }
    if (HasBuiltInSchema() == true && validateTransformParents(entities, GetKeyMember(hasUuidRecords), error) == false)
    {
        return false;
    }
    const QString terrainComponent = GetTerrainComponentId();
    const QString apertureComponent = GetApertureComponentId();
    const QString mediumComponent = GetAbsorbingMediumComponentId();
    QString mediumName;
    foundation::usize analyticCount = 0;
    QString detectorName;
    bool hasAuthoredTerrainPayload = false;
    bool hasAuthoredNumberList = false;
    bool hasProbeVolume = false;
    for (const auto value : entities)
    {
        const auto e = value.toObject();
        const auto components = e.value(QStringLiteral("components")).toObject();
        if (outInvalidEntityOrNull != nullptr)
        {
            *outInvalidEntityOrNull = GetEntityKey(e);
        }
        if (HasBuiltInTerrain() == true && components.contains(terrainComponent) == true)
        {
            if (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true)
            {
                return Fail(error,
                            QStringLiteral("Generated terrain needs a Transform and its own entity. Use "
                                           "Generate Terrain to create it."));
            }
            if (ValidateTerrainRecipe(components.value(terrainComponent).toObject(), error) == false)
            {
                return false;
            }
        }
        if (HasBuiltInAperture() == true && components.contains(apertureComponent) == true)
        {
            if (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true ||
                components.contains(QStringLiteral("renderable")) == true ||
                components.contains(terrainComponent) == true)
            {
                return Fail(
                    error,
                    QStringLiteral("An aperture draws its own screen: it needs a Transform on an entity without "
                                   "Renderable, Terrain or imported geometry. Use Add World Preset → "
                                   "Aperture Slit, or remove those components first."));
            }
            if (ValidateApertureParameters(components.value(apertureComponent).toObject(), error) == false)
            {
                return false;
            }
        }
        if (HasBuiltInSchema() == true && components.contains(GetVoxelComponentId()) == true &&
            (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true ||
             components.contains(QStringLiteral("renderable")) == true ||
             components.contains(terrainComponent) == true || components.contains(apertureComponent) == true ||
             components.contains(mediumComponent) == true ||
             components.contains(GetAnalyticSurfaceComponentId()) == true))
        {
            return Fail(error,
                        QStringLiteral(
                            "A Voxel Grid needs a Transform and its own entity. Use Add World Preset → Voxel Grid."));
        }
        if (HasBuiltInSchema() == true && components.contains(GetDistanceFieldComponentId()) == true &&
            (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true ||
             components.contains(QStringLiteral("renderable")) == true ||
             components.contains(terrainComponent) == true || components.contains(apertureComponent) == true ||
             components.contains(mediumComponent) == true || components.contains(GetVoxelComponentId()) == true ||
             components.contains(GetAnalyticSurfaceComponentId()) == true))
        {
            return Fail(error,
                        QStringLiteral("A Distance Field needs a Transform and its own entity. Use Add World Preset → "
                                       "Distance Field."));
        }
        if (HasBuiltInSchema() == true && components.contains(GetAnalyticSurfaceComponentId()) == true &&
            (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true ||
             components.contains(QStringLiteral("renderable")) == true ||
             components.contains(terrainComponent) == true || components.contains(apertureComponent) == true ||
             components.contains(mediumComponent) == true))
        {
            // One entity is one surface: its source identity, which hits and messages report, must name one shape.
            return Fail(error,
                        QStringLiteral("An Analytic Surface is a shape of its own: it needs a Transform on an entity "
                                       "without Renderable, Terrain, Aperture, Absorbing Medium or imported geometry. "
                                       "Use Add World Preset → Analytic Sphere, Analytic Plane, Analytic Half-Plane or "
                                       "Analytic Planar Mask, or remove those components first."));
        }
        const QJsonObject analytic = components.value(GetAnalyticSurfaceComponentId()).toObject();
        const bool hasConstruction = HasBuiltInSchema() == true && analytic.contains(WORLD_PLANAR_SCREEN) == true;
        if (hasConstruction == true && IsWorldPlanarMask(analytic) == false)
        {
            return Fail(error,
                        QStringLiteral("%1: choose Planar Mask or remove its construction.")
                            .arg(e.value(QStringLiteral("name")).toString()));
        }
        WorldScreenMasks masks;
        if (hasConstruction == true ||
            (HasBuiltInSchema() == true && analytic.value(QStringLiteral("enabled")).toBool() == true &&
             IsWorldPlanarMask(analytic) == true))
        {
            graphics::renderer::PlanarMask unusedMask;
            const bool isValid = hasConstruction == true ? ReadWorldPlanarScreen(analytic.value(WORLD_PLANAR_SCREEN),
                                                                                 mPlanarScreens,
                                                                                 masks,
                                                                                 error,
                                                                                 outScreensOrNull)
                                                         : ReadWorldPlanarMask(analytic, unusedMask, error);
            if (isValid == false)
            {
                error = QStringLiteral("%1: %2").arg(e.value(QStringLiteral("name")).toString(), error);
                return false;
            }
        }
        if (HasBuiltInSchema() == true && analytic.value(QStringLiteral("enabled")).toBool() == true)
        {
            analyticCount += masks.isEmpty() == true ? 1 : static_cast<foundation::usize>(masks.size());
            if (analyticCount > content::scene_format::MAX_ANALYTIC_SURFACES)
            {
                return Fail(error,
                            QStringLiteral("World needs %1 analytic surfaces, limit %2. Reduce the screen count or "
                                           "disable another surface.")
                                .arg(analyticCount)
                                .arg(content::scene_format::MAX_ANALYTIC_SURFACES));
            }
        }
        const QJsonObject detector = components.value(GetVirtualDetectorComponentId()).toObject();
        if (HasBuiltInSchema() == true && detector.isEmpty() == false)
        {
            const QString name = e.value(QStringLiteral("name")).toString();
            if (components.contains(QStringLiteral("transform")) == false)
            {
                return Fail(error,
                            QStringLiteral("A Virtual Detector needs a Transform to place its window. Use Add World "
                                           "Preset → Virtual Detector, or attach a Transform first."));
            }
            if (detector.value(QStringLiteral("enabled")).toBool() == true)
            {
                if (detectorName.isNull() == false)
                {
                    return Fail(error,
                                QStringLiteral("'%1' would be a second enabled Virtual Detector; '%2' already is one. "
                                               "A World measures one: disable or remove one of them.")
                                    .arg(name, detectorName));
                }
                detectorName = name;
                graphics::renderer::VirtualDetector window;
                if (ReadWorldVirtualDetector(detector, {}, 1, window, error) == false)
                {
                    return false;
                }
            }
        }
        if (HasBuiltInSchema() == true && components.contains(mediumComponent) == true)
        {
            const QString name = e.value(QStringLiteral("name")).toString();
            if (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true ||
                components.contains(QStringLiteral("renderable")) == true ||
                components.contains(terrainComponent) == true || components.contains(apertureComponent) == true)
            {
                return Fail(
                    error,
                    QStringLiteral("An Absorbing Medium is an invisible box of its own: it needs a Transform on "
                                   "an entity without Renderable, Terrain, Aperture or imported geometry. Use "
                                   "Add World Preset → Absorbing Medium, or remove those components first."));
            }
            if (mediumName.isNull() == false)
            {
                // RT1 transports one bounded medium per capture; overlapping and nested media are unsupported.
                return Fail(error,
                            QStringLiteral("'%1' would be a second Absorbing Medium; '%2' already is one. A World "
                                           "supports one medium: remove one of them, or resize the existing box.")
                                .arg(name, mediumName));
            }
            mediumName = name;
            if (ValidateAbsorbingMedium(components.value(mediumComponent).toObject(),
                                        components.value(QStringLiteral("transform")).toObject(),
                                        error) == false)
            {
                return false;
            }
        }
        if (HasBuiltInSchema() == true && components.contains(GetWorldAtmosphereComponentId()) == true &&
            (components.contains(QStringLiteral("transform")) == false || HasWorldSceneSlot(e) == true))
        {
            return Fail(error,
                        QStringLiteral("An Atmosphere needs a Transform and its own World entity. Use the "
                                       "Atmosphere preset or attach a Transform first."));
        }
        for (const auto definition : Schema_.value(QStringLiteral("components")).toArray())
        {
            const auto c = definition.toObject();
            if (c.value(QStringLiteral("required")).toBool() &&
                components.contains(c.value(QStringLiteral("id")).toString()) == false)
            {
                return Fail(
                    error,
                    QStringLiteral("%1 requires %2.")
                        .arg(e.value(QStringLiteral("name")).toString(), c.value(QStringLiteral("label")).toString()));
            }
        }
        for (auto c = components.begin(); c != components.end(); ++c)
        {
            const auto definition = Component(c.key());
            if (definition.isEmpty() || c.value().isObject() == false)
            {
                return Fail(error, QStringLiteral("Unknown component %1; the world was preserved.").arg(c.key()));
            }
            const auto props = c.value().toObject();
            if (c.key() == GetWorldRenderableComponentId() && IsWorldImportedRenderable(props) == true)
            {
                if (HasBuiltInSchema() == false)
                {
                    return Fail(error,
                                QStringLiteral("“%1” stores an imported mesh in its Renderable component, which needs "
                                               "the default World schema. Reimport the scene into this project.")
                                    .arg(e.value(QStringLiteral("name")).toString()));
                }
                if (e.value(QStringLiteral("scene")).isObject() == true)
                {
                    return Fail(error,
                                QStringLiteral("“%1” has two imported mesh slots: its scene member and its "
                                               "Renderable. Keep one of them.")
                                    .arg(e.value(QStringLiteral("name")).toString()));
                }
                continue; // The imported slot is validated with the World's other scene instances.
            }
            const auto definitions = definition.value(QStringLiteral("properties")).toArray();
            const bool isBuiltInLight = HasBuiltInSchema() == true && c.key() == QStringLiteral("light");
            qsizetype recognizedPropertyCount = 0;
            for (const QJsonValue field : definitions)
            {
                const QJsonObject p = field.toObject();
                const QString property = p.value(QStringLiteral("id")).toString();
                const QJsonValue v = props.value(property);
                if (v.isUndefined() == true)
                {
                    // Older Worlds may omit fields added by the built-in schema extensions. A World
                    // saved before the aurora or cloud layers keeps those layers off by default.
                    const bool isOptionalDetectorResponse = HasBuiltInSchema() == true &&
                                                            c.key() == GetVirtualDetectorComponentId() &&
                                                            property == QStringLiteral("response");
                    const bool isNewAtmosphereField =
                        HasBuiltInSchema() == true && c.key() == GetWorldAtmosphereComponentId() &&
                        (property == QStringLiteral("moon") || property == QStringLiteral("stars") ||
                         property == QStringLiteral("aurora") || property == QStringLiteral("auroraEmission") ||
                         property == QStringLiteral("auroraTime") || property.startsWith(QStringLiteral("cloud")) ||
                         property == QStringLiteral("climateFog") || property == QStringLiteral("heightFog") ||
                         property == QStringLiteral("localFog") || property.startsWith(QStringLiteral("fog")));
                    const bool isNewTerrainField =
                        HasBuiltInTerrain() == true && c.key() == terrainComponent &&
                        (IsTerrainSurfaceProperty(property) == true || property == GetTerrainNoiseLayoutKey());
                    // A volume saved before the layout choice existed keeps its counts.
                    const bool isNewProbeVolumeField = HasBuiltInSchema() == true &&
                                                       c.key() == GetGiProbeVolumeComponentId() &&
                                                       property == GetGiProbeLayoutKey();
                    const bool isOptionalProceduralWater =
                        HasBuiltInSchema() == true &&
                        c.key() == QString::fromLatin1(content::scene_format::PLAYABLE_FLUID_SURFACE.data()) &&
                        property == QString::fromLatin1(content::scene_format::PLAYABLE_FLUID_PROCEDURAL_WATER);
                    // A behavior saved before doors existed opens none.
                    const bool isOptionalDoor =
                        HasBuiltInSchema() == true &&
                        c.key() == QString::fromLatin1(content::scene_format::PLAYABLE_INTERACT_BEHAVIOR.data()) &&
                        property == QString::fromLatin1(content::scene_format::PLAYABLE_BEHAVIOR_DOOR.data());
                    // An Analytic Surface saved before planar masks has no openings; their defaults are a slit.
                    const bool isNewPlanarMaskField = HasBuiltInSchema() == true &&
                                                      c.key() == GetAnalyticSurfaceComponentId() &&
                                                      IsWorldPlanarMaskProperty(property) == true;
                    // A Renderable saved before Metallic and Roughness keeps the response it was drawn with.
                    const bool isNewRenderableField =
                        HasBuiltInSchema() == true && c.key() == GetWorldRenderableComponentId() &&
                        (property == QStringLiteral("metallic") || property == QStringLiteral("roughness"));
                    // Coverage is optional; an absent value is opaque without per-draw values.
                    const bool isOptionalCoverage =
                        p.value(QStringLiteral("type")).toString() == GetWorldCoveragePropertyType();
                    const bool isOptionalOptics =
                        (isBuiltInLight == true && property == QStringLiteral("wavelength")) ||
                        (HasBuiltInSchema() == true && c.key() == GetAnalyticSurfaceComponentId() &&
                         property == QStringLiteral("flipCoveredSide"));
                    if (isOptionalOptics == true || isOptionalDetectorResponse == true || isOptionalCoverage == true ||
                        isNewAtmosphereField == true || isNewTerrainField == true || isNewProbeVolumeField == true ||
                        isOptionalProceduralWater == true || isOptionalDoor == true || isNewPlanarMaskField == true ||
                        isNewRenderableField == true ||
                        (isBuiltInLight == true &&
                         (IsWorldCelestialProperty(property) == true || property == QStringLiteral("staticTransform") ||
                          property == QStringLiteral("bakeAlwaysOn") || property == WORLD_RASTER_SHADOWS ||
                          property == WORLD_LIGHT_FIXTURE_MESH || property == WORLD_LIGHT_FIXTURE_GLOW ||
                          property == QString::fromLatin1(content::scene_format::PLAYABLE_LIGHT_STARTS_OFF.data()))))
                    {
                        continue;
                    }
                    return Fail(error,
                                QStringLiteral("Entity “%1” is missing the “%2” field of its “%3” component.")
                                    .arg(e.value(QStringLiteral("name")).toString(), property, c.key()));
                }
                ++recognizedPropertyCount;
                if (Value(p, v, error) == false)
                {
                    error = e.value(QStringLiteral("name")).toString() + QStringLiteral(" / ") +
                            definition.value(QStringLiteral("label")).toString() + QStringLiteral(" / ") + error;
                    return false;
                }
                if (isBuiltInLight == true && property == WORLD_LIGHT_FIXTURE_MESH && v.toString().isEmpty() == false)
                {
                    const QString kind = props.value(QStringLiteral("kind")).toString();
                    if ((kind != QStringLiteral("point") && kind != QStringLiteral("spot")) ||
                        displayFixtureMeshes.contains(v.toString()) == false)
                    {
                        return Fail(
                            error,
                            QStringLiteral("“%1” needs a Point or Spot light and an imported mesh set to "
                                           "Display-only. Choose a matching Fixture mesh or clear the assignment "
                                           "in the Light inspector.")
                                .arg(e.value(QStringLiteral("name")).toString()));
                    }
                }
                const auto type = p.value(QStringLiteral("type")).toString();
                hasAuthoredNumberList = hasAuthoredNumberList == true || type == WORLD_NUMBER_LIST_TYPE;
                // Keep the authored identity so the Inspector can repair a missing target.
                const bool canKeepMissingTarget =
                    HasBuiltInSchema() == true &&
                    (c.key() == QStringLiteral("flashlight") ||
                     IsWorldAtmosphereLightField(c.key(), property) == true ||
                     (c.key() == QString::fromLatin1(content::scene_format::PLAYABLE_ON_INTERACT.data()) &&
                      property == QStringLiteral("light")));
                if (v.toString().isEmpty() == false &&
                    ((type == QStringLiteral("entity") && canKeepMissingTarget == false &&
                      ids.contains(v.toString()) == false) ||
                     (type == QStringLiteral("asset") && assets.contains(v.toString()) == false)))
                {
                    return Fail(error,
                                QStringLiteral("%1 / %2: reference %3 is not in this world or the declared asset list.")
                                    .arg(e.value(QStringLiteral("name")).toString(),
                                         p.value(QStringLiteral("label")).toString(),
                                         v.toString()));
                }
                if (type == QStringLiteral("asset") && v.toString().isEmpty() == false)
                {
                    for (const auto entry : Schema_.value(QStringLiteral("assets")).toArray())
                    {
                        const auto asset = entry.toObject();
                        if (asset.value(QStringLiteral("id")) == v &&
                            asset.value(QStringLiteral("kind")) != p.value(QStringLiteral("asset_kind")))
                        {
                            return Fail(error,
                                        QStringLiteral("%1: choose an asset of kind %2.")
                                            .arg(p.value(QStringLiteral("label")).toString(),
                                                 p.value(QStringLiteral("asset_kind")).toString()));
                        }
                    }
                }
            }
            const qsizetype terrainPayloads =
                HasBuiltInTerrain() == true && c.key() == terrainComponent ? CountTerrainPayloadFields(props) : 0;
            hasAuthoredTerrainPayload = hasAuthoredTerrainPayload == true || terrainPayloads != 0;
            // A renderable may declare its render-graph coverage and per-draw values; see world_coverage.h.
            const bool hasCoverage = HasBuiltInSchema() == true && c.key() == QStringLiteral("renderable") &&
                                     props.contains(GetWorldCoverageKey()) == true;
            if (hasCoverage == true)
            {
                WorldCoverage coverage;
                QString coverageError;
                if (ParseWorldCoverage(props.value(GetWorldCoverageKey()), coverage, coverageError) == false)
                {
                    error = e.value(QStringLiteral("name")).toString() + QStringLiteral(" / ") +
                            definition.value(QStringLiteral("label")).toString() + QStringLiteral(" / ") +
                            coverageError;
                    return false;
                }
            }
            const bool hasFlicker = isBuiltInLight == true && props.contains(WORLD_LIGHT_FLICKER) == true;
            if (hasFlicker == true)
            {
                gameplay::world::LightFlicker flicker;
                if (ReadWorldLightFlicker(props.value(WORLD_LIGHT_FLICKER), flicker, error) == false)
                {
                    error.prepend(e.value(QStringLiteral("name")).toString() + QStringLiteral(" / Light / "));
                    return false;
                }
                if (flicker.IsEnabled == true && props.value(QStringLiteral("bakeAlwaysOn")).toBool() == true)
                {
                    return Fail(error, QStringLiteral("Clear Bake always-on lighting before enabling Flicker."));
                }
            }
            const QString glowFixture = isBuiltInLight == true && props.value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true
                                            ? props.value(WORLD_LIGHT_FIXTURE_MESH).toString()
                                            : QString();
            if (glowFixture.isEmpty() == false)
            {
                const QString lightName = e.value(QStringLiteral("name")).toString();
                if (fixtureGlowLights.contains(glowFixture) == true)
                {
                    return Fail(error,
                                QStringLiteral("“%1” and “%2” both drive the glow of “%3”. A lamp follows one light. "
                                               "Clear Glow follows light on one of them in the Light inspector.")
                                    .arg(fixtureGlowLights.value(glowFixture),
                                         lightName,
                                         displayFixtureMeshes.value(glowFixture)));
                }
                fixtureGlowLights.insert(glowFixture, lightName);
            }
            const qsizetype extensionFields =
                terrainPayloads + (hasCoverage == true ? 1 : 0) + (hasFlicker == true ? 1 : 0) +
                (hasConstruction == true && c.key() == GetAnalyticSurfaceComponentId() ? 1 : 0);
            if (recognizedPropertyCount + extensionFields != props.size())
            {
                return Fail(error,
                            QStringLiteral("Entity “%1” has fields that this Editor does not recognize in its "
                                           "“%2” component.")
                                .arg(e.value(QStringLiteral("name")).toString(), c.key()));
            }
            if (isBuiltInLight == true && props.value(QStringLiteral("bakeAlwaysOn")).toBool() == true &&
                (props.value(QStringLiteral("staticTransform")).toBool() == false ||
                 props.value(QStringLiteral("enabled")).toBool() == false))
            {
                return Fail(error,
                            QStringLiteral("Always-on baking requires an enabled light with Static Transform. "
                                           "Clear Bake always-on lighting to disable or move it during play."));
            }
            if (isBuiltInLight == true && props.value(QStringLiteral("bakeAlwaysOn")).toBool() == true &&
                props.value(QStringLiteral("kind")).toString() == QStringLiteral("directional") &&
                props.value(WORLD_CELESTIAL_ROLE).toString() == WORLD_CELESTIAL_DYNAMIC)
            {
                return Fail(error, QStringLiteral("Clear Bake always-on lighting before choosing Dynamic Celestial."));
            }
        }
        if (HasBuiltInSchema() == true && components.contains(GetGiProbeVolumeComponentId()) == true)
        {
            if (hasProbeVolume == true)
            {
                return Fail(error,
                            QStringLiteral("A World supports one GI Probe Volume. Remove the existing volume "
                                           "before adding another."));
            }
            hasProbeVolume = true;
            graphics::renderer::GiProbeGrid grid;
            if (ReadWorldGiProbeGrid(components, grid, error) == false)
            {
                return false;
            }
        }
        if (HasBuiltInSchema() == true && components.contains(GetGiProbeReceiverComponentId()) == true &&
            ReadWorldRenderable(e).Source == WorldRenderableSource::None)
        {
            return Fail(error,
                        QStringLiteral("Attach GI Probe Receiver to an imported mesh or an entity with Renderable."));
        }
    }
    if (outInvalidEntityOrNull != nullptr)
    {
        outInvalidEntityOrNull->clear();
    }
    if (candidate.contains(QStringLiteral("scene")))
    {
        const QJsonObject scene = candidate.value(QStringLiteral("scene")).toObject();
        const QJsonValue mappings = scene.value(QStringLiteral("material_mappings"));
        const QJsonValue definitions = scene.value(QStringLiteral("material_definitions"));
        constexpr qsizetype SCENE_FIELDS = 6;
        if (candidate.value(QStringLiteral("scene")).isObject() == false ||
            Fields(scene,
                   {QStringLiteral("version"),
                    QStringLiteral("id"),
                    QStringLiteral("name"),
                    QStringLiteral("profile"),
                    QStringLiteral("camera"),
                    QStringLiteral("imports"),
                    QStringLiteral("material_mappings"),
                    QStringLiteral("material_definitions")}) == false ||
            scene.size() !=
                SCENE_FIELDS + (mappings.isUndefined() == true ? 0 : 1) + (definitions.isUndefined() == true ? 0 : 1) ||
            scene.value(QStringLiteral("version")) != QJsonValue(1) ||
            QUuid(scene.value(QStringLiteral("id")).toString()).isNull() ||
            scene.value(QStringLiteral("profile")) != QJsonValue(QStringLiteral("resident-reference-v1")) ||
            Text(scene.value(QStringLiteral("name")), MAX_LABEL_BYTES) == false ||
            scene.value(QStringLiteral("camera")).isObject() == false ||
            scene.value(QStringLiteral("imports")).isArray() == false)
        {
            return Fail(error, QStringLiteral("Invalid cooked-scene metadata."));
        }
        if (mappings.isUndefined() == false)
        {
            const QJsonObject table = mappings.toObject();
            if (mappings.isObject() == false ||
                table.size() > static_cast<qsizetype>(content::scene_format::IMPORT_LIMITS.Materials))
            {
                return Fail(error, QStringLiteral("Invalid material mapping table."));
            }
            for (QJsonObject::const_iterator entry = table.constBegin(); entry != table.constEnd(); ++entry)
            {
                if (ResourceId(QJsonValue(entry.key()), QStringLiteral("material")) == false ||
                    ResourceId(entry.value(), QStringLiteral("material")) == false ||
                    table.contains(entry.value().toString()) == true)
                {
                    return Fail(error, QStringLiteral("Use distinct material IDs and remove chained mappings."));
                }
            }
        }
        if (definitions.isUndefined() == false)
        {
            const QJsonObject table = definitions.toObject();
            const QJsonObject mapped = mappings.toObject();
            if (definitions.isObject() == false ||
                table.size() > static_cast<qsizetype>(content::scene_format::IMPORT_LIMITS.Materials))
            {
                return Fail(error, QStringLiteral("Invalid created material table."));
            }
            for (QJsonObject::const_iterator entry = table.constBegin(); entry != table.constEnd(); ++entry)
            {
                if (ResourceId(QJsonValue(entry.key()), QStringLiteral("material")) == false)
                {
                    return Fail(error,
                                QStringLiteral("A created material must name an imported material resource ID."));
                }
                if (mapped.contains(entry.key()) == true)
                {
                    return Fail(error,
                                QStringLiteral("An imported material is both mapped and replaced by a created "
                                               "material. Keep one repair: undo the mapping or the creation."));
                }
                if (ValidateCreatedMaterial(entry.value(), error) == false)
                {
                    return false;
                }
            }
        }
        const auto camera = scene.value(QStringLiteral("camera")).toObject();
        if (HasStartViewMembers(camera) == false)
        {
            return Fail(error, QStringLiteral("Invalid scene camera."));
        }
        foundation::math::Vector3 vectors[3];
        foundation::int32 index = 0;
        for (const auto& key : {QStringLiteral("eye"), QStringLiteral("target"), QStringLiteral("up")})
        {
            const auto values = camera.value(key).toArray();
            if (camera.value(key).isArray() == false || values.size() != VECTOR_COMPONENT_COUNT)
            {
                return Fail(error, QStringLiteral("Invalid camera vector."));
            }
            for (const auto number : values)
            {
                if (number.isDouble() == false || foundation::math::IsFinite(number.toDouble()) == false ||
                    number.toDouble() < -MAX_CAMERA_COORDINATE || number.toDouble() > MAX_CAMERA_COORDINATE)
                {
                    return Fail(error, QStringLiteral("Nonfinite or oversized camera vector."));
                }
            }
            vectors[index++] = {static_cast<foundation::float32>(values[0].toDouble()),
                                static_cast<foundation::float32>(values[1].toDouble()),
                                static_cast<foundation::float32>(values[2].toDouble())};
        }
        const auto fov = camera.value(QStringLiteral("fov"));
        const auto forward = vectors[1] - vectors[0];
        const auto cross = foundation::math::Cross(forward, vectors[2]);
        if (fov.isDouble() == false || foundation::math::IsFinite(fov.toDouble()) == false || fov.toDouble() <= 0 ||
            fov.toDouble() >= 3.141592653589793 || foundation::math::Dot(forward, forward) <= 1e-12F ||
            foundation::math::Dot(cross, cross) <= 1e-12F)
        {
            return Fail(error, QStringLiteral("Degenerate scene camera."));
        }
        PreviewStartView cameraView{ .VerticalFov = static_cast<foundation::float32>(fov.toDouble()) };
        QString cameraError;
        if (TryReadPhysicalCamera(camera, cameraView, cameraError) == false)
        {
            return Fail(error, QStringLiteral("The scene camera's physical settings: %1").arg(cameraError));
        }
        const auto imports = scene.value(QStringLiteral("imports")).toArray();
        if (imports.size() > 128)
        {
            return Fail(error, QStringLiteral("Too many scene imports."));
        }
        for (const auto resource : imports)
        {
            if (ResourceId(resource, QStringLiteral("scene")) == false)
            {
                return Fail(error, QStringLiteral("Invalid import provenance."));
            }
        }
    }
    if (candidate.contains(QStringLiteral("disabled_lights")) == true &&
        IsLightSwitchListValid(candidate, error) == false)
    {
        return false;
    }
    for (const auto value : entities)
    {
        const auto entity = value.toObject();
        const WorldSceneSlotRecord record = GetWorldSceneSlotRecord(entity);
        if (record == WorldSceneSlotRecord::None && entity.contains(QStringLiteral("scene")) == false)
        {
            continue;
        }
        const QJsonObject scene = ReadWorldSceneSlot(entity);
        const bool hasCoating = scene.contains(QStringLiteral("coating"));
        const bool hasProjectBrdf = scene.contains(QStringLiteral("project_brdf"));
        const bool hasHairCard = scene.contains(QStringLiteral("hair_card"));
        const bool hasSkin = scene.contains(QStringLiteral("skin"));
        const bool hasEye = scene.contains(QStringLiteral("eye"));
        const bool hasCliff = scene.contains(QStringLiteral("cliff_repeat_metres"));
        const bool hasEmissionMode = scene.contains(QStringLiteral("emission_mode"));
        const bool hasSourceNode = scene.contains(QStringLiteral("source_node"));
        constexpr qsizetype BOUND_PLACEMENT_FIELDS = 4;
        constexpr qsizetype INLINE_PLACEMENT_FIELDS = 7;
        const qsizetype placementFields = Schema_.contains(QStringLiteral("scene_transform")) == true
                                              ? BOUND_PLACEMENT_FIELDS
                                              : INLINE_PLACEMENT_FIELDS;
        const bool hasValidVisibility =
            record != WorldSceneSlotRecord::Renderable || entity.value(QStringLiteral("components"))
                                                                  .toObject()
                                                                  .value(GetWorldRenderableComponentId())
                                                                  .toObject()
                                                                  .value(QStringLiteral("visible"))
                                                                  .isBool() == true;
        if (candidate.contains(QStringLiteral("scene")) == false || record == WorldSceneSlotRecord::None ||
            hasValidVisibility == false ||
            Fields(scene,
                   {QStringLiteral("mesh"),
                    QStringLiteral("material"),
                    QStringLiteral("parent"),
                    QStringLiteral("basis"),
                    QStringLiteral("position"),
                    QStringLiteral("rotation"),
                    QStringLiteral("scale"),
                    QStringLiteral("coating"),
                    QStringLiteral("project_brdf"),
                    QStringLiteral("hair_card"),
                    QStringLiteral("skin"),
                    QStringLiteral("eye"),
                    QStringLiteral("cliff_repeat_metres"),
                    QStringLiteral("emission_mode"),
                    QStringLiteral("source_node")}) == false ||
            scene.size() != placementFields + (hasCoating == true ? 1 : 0) + (hasProjectBrdf == true ? 1 : 0) +
                                (hasHairCard == true ? 1 : 0) + (hasSkin == true ? 1 : 0) + (hasEye == true ? 1 : 0) +
                                (hasEmissionMode == true ? 1 : 0) + (hasCliff == true ? 1 : 0) +
                                (hasSourceNode == true ? 1 : 0) ||
            ResourceId(scene.value(QStringLiteral("mesh")), QStringLiteral("mesh")) == false ||
            ResourceId(scene.value(QStringLiteral("material")), QStringLiteral("material")) == false ||
            scene.value(QStringLiteral("parent")).isString() == false)
        {
            return Fail(error, QStringLiteral("Invalid scene instance."));
        }
        if (hasSourceNode == true && IsSourceNodeValid(scene.value(QStringLiteral("source_node"))) == false)
        {
            return Fail(error,
                        QStringLiteral("Invalid source record of %1. Reimport its source scene to write it again.")
                            .arg(entity.value(QStringLiteral("name")).toString()));
        }
        if (hasCliff == true)
        {
            const foundation::float64 width = scene.value(QStringLiteral("cliff_repeat_metres")).toDouble(-1);
            const foundation::float32 repeat = static_cast<foundation::float32>(width);
            if (width < 0 || foundation::math::IsFinite(repeat) == false ||
                (width > 0 && (repeat == 0 || foundation::math::IsFinite(1 / repeat) == false || hasHairCard == true ||
                               hasSkin == true || hasEye == true || hasProjectBrdf == true || hasCoating == true)))
            {
                return Fail(
                    error,
                    QStringLiteral("Use a positive cliff repeat on a metallic-roughness slot or zero for mesh UVs."));
            }
        }
        const QString emissionMode = scene.value(QStringLiteral("emission_mode")).toString();
        if (hasEmissionMode == true && emissionMode != QStringLiteral("physical") &&
            emissionMode != QStringLiteral("display_only"))
        {
            return Fail(error, QStringLiteral("Choose Physical, Display-only, or Inherited for the slot's emission."));
        }
        if (hasCoating == true && ValidateCoating(scene.value(QStringLiteral("coating")), error) == false)
        {
            return false;
        }
        if (hasHairCard == true)
        {
            if (hasCoating == true || hasProjectBrdf == true)
            {
                return Fail(error,
                            QStringLiteral("A hair card slot cannot also hold a coating or a project BRDF. Remove the "
                                           "hair card or use the inherited material."));
            }
            if (ValidateHairCard(scene.value(QStringLiteral("hair_card")), error) == false)
            {
                return false;
            }
        }
        if (hasSkin == true)
        {
            if (hasCoating == true || hasProjectBrdf == true || hasHairCard == true)
            {
                return Fail(error,
                            QStringLiteral("A skin slot cannot also hold a coating, a project BRDF or a hair card. "
                                           "Remove the skin or use the inherited material."));
            }
            if (ValidateSkin(scene.value(QStringLiteral("skin")), error) == false)
            {
                return false;
            }
        }
        if (hasEye == true)
        {
            if (hasCoating == true || hasProjectBrdf == true || hasHairCard == true || hasSkin == true)
            {
                return Fail(error, QStringLiteral("Use the inherited material before assigning a new eye model."));
            }
            QString invalidField;
            if (ReadWorldEye(scene.value(QStringLiteral("eye")).toObject(), invalidField, error) == false)
            {
                return false;
            }
        }
        if (hasProjectBrdf == true)
        {
            const QJsonObject binding = scene.value(QStringLiteral("project_brdf")).toObject();
            const QJsonValue roughness = binding.value(QStringLiteral("roughness"));
            if (binding.size() != (roughness.isUndefined() == true ? 1 : 2) ||
                ResourceId(binding.value(QStringLiteral("material")), QStringLiteral("material")) == false ||
                (roughness.isUndefined() == false &&
                 Value(MakeProjectBrdfRoughnessProperty(), roughness, error) == false))
            {
                return Fail(error, QStringLiteral("Assign a project BRDF and enter a valid roughness."));
            }
        }
        for (const auto& key :
             {QStringLiteral("basis"), QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            const auto placement = ScenePlacement(entity);
            const auto numbers = placement.value(key).toArray();
            if (placement.value(key).isArray() == false ||
                numbers.size() != (key == QStringLiteral("basis") ? BASIS_ELEMENT_COUNT : VECTOR_COMPONENT_COUNT))
            {
                return Fail(error, QStringLiteral("Invalid instance placement."));
            }
            for (const auto number : numbers)
            {
                const auto n = number.toDouble();
                if (number.isDouble() == false || foundation::math::IsFinite(n) == false || n < -MAX_PLACEMENT_VALUE ||
                    n > MAX_PLACEMENT_VALUE || (key == QStringLiteral("scale") && n <= 0) ||
                    (key == QStringLiteral("rotation") && (n < -360 || n > 360)))
                {
                    return Fail(error, QStringLiteral("Instance placement is outside its finite bounds."));
                }
            }
        }
        auto parent = scene.value(QStringLiteral("parent")).toString();
        QSet<QString> seen{entity.value(QStringLiteral("id")).toString()};
        while (parent.isEmpty() == false)
        {
            QJsonObject ancestor;
            for (const auto other : entities)
            {
                if (other.toObject().value(QStringLiteral("id")) == QJsonValue(parent))
                {
                    ancestor = other.toObject();
                    break;
                }
            }
            if (seen.contains(parent) || HasWorldSceneSlot(ancestor) == false)
            {
                return Fail(error, QStringLiteral("Scene parent is missing or forms a cycle."));
            }
            seen.insert(parent);
            parent = ReadWorldSceneSlot(ancestor).value(QStringLiteral("parent")).toString();
        }
    }
    // Each embedded grid and number list has its own limit. Together they can still
    // exceed the parser budget, so check the encoded candidate before publication.
    if ((hasAuthoredTerrainPayload == true || hasAuthoredNumberList == true) &&
        ValidateEncodedObject(encoded, MAX_BYTES, error) == false)
    {
        return Fail(error,
                    hasAuthoredTerrainPayload == true
                        ? QStringLiteral("This World exceeds its terrain document budget. Use smaller heightmaps "
                                         "or split the terrain between Worlds before retrying.")
                        : QStringLiteral("This World exceeds its document budget. Use shorter number lists "
                                         "or split the entities between Worlds before retrying."));
    }
    error.clear();
    return true;
}
bool WorldDocument::Load(const QByteArray& bytes, QString& error)
{
    QJsonObject candidate;
    WorldPlanarScreens screens;
    if (Decode(bytes, MAX_BYTES, candidate, error) == false ||
        validateCandidate(candidate, error, nullptr, &screens) == false)
    {
        return false;
    }
    mPlanarScreens = foundation::Move(screens);
    Draft_ = Saved_ = candidate;
    mHistory.Reset();
    mPropertySession = QSharedPointer<WorldPropertySession>::create();
    Loaded_ = true;
    return true;
}
bool WorldDocument::New(QString& error)
{
    QJsonObject candidate{{QStringLiteral("version"), 1},
                          {QStringLiteral("schema"), Schema_.value(QStringLiteral("id"))},
                          {QStringLiteral("entities"), QJsonArray{}}};
    if (Validate(candidate, error) == false)
    {
        return false;
    }
    mPlanarScreens.clear();
    Draft_ = Saved_ = candidate;
    mHistory.Reset();
    mPropertySession = QSharedPointer<WorldPropertySession>::create();
    Loaded_ = true;
    return true;
}
void WorldDocument::Clear()
{
    mPlanarScreens.clear();
    Draft_ = {};
    Saved_ = {};
    Schema_ = {};
    mProjectTags.clear();
    mIsBuiltInSchema = false;
    Loaded_ = false;
    mHistory.Reset();
    mPropertySession.clear();
    mDirectory.clear();
}
bool WorldDocument::commit(const QJsonObject& candidate, QString& outError, const char* name)
{
    WorldPlanarScreens screens;
    if (Loaded_ == false || validateCandidate(candidate, outError, nullptr, &screens) == false)
    {
        return false;
    }
    // A document keeps the version and AssetId it was opened with; nothing converts it implicitly.
    if (candidate.value(QStringLiteral("version")) != Draft_.value(QStringLiteral("version")) ||
        candidate.value(QStringLiteral("document")) != Draft_.value(QStringLiteral("document")))
    {
        return Fail(outError, QStringLiteral("The candidate changes the World's version or document identity."));
    }
    if (HasBuiltInSchema() == true)
    {
        const QJsonArray atmospheres = FindWorldAtmosphereEntities(candidate);
        if (atmospheres.size() > 1 && atmospheres.size() > FindWorldAtmosphereEntities(Draft_).size())
        {
            return Fail(outError,
                        QStringLiteral("A World supports one Atmosphere. Edit or delete %1 first.")
                            .arg(atmospheres.first().toObject().value(QStringLiteral("name")).toString()));
        }
    }
    if (candidate == Draft_)
    {
        outError.clear();
        return true;
    }
    if (mHistory.Commit(Draft_, candidate, false, name) == false)
    {
        return Fail(outError, QStringLiteral("History revision exhausted; save and reopen."));
    }
    mPlanarScreens = foundation::Move(screens);
    Draft_ = candidate;
    return true;
}
bool WorldDocument::replaceEntity(const QJsonObject& entity, QString& outError, const char* name)
{
    auto entities = Draft_.value(QStringLiteral("entities")).toArray();
    for (foundation::int32 i = 0; i < entities.size(); ++i)
    {
        const QJsonObject previous = entities[i].toObject();
        if (GetEntityKey(previous) == GetEntityKey(entity))
        {
            entities[i] = entity;
            QJsonObject candidate = Draft_;
            candidate.insert(QStringLiteral("entities"), entities);
            if (HasBuiltInSchema() == true)
            {
                // Every Earth light shares the World's one date, time and location.
                LiftWorldEarthObserver(Draft_, i, candidate);
            }
            return commit(candidate, outError, name);
        }
    }
    return Fail(outError, QStringLiteral("Entity no longer exists."));
}
bool WorldDocument::CreateEntity(const foundation::identity::EntropySource& entropy,
                                 QString& outError,
                                 const QString& name,
                                 QString& outId,
                                 const QJsonObject& initialComponents,
                                 const char* commandName)
{
    const bool hasUuidRecords = HasUuidRecords();
    const bool isWorldDemo = Schema_.value(QStringLiteral("id")) == QJsonValue(GetWorldDemoSchemaId());
    QString fresh;
    if (hasUuidRecords == true)
    {
        if (TryMintObjectUuid(entropy, outError, Draft_, fresh) == false)
        {
            return false;
        }
    }
    else if (TryGenerateEntityId(entropy, isWorldDemo, fresh) == false)
    {
        return Fail(outError, DescribeEntropyUnavailable());
    }
    QJsonObject components;
    for (const auto value : Schema_.value(QStringLiteral("components")).toArray())
    {
        const auto c = value.toObject();
        if (c.value(QStringLiteral("required")).toBool())
        {
            components.insert(c.value(QStringLiteral("id")).toString(), Defaults(c));
        }
    }
    for (QJsonObject::const_iterator entry = initialComponents.constBegin(); entry != initialComponents.constEnd();
         ++entry)
    {
        components.insert(entry.key(), entry.value());
    }
    auto candidate = Draft_;
    auto entities = candidate.value(QStringLiteral("entities")).toArray();
    QJsonObject entity{{QStringLiteral("name"), name}, {QStringLiteral("components"), components}};
    entity.insert(GetKeyMember(hasUuidRecords), fresh);
    if (hasUuidRecords == true)
    {
        entity.insert(QStringLiteral("label"), MakeUniqueLabel(Draft_, name));
    }
    entities.append(entity);
    candidate.insert(QStringLiteral("entities"), entities);
    if (commit(candidate, outError, commandName) == false)
    {
        return false;
    }
    outId = foundation::Move(fresh);
    return true;
}
bool WorldDocument::DuplicateEntity(const foundation::identity::EntropySource& entropy,
                                    QString& outError,
                                    const QString& source,
                                    QString& outId)
{
    auto entity = Entity(source);
    if (entity.isEmpty())
    {
        return Fail(outError, QStringLiteral("Select an entity to duplicate."));
    }
    const bool hasUuidRecords = HasUuidRecords();
    const bool isWorldDemo = Schema_.value(QStringLiteral("id")) == QJsonValue(GetWorldDemoSchemaId());
    QString fresh;
    if (hasUuidRecords == true)
    {
        if (TryMintObjectUuid(entropy, outError, Draft_, fresh) == false)
        {
            return false;
        }
    }
    else if (TryGenerateEntityId(entropy, isWorldDemo, fresh) == false)
    {
        return Fail(outError, DescribeEntropyUnavailable());
    }
    auto components = entity.value(QStringLiteral("components")).toObject();
    for (auto c = components.begin(); c != components.end(); ++c)
    {
        auto props = c.value().toObject();
        for (const auto value : Component(c.key()).value(QStringLiteral("properties")).toArray())
        {
            const auto p = value.toObject();
            const auto key = p.value(QStringLiteral("id")).toString();
            if (p.value(QStringLiteral("type")) == QJsonValue(QStringLiteral("entity")) &&
                props.value(key) == QJsonValue(source))
            {
                props.insert(key, fresh);
            }
        }
        if (c.key() == QStringLiteral("light") && props.value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true &&
            props.value(WORLD_LIGHT_FIXTURE_MESH).toString().isEmpty() == false)
        {
            // The copy stays on the original lamp, whose glow already follows the original light.
            props.insert(WORLD_LIGHT_FIXTURE_GLOW, false);
        }
        c.value() = props;
    }
    entity.insert(GetKeyMember(hasUuidRecords), fresh);
    auto copyName = entity.value(QStringLiteral("name")).toString();
    while (copyName.toUtf8().size() > 123)
    {
        copyName.chop(copyName.back().isLowSurrogate() ? 2 : 1);
    }
    entity.insert(QStringLiteral("name"), copyName + QStringLiteral(" copy"));
    if (hasUuidRecords == true)
    {
        entity.insert(QStringLiteral("label"), MakeUniqueLabel(Draft_, copyName + QStringLiteral(" copy")));
    }
    entity.insert(QStringLiteral("components"), components);
    auto candidate = Draft_;
    auto entities = candidate.value(QStringLiteral("entities")).toArray();
    entities.append(entity);
    candidate.insert(QStringLiteral("entities"), entities);
    if (commit(candidate, outError, "Duplicate Entity") == false)
    {
        return false;
    }
    outId = foundation::Move(fresh);
    return true;
}
bool WorldDocument::DuplicateEntities(const foundation::identity::EntropySource& entropy,
                                      const QStringList& sources,
                                      QStringList& outIds,
                                      QString& outError)
{
    QStringList uniqueSources = sources;
    uniqueSources.removeDuplicates();
    if (uniqueSources.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("Select entities to duplicate."));
    }
    WorldDocument candidate = *this;
    QStringList copies;
    for (const QString& source : uniqueSources)
    {
        QString copy;
        if (candidate.DuplicateEntity(entropy, outError, source, copy) == false)
        {
            return false;
        }
        copies.append(copy);
    }
    QJsonObject draft = candidate.Draft();
    QJsonArray entities = draft.value(QStringLiteral("entities")).toArray();
    for (foundation::int32 index = 0; index < entities.size(); ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (copies.contains(GetEntityKey(entity)) == false)
        {
            continue;
        }
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        for (QJsonObject::iterator component = components.begin(); component != components.end(); ++component)
        {
            QJsonObject properties = component.value().toObject();
            for (const QJsonValue value : Component(component.key()).value(QStringLiteral("properties")).toArray())
            {
                const QJsonObject property = value.toObject();
                const QString key = property.value(QStringLiteral("id")).toString();
                const foundation::isize sourceIndex = uniqueSources.indexOf(properties.value(key).toString());
                if (property.value(QStringLiteral("type")) == QJsonValue(QStringLiteral("entity")) && sourceIndex >= 0)
                {
                    properties.insert(key, copies[sourceIndex]);
                }
            }
            if (component.key() == QStringLiteral("light"))
            {
                // A lamp copied with its light keeps the link that DuplicateEntity clears for a lone light.
                const QJsonObject original = Entity(uniqueSources[copies.indexOf(GetEntityKey(entity))])
                                                 .value(QStringLiteral("components"))
                                                 .toObject()
                                                 .value(component.key())
                                                 .toObject();
                if (original.value(WORLD_LIGHT_FIXTURE_GLOW).toBool() == true &&
                    original.value(WORLD_LIGHT_FIXTURE_MESH) != properties.value(WORLD_LIGHT_FIXTURE_MESH))
                {
                    properties.insert(WORLD_LIGHT_FIXTURE_GLOW, true);
                }
            }
            component.value() = properties;
        }
        entity.insert(QStringLiteral("components"), components);
        QJsonObject scene = ReadWorldSceneSlot(entity);
        const foundation::isize parentIndex = uniqueSources.indexOf(scene.value(QStringLiteral("parent")).toString());
        if (scene.isEmpty() == false && parentIndex >= 0)
        {
            scene.insert(QStringLiteral("parent"), copies[parentIndex]);
            WriteWorldSceneSlot(entity, scene);
        }
        entities[index] = entity;
    }
    draft.insert(QStringLiteral("entities"), entities);
    if (commit(draft, outError, sources.size() == 1 ? "Duplicate Entity" : "Duplicate Entities") == false)
    {
        return false;
    }
    outIds = copies;
    return true;
}
bool WorldDocument::RemoveEntities(const QStringList& ids, QString& outError)
{
    if (ids.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("Select entities to delete."));
    }
    for (const QString& id : ids)
    {
        if (Entity(id).isEmpty() == true)
        {
            return Fail(outError, QStringLiteral("Entity no longer exists."));
        }
    }
    QJsonObject candidate = Draft_;
    QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
    for (foundation::int32 index = static_cast<foundation::int32>(entities.size()); index > 0; --index)
    {
        if (ids.contains(GetEntityKey(entities[index - 1].toObject())) == true)
        {
            entities.removeAt(index - 1);
        }
    }
    candidate.insert(QStringLiteral("entities"), entities);
    return commit(candidate, outError, ids.size() == 1 ? "Delete Entity" : "Delete Entities");
}
bool WorldDocument::RemoveEntity(const QString& id, QString& error)
{
    auto entities = Draft_.value(QStringLiteral("entities")).toArray();
    for (foundation::int32 i = 0; i < entities.size(); ++i)
    {
        if (GetEntityKey(entities[i].toObject()) == id)
        {
            entities.removeAt(i);
            auto candidate = Draft_;
            candidate.insert(QStringLiteral("entities"), entities);
            return commit(candidate, error, "Delete Entity");
        }
    }
    return Fail(error, QStringLiteral("Select an entity to delete."));
}
bool WorldDocument::RenameEntity(const QString& id, QString& error, const QString& name)
{
    auto e = Entity(id);
    if (e.isEmpty())
    {
        return Fail(error, QStringLiteral("Entity no longer exists."));
    }
    e.insert(QStringLiteral("name"), name);
    return replaceEntity(e, error, "Rename Entity");
}
bool WorldDocument::Attach(const QString& entity, QString& outError, const QString& component)
{
    return AttachToEntities({entity}, outError, component);
}
bool WorldDocument::AttachToEntities(const QStringList& ids, QString& outError, const QString& component)
{
    const QJsonObject definition = Component(component);
    const QString unavailable = QStringLiteral("Choose an available component and entity.");
    if (ids.isEmpty() == true || definition.isEmpty() == true)
    {
        return Fail(outError, unavailable);
    }
    QSet<QString> remaining(ids.cbegin(), ids.cend());
    QJsonArray entities = Draft_.value(QStringLiteral("entities")).toArray();
    const QJsonObject defaults = Defaults(definition);
    for (qsizetype index = 0; index < entities.size() && remaining.isEmpty() == false; ++index)
    {
        QJsonObject entity = entities[index].toObject();
        if (remaining.remove(GetEntityKey(entity)) == false)
        {
            continue;
        }
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        if (HasBuiltInSchema() == true && component == GetWorldRenderableComponentId() &&
            ReadWorldRenderable(entity).Source == WorldRenderableSource::ImportedMesh)
        {
            return Fail(outError, QStringLiteral("The imported mesh already has a Renderable. Edit it in Properties."));
        }
        if (components.contains(component) == true)
        {
            return Fail(outError, unavailable);
        }
        components.insert(component, defaults);
        entity.insert(QStringLiteral("components"), components);
        entities[index] = entity;
    }
    if (remaining.isEmpty() == false)
    {
        return Fail(outError, unavailable);
    }
    QJsonObject candidate = Draft_;
    candidate.insert(QStringLiteral("entities"), entities);
    return commit(candidate, outError, ids.size() == 1 ? "Add Component" : "Add Component to Entities");
}
bool WorldDocument::Detach(const QString& entity, QString& error, const QString& component)
{
    auto e = Entity(entity);
    auto components = e.value(QStringLiteral("components")).toObject();
    if (e.isEmpty() || components.contains(component) == false)
    {
        return Fail(error, QStringLiteral("Component no longer exists."));
    }
    if (component == GetWorldRenderableComponentId() && GetWorldSceneSlotRecord(e) == WorldSceneSlotRecord::Renderable)
    {
        return Fail(error,
                    QStringLiteral("This Renderable holds the entity's imported mesh. Hide the mesh, or delete the "
                                   "entity to remove it."));
    }
    components.remove(component);
    e.insert(QStringLiteral("components"), components);
    return replaceEntity(e, error, "Remove Component");
}
bool WorldDocument::Edit(const QString& entity,
                         const QJsonObject& components,
                         const QString& name,
                         QString& error,
                         const QJsonObject* sceneOrNull,
                         const char* commandNameOrNull)
{
    auto e = Entity(entity);
    if (e.isEmpty())
    {
        return Fail(error, QStringLiteral("Entity no longer exists."));
    }
    // An inspector transaction that only changes the display name reads as a rename in Undo and History.
    const char* commandName = commandNameOrNull;
    if (commandName == nullptr)
    {
        const bool isRenameOnly = e.value(QStringLiteral("name")).toString() != name &&
                                  e.value(QStringLiteral("components")).toObject() == components &&
                                  (sceneOrNull == nullptr || ReadWorldSceneSlot(e) == *sceneOrNull);
        commandName = isRenameOnly == true ? "Rename Entity" : "Edit Properties";
    }
    e.insert(QStringLiteral("name"), name);
    const bool hasCanonicalSlot = GetWorldSceneSlotRecord(e) == WorldSceneSlotRecord::Renderable;
    if (sceneOrNull != nullptr && hasCanonicalSlot == true)
    {
        // The canonical slot is the Renderable component: write the slot's edits there, with its visibility.
        const QString renderable = GetWorldRenderableComponentId();
        const QJsonValue shown = components.value(renderable).toObject().value(QStringLiteral("visible"));
        const QJsonValue stored = e.value(QStringLiteral("components"))
                                      .toObject()
                                      .value(renderable)
                                      .toObject()
                                      .value(QStringLiteral("visible"));
        QJsonObject edited = components;
        edited.insert(renderable,
                      MakeWorldImportedRenderable(*sceneOrNull, (shown.isBool() == true ? shown : stored).toBool()));
        e.insert(QStringLiteral("components"), edited);
    }
    else
    {
        e.insert(QStringLiteral("components"), components);
        if (sceneOrNull != nullptr)
        {
            // A legacy slot stays in its scene member, beside any inactive Renderable values.
            e.insert(QStringLiteral("scene"), *sceneOrNull);
        }
    }
    return replaceEntity(e, error, commandName);
}
bool WorldDocument::ImportScene(const QJsonObject& level,
                                QString& outError,
                                const QJsonArray& generatedEntities,
                                const QJsonObject& importPlan)
{
    if (HasUuidRecords() == true)
    {
        return Fail(outError, QStringLiteral("Version-2 World records do not support the scene extension yet."));
    }
    if (level.value(QStringLiteral("objects")).isArray() == false)
    {
        return Fail(outError, QStringLiteral("Missing imported instances."));
    }
    auto candidate = Draft_;
    auto entities = candidate.value(QStringLiteral("entities")).toArray();
    for (const auto value : level.value(QStringLiteral("objects")).toArray())
    {
        const auto object = value.toObject();
        const auto id = object.value(QStringLiteral("id")).toString();
        if (Entity(id).isEmpty() == false)
        {
            if (ReadWorldRenderable(Entity(id)).Source != WorldRenderableSource::ImportedMesh)
            {
                return Fail(outError, QStringLiteral("An imported ID collides with an existing gameplay entity."));
            }
            continue; // Existing entities and all their edits remain authoritative; the plan refreshes their source.
        }
        const auto transform = object.value(QStringLiteral("transform")).toArray();
        if (transform.size() != 12)
        {
            return Fail(outError, QStringLiteral("Invalid imported affine transform."));
        }
        QJsonArray basis, position;
        for (foundation::int32 i = 0; i < 12; ++i)
        {
            if (i < 9)
            {
                basis.append(transform[i]);
            }
            else
            {
                position.append(transform[i]);
            }
        }
        QJsonObject components;
        for (const auto definition : Schema_.value(QStringLiteral("components")).toArray())
        {
            const auto c = definition.toObject();
            if (c.value(QStringLiteral("required")).toBool())
            {
                components.insert(c.value(QStringLiteral("id")).toString(), Defaults(c));
            }
        }
        QJsonObject instance{{QStringLiteral("mesh"), object.value(QStringLiteral("mesh"))},
                             {QStringLiteral("material"), object.value(QStringLiteral("material"))},
                             {QStringLiteral("parent"), object.value(QStringLiteral("parent"))},
                             {QStringLiteral("basis"), basis}};
        if (object.contains(QStringLiteral("coating")) == true)
        {
            instance.insert(QStringLiteral("coating"), object.value(QStringLiteral("coating")));
        }
        if (object.contains(QStringLiteral("project_brdf")) == true)
        {
            instance.insert(QStringLiteral("project_brdf"), object.value(QStringLiteral("project_brdf")));
        }
        if (object.contains(QStringLiteral("hair_card")) == true)
        {
            instance.insert(QStringLiteral("hair_card"), object.value(QStringLiteral("hair_card")));
        }
        if (object.contains(QStringLiteral("skin")) == true)
        {
            instance.insert(QStringLiteral("skin"), object.value(QStringLiteral("skin")));
        }
        if (object.contains(QStringLiteral("eye")) == true)
        {
            instance.insert(QStringLiteral("eye"), object.value(QStringLiteral("eye")));
        }
        if (object.contains(QStringLiteral("cliff_repeat_metres")) == true)
        {
            instance.insert(QStringLiteral("cliff_repeat_metres"), object.value(QStringLiteral("cliff_repeat_metres")));
        }
        if (object.contains(QStringLiteral("emission_mode")) == true)
        {
            instance.insert(QStringLiteral("emission_mode"), object.value(QStringLiteral("emission_mode")));
        }
        if (object.contains(QStringLiteral("source_node")) == true)
        {
            instance.insert(QStringLiteral("source_node"), object.value(QStringLiteral("source_node")));
        }
        const auto binding = Schema_.value(QStringLiteral("scene_transform")).toObject();
        if (binding.isEmpty())
        {
            instance.insert(QStringLiteral("position"), position);
            instance.insert(QStringLiteral("rotation"), QJsonArray{0, 0, 0});
            instance.insert(QStringLiteral("scale"), QJsonArray{1, 1, 1});
        }
        else
        {
            const auto component = binding.value(QStringLiteral("component")).toString();
            auto values = components.value(component).toObject();
            for (const auto& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
            {
                const auto axes = binding.value(key).toArray();
                for (foundation::int32 axis = 0; axis < 3; ++axis)
                {
                    values.insert(axes[axis].toString(),
                                  key == QStringLiteral("position")
                                      ? position[axis]
                                      : QJsonValue(key == QStringLiteral("scale") ? 1 : 0));
                }
            }
            components.insert(component, values);
        }
        QJsonObject entity{{QStringLiteral("id"), id}, {QStringLiteral("name"), object.value(QStringLiteral("name"))}};
        if (HasBuiltInSchema() == true && binding.isEmpty() == true)
        {
            // A default World writes the canonical Renderable; custom schemas keep their scene member and bindings.
            components.insert(GetWorldRenderableComponentId(), MakeWorldImportedRenderable(instance, true));
        }
        else
        {
            entity.insert(QStringLiteral("scene"), instance);
        }
        entity.insert(QStringLiteral("components"), components);
        entities.append(entity);
    }
    if (ApplyImportPlan(*this, importPlan, entities, outError) == false)
    {
        return false;
    }
    auto metadata = level;
    metadata.remove(QStringLiteral("objects"));
    const QJsonValue sharedCoatings = metadata.value(QStringLiteral("shared_coatings"));
    metadata.remove(QStringLiteral("shared_coatings"));
    if (sharedCoatings.isUndefined() == false)
    {
        candidate.insert(QStringLiteral("shared_coatings"), sharedCoatings);
    }
    for (const QJsonValue value : generatedEntities)
    {
        const QJsonObject entity = value.toObject();
        if (Entity(entity.value(QStringLiteral("id")).toString()).isEmpty() == true)
        {
            entities.append(entity);
        }
    }
    candidate.insert(QStringLiteral("scene"), metadata);
    candidate.insert(QStringLiteral("entities"), entities);
    return commit(candidate, outError, "Import Scene");
}
bool WorldDocument::MapSceneMaterial(const QString& source, const QString& replacement, QString& outError)
{
    QJsonObject scene = Draft_.value(QStringLiteral("scene")).toObject();
    if (scene.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("Import a scene before mapping a material."));
    }
    QJsonObject mappings = scene.value(QStringLiteral("material_mappings")).toObject();
    mappings.insert(source, replacement);
    scene.insert(QStringLiteral("material_mappings"), mappings);
    QJsonObject candidate = Draft_;
    candidate.insert(QStringLiteral("scene"), scene);
    return commit(candidate, outError, "Replace Material");
}

QString WorldDocument::GetInheritedMaterialId(const QJsonObject& placement) const
{
    return GetMappedMaterialId(placement, Draft_.value(QStringLiteral("scene")).toObject());
}

QString WorldDocument::GetMaterialResourceId(const QJsonObject& placement, const QJsonObject& level)
{
    const QJsonObject binding = placement.value(QStringLiteral("project_brdf")).toObject();
    return binding.isEmpty() == false ? binding.value(QStringLiteral("material")).toString()
                                      : GetMappedMaterialId(placement, level);
}

QString WorldDocument::GetMaterialResourceId(const QJsonObject& placement) const
{
    return GetMaterialResourceId(placement, Draft_.value(QStringLiteral("scene")).toObject());
}

QJsonObject WorldDocument::GetSharedCoating(const QString& material) const
{
    return Draft_.value(QStringLiteral("shared_coatings")).toObject().value(material).toObject();
}

bool WorldDocument::SetSharedCoating(const QString& material, const QJsonObject& coating, QString& outError)
{
    QJsonObject candidate = Draft_;
    QJsonObject instances = candidate.value(QStringLiteral("shared_coatings")).toObject();
    instances.insert(material, coating);
    candidate.insert(QStringLiteral("shared_coatings"), instances);
    return commit(candidate, outError, "Edit Shared Coating");
}

bool WorldDocument::DefineSceneMaterial(const QString& source, const QJsonObject& definition, QString& outError)
{
    QJsonObject scene = Draft_.value(QStringLiteral("scene")).toObject();
    if (scene.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("Import a scene before creating a material."));
    }
    QJsonObject definitions = scene.value(QStringLiteral("material_definitions")).toObject();
    if (definitions.value(source).toObject() == definition)
    {
        return true;
    }
    const bool isEditing = definitions.contains(source);
    definitions.insert(source, definition);
    scene.insert(QStringLiteral("material_definitions"), definitions);
    QJsonObject candidate = Draft_;
    candidate.insert(QStringLiteral("scene"), scene);
    return commit(candidate, outError, isEditing == true ? "Edit Created Material" : "Create Material");
}

QJsonObject WorldDocument::GetSceneMaterialDefinition(const QString& material) const
{
    return Draft_.value(QStringLiteral("scene"))
        .toObject()
        .value(QStringLiteral("material_definitions"))
        .toObject()
        .value(material)
        .toObject();
}

bool WorldDocument::SetSceneStartView(const QJsonObject& camera, QString& outError, const char* commandName)
{
    QJsonObject scene = Draft_.value(QStringLiteral("scene")).toObject();
    if (scene.isEmpty() == true)
    {
        return Fail(outError, QStringLiteral("This World has no imported scene to start from."));
    }
    scene.insert(QStringLiteral("camera"), camera);
    QJsonObject candidate = Draft_;
    candidate.insert(QStringLiteral("scene"), scene);
    return commit(candidate, outError, commandName);
}
LightSwitchSet WorldDocument::GetLightSwitches() const
{
    LightSwitchSet switches;
    for (const QJsonValue entry : Draft_.value(QStringLiteral("disabled_lights")).toArray())
    {
        LightSourceKey key;
        // Validation admitted every entry; an unreadable one cannot occur in a loaded draft.
        if (TryReadLightSwitch(entry, key) == true)
        {
            switches.Disabled.append(key);
        }
    }
    NormalizeLightSwitches(switches);
    return switches;
}
bool WorldDocument::SetLightSwitches(const LightSwitchSet& switches,
                                     const QJsonObject& lightBinding,
                                     const QVector<WorldLightEnable>& worldLights,
                                     QString& outError)
{
    LightSwitchSet normalized = switches;
    NormalizeLightSwitches(normalized);
    if (normalized.Disabled.isEmpty() == false && Draft_.contains(QStringLiteral("scene")) == false)
    {
        return Fail(outError, QStringLiteral("This World has no imported scene whose lights could be switched."));
    }
    QJsonObject candidate = Draft_;
    if (worldLights.isEmpty() == false)
    {
        const QString component = lightBinding.value(QStringLiteral("component")).toString();
        const QString property =
            lightBinding.value(QStringLiteral("properties")).toObject().value(QStringLiteral("enabled")).toString();
        if (component.isEmpty() == true || property.isEmpty() == true)
        {
            return Fail(outError, QStringLiteral("This World binds no light component to switch."));
        }
        QJsonArray entities = candidate.value(QStringLiteral("entities")).toArray();
        for (const WorldLightEnable& light : worldLights)
        {
            qsizetype found = -1;
            for (qsizetype i = 0; i < entities.size(); ++i)
            {
                if (GetEntityKey(entities[i].toObject()) == light.EntityKey)
                {
                    found = i;
                    break;
                }
            }
            QJsonObject entity = found >= 0 ? entities[found].toObject() : QJsonObject{};
            QJsonObject components = entity.value(QStringLiteral("components")).toObject();
            if (found < 0 || components.value(component).isObject() == false)
            {
                return Fail(outError, QStringLiteral("A switched light entity no longer exists. Nothing was changed."));
            }
            QJsonObject values = components.value(component).toObject();
            values.insert(property, light.IsEnabled);
            components.insert(component, values);
            entity.insert(QStringLiteral("components"), components);
            entities[found] = entity;
        }
        candidate.insert(QStringLiteral("entities"), entities);
    }
    if (normalized.Disabled.isEmpty() == true)
    {
        candidate.remove(QStringLiteral("disabled_lights"));
    }
    else
    {
        QJsonArray entries;
        for (const LightSourceKey& key : normalized.Disabled)
        {
            entries.append(QJsonObject{{QStringLiteral("kind"), GetLightSourceKindName(key.Kind)},
                                       {QStringLiteral("source"), FormatLightSourceId(key.SourceId)}});
        }
        candidate.insert(QStringLiteral("disabled_lights"), entries);
    }
    return commit(candidate, outError, "Switch Lights");
}
bool WorldDocument::SetScatterGeneration(const QJsonValue& member, QString& outError)
{
    QJsonObject candidate = Draft_;
    if (member.isUndefined() == true)
    {
        candidate.remove(WORLD_SCATTER_GENERATION);
    }
    else
    {
        candidate.insert(WORLD_SCATTER_GENERATION, member);
    }
    return commit(candidate, outError, "Edit Scatter");
}
bool WorldDocument::SetMapAreas(const QJsonValue& member, QString& outError, const char* commandName)
{
    QJsonObject candidate = Draft_;
    if (member.isUndefined() == true)
    {
        candidate.remove(WORLD_MAP_AREAS);
    }
    else
    {
        candidate.insert(WORLD_MAP_AREAS, member);
    }
    return commit(candidate, outError, commandName);
}
bool WorldDocument::SetAmbienceZones(const QJsonObject& member, QString& outError)
{
    QJsonObject candidate = Draft_;
    if (member.isEmpty() == true)
    {
        candidate.remove(WORLD_AMBIENCE_ZONES);
    }
    else
    {
        candidate.insert(WORLD_AMBIENCE_ZONES, member);
    }
    return commit(candidate, outError, "Edit Ambience Zones");
}
bool WorldDocument::SetRain(const QJsonObject& settings, QString& outError)
{
    QJsonObject candidate = Draft_;
    candidate.insert(WORLD_RAIN, settings);
    return commit(candidate, outError, "Edit Rain");
}

bool WorldDocument::SetClimate(const QJsonValue& climate, QString& outError, bool shouldRemoveWeatherStart)
{
    QJsonObject candidate = Draft_;
    if (climate.isUndefined() == true)
    {
        candidate.remove(WORLD_CLIMATE);
    }
    else if (climate.isObject() == false)
    {
        return Fail(outError, QStringLiteral("World climate: choose a climate object or remove the climate."));
    }
    else
    {
        candidate.insert(WORLD_CLIMATE, ReviseWorldClimate(Draft_.value(WORLD_CLIMATE), climate.toObject()));
    }
    if (shouldRemoveWeatherStart == true)
    {
        candidate.remove(WORLD_WEATHER_START);
    }
    return commit(candidate, outError, "Edit Climate");
}
bool WorldDocument::CanKeepWeatherStart(const QJsonValue& climate) const
{
    if (Draft_.contains(WORLD_WEATHER_START) == false)
    {
        return true;
    }
    QJsonObject candidate = Draft_;
    if (climate.isUndefined() == true)
    {
        candidate.remove(WORLD_CLIMATE);
    }
    else
    {
        candidate.insert(WORLD_CLIMATE, climate);
    }
    gameplay::weather::WeatherSimulation simulation;
    QString error;
    return TryMountWorldStartWeather(candidate, simulation, error);
}
bool WorldDocument::SetEnvironmentStart(const WorldEnvironmentState& state, QString& outError)
{
    QJsonObject candidate = Draft_;
    const QJsonValue start = MakeWorldWeatherStart(state.Weather);
    if (candidate.contains(WORLD_CLIMATE) == false || start.isUndefined() == true)
    {
        candidate.remove(WORLD_WEATHER_START);
    }
    else
    {
        candidate.insert(WORLD_WEATHER_START, start);
    }
    SetWorldEarthTime(state.UtcDays, candidate);
    return commit(candidate, outError, "Set Starting Environment");
}
bool WorldDocument::ClearWeatherStart(QString& outError)
{
    QJsonObject candidate = Draft_;
    candidate.remove(WORLD_WEATHER_START);
    return commit(candidate, outError, "Clear Starting Weather");
}
bool WorldDocument::SetEnvironmentComparison(const WorldEnvironmentComparison& comparison,
                                             QString& outError,
                                             const char* commandName)
{
    QJsonObject candidate = Draft_;
    const QJsonValue member = MakeWorldEnvironmentComparison(comparison);
    if (member.isUndefined() == true)
    {
        candidate.remove(WORLD_ENVIRONMENT_COMPARISON);
    }
    else
    {
        candidate.insert(WORLD_ENVIRONMENT_COMPARISON, member);
    }
    return commit(candidate, outError, commandName);
}
QJsonObject WorldDocument::ScenePlacement(const QJsonObject& entity) const
{
    WorldRenderable renderable = ReadWorldRenderable(entity);
    if (renderable.Source != WorldRenderableSource::ImportedMesh)
    {
        return {};
    }
    QJsonObject scene = foundation::Move(renderable.Properties);
    const QJsonObject binding = Schema_.value(QStringLiteral("scene_transform")).toObject();
    if (binding.isEmpty() == false && scene.isEmpty() == false)
    {
        const auto values = entity.value(QStringLiteral("components"))
                                .toObject()
                                .value(binding.value(QStringLiteral("component")).toString())
                                .toObject();
        for (const auto& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            QJsonArray axes;
            for (const auto property : binding.value(key).toArray())
            {
                axes.append(values.value(property.toString()));
            }
            scene.insert(key, axes);
        }
    }
    return scene;
}
QJsonObject WorldDocument::MakeDraftWithoutScenePlacements() const
{
    const QJsonObject binding = Schema_.value(QStringLiteral("scene_transform")).toObject();
    const QString component = binding.value(QStringLiteral("component")).toString();
    QJsonArray entities = Draft_.value(QStringLiteral("entities")).toArray();
    for (qsizetype i = 0; i < entities.size(); ++i)
    {
        QJsonObject entity = entities[i].toObject();
        QJsonObject scene = ReadWorldSceneSlot(entity);
        if (scene.isEmpty() == true)
        {
            continue;
        }
        for (const QString& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            scene.remove(key);
        }
        WriteWorldSceneSlot(entity, scene);
        QJsonObject components = entity.value(QStringLiteral("components")).toObject();
        QJsonObject values = components.value(component).toObject();
        for (const QString& key : {QStringLiteral("position"), QStringLiteral("rotation"), QStringLiteral("scale")})
        {
            for (const QJsonValue property : binding.value(key).toArray())
            {
                values.remove(property.toString());
            }
        }
        if (components.contains(component) == true)
        {
            components.insert(component, values);
            entity.insert(QStringLiteral("components"), components);
        }
        entities[i] = entity;
    }
    QJsonObject draft = Draft_;
    draft.insert(QStringLiteral("entities"), entities);
    return draft;
}
foundation::math::Quaternion WorldDocument::MakeScenePlacementRotation(const QJsonArray& degrees) noexcept
{
    namespace math = foundation::math;
    math::Quaternion rotationX;
    math::Quaternion rotationY;
    math::Quaternion rotationZ;
    static_cast<void>(
        math::TryFromAxisAngle({1, 0, 0},
                               math::DegreesToRadians(static_cast<foundation::float32>(degrees.at(0).toDouble())),
                               rotationX));
    static_cast<void>(
        math::TryFromAxisAngle({0, 1, 0},
                               math::DegreesToRadians(static_cast<foundation::float32>(degrees.at(1).toDouble())),
                               rotationY));
    static_cast<void>(
        math::TryFromAxisAngle({0, 0, 1},
                               math::DegreesToRadians(static_cast<foundation::float32>(degrees.at(2).toDouble())),
                               rotationZ));
    math::Quaternion rotationMesh;
    static_cast<void>(math::TryNormalize(rotationZ * rotationY * rotationX, rotationMesh));
    return rotationMesh;
}

foundation::math::Affine3 WorldDocument::MakeSceneMeshToParent(const QJsonObject& placement) noexcept
{
    return MakeSceneMeshToParent(placement,
                                 MakeScenePlacementRotation(placement.value(QStringLiteral("rotation")).toArray()));
}

foundation::math::Affine3 WorldDocument::MakeSceneMeshToParent(const QJsonObject& placement,
                                                               foundation::math::Quaternion rotationMesh) noexcept
{
    namespace math = foundation::math;
    const QJsonArray basis = placement.value(QStringLiteral("basis")).toArray();
    const QJsonArray position = placement.value(QStringLiteral("position")).toArray();
    const QJsonArray scale = placement.value(QStringLiteral("scale")).toArray();
    const auto read = [](const QJsonArray& values, qsizetype index) noexcept {
        return static_cast<foundation::float32>(values.at(index).toDouble());
    };
    constexpr qsizetype AXIS_COUNT = 3;
    math::Affine3 importedMeshToParent;
    for (qsizetype column = 0; column < AXIS_COUNT; ++column)
    {
        const qsizetype first = column * AXIS_COUNT;
        importedMeshToParent.Columns[column] = {read(basis, first), read(basis, first + 1), read(basis, first + 2)};
    }
    math::TransformTRS adjustmentMesh;
    adjustmentMesh.Rotation = rotationMesh;
    adjustmentMesh.Scale = {read(scale, 0), read(scale, 1), read(scale, 2)};
    math::Affine3 meshToParent = math::Compose(importedMeshToParent, math::ToAffine3(adjustmentMesh));
    meshToParent.Translation = {read(position, 0), read(position, 1), read(position, 2)};
    return meshToParent;
}
namespace
{
/// Level object of an entity with the given ScenePlacement().
QJsonObject MakeSceneLevelObject(const QJsonObject& entity, const QJsonObject& scene)
{
    const QJsonArray position = scene.value(QStringLiteral("position")).toArray();
    const foundation::math::Affine3 affine = WorldDocument::MakeSceneMeshToParent(scene);
    QJsonArray transform;
    for (const foundation::math::Vector3& column : affine.Columns)
    {
        transform.append(static_cast<foundation::float64>(column.X));
        transform.append(static_cast<foundation::float64>(column.Y));
        transform.append(static_cast<foundation::float64>(column.Z));
    }
    for (const QJsonValue number : position)
    {
        transform.append(number);
    }
    QJsonObject object{{QStringLiteral("id"), entity.value(QStringLiteral("id"))},
                       {QStringLiteral("name"), entity.value(QStringLiteral("name"))},
                       {QStringLiteral("parent"), scene.value(QStringLiteral("parent"))},
                       {QStringLiteral("mesh"), scene.value(QStringLiteral("mesh"))},
                       {QStringLiteral("material"), scene.value(QStringLiteral("material"))},
                       {QStringLiteral("transform"), transform}};
    if (scene.contains(QStringLiteral("coating")) == true)
    {
        object.insert(QStringLiteral("coating"), scene.value(QStringLiteral("coating")));
    }
    if (scene.contains(QStringLiteral("project_brdf")) == true)
    {
        object.insert(QStringLiteral("project_brdf"), scene.value(QStringLiteral("project_brdf")));
    }
    if (scene.contains(QStringLiteral("hair_card")) == true)
    {
        object.insert(QStringLiteral("hair_card"), scene.value(QStringLiteral("hair_card")));
    }
    if (scene.contains(QStringLiteral("skin")) == true)
    {
        object.insert(QStringLiteral("skin"), scene.value(QStringLiteral("skin")));
    }
    if (scene.contains(QStringLiteral("eye")) == true)
    {
        object.insert(QStringLiteral("eye"), scene.value(QStringLiteral("eye")));
    }
    if (scene.contains(QStringLiteral("cliff_repeat_metres")) == true)
    {
        object.insert(QStringLiteral("cliff_repeat_metres"), scene.value(QStringLiteral("cliff_repeat_metres")));
    }
    if (scene.contains(QStringLiteral("emission_mode")) == true)
    {
        object.insert(QStringLiteral("emission_mode"), scene.value(QStringLiteral("emission_mode")));
    }
    if (scene.contains(QStringLiteral("source_node")) == true)
    {
        object.insert(QStringLiteral("source_node"), scene.value(QStringLiteral("source_node")));
    }
    return object;
}
} // namespace
QJsonArray WorldDocument::GetHiddenSceneObjects() const
{
    const QSet<QString> hidden = GetHiddenSceneEntityKeys(Draft_);
    QJsonArray objects;
    for (const QJsonValue value : Draft_.value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QJsonObject scene = ScenePlacement(entity);
        if (scene.isEmpty() == false && hidden.contains(entity.value(QStringLiteral("id")).toString()) == true)
        {
            objects.append(MakeSceneLevelObject(entity, scene));
        }
    }
    return objects;
}
QJsonObject WorldDocument::SceneLevel() const
{
    auto level = Draft_.value(QStringLiteral("scene")).toObject();
    if (level.isEmpty())
    {
        return {};
    }
    // Hidden instances and their scene descendants are not part of the cooked level, so the viewport and Play
    // neither draw nor collide with them; their entities and edits stay in the World.
    const QSet<QString> hidden = GetHiddenSceneEntityKeys(Draft_);
    QJsonArray objects;
    for (const auto value : Draft_.value(QStringLiteral("entities")).toArray())
    {
        const auto entity = value.toObject();
        const auto scene = ScenePlacement(entity);
        if (scene.isEmpty() || hidden.contains(entity.value(QStringLiteral("id")).toString()) == true)
        {
            continue;
        }
        objects.append(MakeSceneLevelObject(entity, scene));
    }
    level.insert(QStringLiteral("objects"), objects);
    if (Draft_.contains(QStringLiteral("shared_coatings")) == true)
    {
        level.insert(QStringLiteral("shared_coatings"), Draft_.value(QStringLiteral("shared_coatings")));
    }
    return level;
}
QByteArray WorldDocument::Encode() const
{
    return QJsonDocument(Draft_).toJson(QJsonDocument::Compact) + '\n';
}
void WorldDocument::AcknowledgeSave()
{
    Saved_ = Draft_;
    mHistory.BreakGroup();
}
void WorldDocument::Discard()
{
    Draft_ = Saved_;
    mHistory.Reset();
    mPropertySession = QSharedPointer<WorldPropertySession>::create();
}
bool WorldDocument::ParseValue(const QJsonObject& p, const QString& text, QJsonValue& value, QString& error)
{
    const auto type = p.value(QStringLiteral("type")).toString();
    QJsonValue candidate = text;
    if (type == QStringLiteral("number") || type == WORLD_NUMBER_LIST_TYPE)
    {
        const auto bytes = text.toLatin1();
        foundation::float32 n = 0;
        if (foundation::ParseFloat32(bytes.constData(), static_cast<foundation::usize>(bytes.size()), n) !=
            foundation::NumberParseStatus::Success)
        {
            return Fail(
                error,
                QStringLiteral("%1: enter a complete finite number.").arg(p.value(QStringLiteral("label")).toString()));
        }
        candidate = static_cast<foundation::float64>(n);
    }
    else if (type == QStringLiteral("integer"))
    {
        const auto bytes = text.toLatin1();
        const bool negative = bytes.startsWith('-');
        foundation::uint64 n = 0;
        const auto offset = negative ? 1 : 0;
        if (foundation::ParseUint64(bytes.constData() + offset,
                                    static_cast<foundation::usize>(bytes.size() - offset),
                                    n) != foundation::NumberParseStatus::Success ||
            n > 2147483647u)
        {
            return Fail(error,
                        QStringLiteral("%1: enter a signed integer within its bounds.")
                            .arg(p.value(QStringLiteral("label")).toString()));
        }
        const auto signedValue = static_cast<foundation::int32>(n);
        candidate = negative ? -signedValue : signedValue;
    }
    else if (type == QStringLiteral("boolean"))
    {
        if (text != QStringLiteral("true") && text != QStringLiteral("false"))
        {
            return Fail(error, QStringLiteral("Choose true or false."));
        }
        candidate = text == QStringLiteral("true");
    }
    QJsonObject valueProperty = p;
    if (type == WORLD_NUMBER_LIST_TYPE)
    {
        valueProperty.insert(QStringLiteral("type"), QStringLiteral("number"));
    }
    if (Value(valueProperty, candidate, error) == false)
    {
        return false;
    }
    value = foundation::Move(candidate);
    return true;
}
} // namespace ludus::editor
