#include "internal/world_data_mapping.h"

#include <ludus/content/render_graph_format/plan.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>

#include <QJsonArray>

namespace ludus::editor
{
namespace
{
using foundation::float64;
using foundation::int32;
using foundation::usize;
using runtime::render_script_staging::HostType;
using runtime::render_script_staging::ValueType;
using runtime::world_data::WorldDataColumnKind;
using runtime::world_data::WorldElementFieldKind;
using runtime::world_data::WorldElementOperation;
using runtime::world_data::WorldElementSpace;

constexpr int32 POSE_LANES = 3;
constexpr usize POSE_COUNT = 4;
constexpr float64 MAX_INT32 = 2147483647.0;
constexpr float64 MIN_INT32 = -2147483648.0;
constexpr float64 MAX_UINT32 = 4294967295.0;

const QString WORLD_SPACE = QStringLiteral("World");
const QString LOCAL_SPACE = QStringLiteral("Local");
const QString METRES = QStringLiteral("m");

struct PoseSource final
{
    const char* Id;
    const char* Label;
    WorldDataColumnKind Kind;
};
constexpr foundation::StaticArray<PoseSource, POSE_COUNT> POSES{{
    {"pose.position", "World position", WorldDataColumnKind::PositionWorld},
    {"pose.axis-x", "World X axis", WorldDataColumnKind::AxisXWorld},
    {"pose.axis-y", "World Y axis", WorldDataColumnKind::AxisYWorld},
    {"pose.axis-z", "World Z axis", WorldDataColumnKind::AxisZWorld},
}};

[[nodiscard]] QString ReadText(foundation::BorrowedView<const char> text)
{
    qsizetype size = static_cast<qsizetype>(text.GetSize());
    while (size != 0 && text[static_cast<usize>(size - 1)] == '\0')
    {
        --size;
    }
    return QString::fromUtf8(text.GetDataOrNull(), size);
}

[[nodiscard]] QString Describe(const WorldDataSourceField& source)
{
    QString text = QStringLiteral("%1 (%2").arg(source.Id,
                                                source.Lanes == 1 ? QStringLiteral("scalar")
                                                                  : QStringLiteral("%1 lanes").arg(source.Lanes));
    if (source.Unit.isEmpty() == false)
    {
        text += QStringLiteral(", %1").arg(source.Unit);
    }
    if (source.Space.isEmpty() == false)
    {
        text += QStringLiteral(", %1 space").arg(source.Space);
    }
    return text + QLatin1Char(')');
}

void AppendComponent(const QJsonObject& component, QList<WorldDataSourceField>& inoutSources)
{
    const QString id = component.value(QStringLiteral("id")).toString();
    const QString label = component.value(QStringLiteral("label")).toString(id);
    for (const QJsonValue value : component.value(QStringLiteral("properties")).toArray())
    {
        const QJsonObject property = value.toObject();
        const QString type = property.value(QStringLiteral("type")).toString();
        HostType host = HostType::Float64;
        if (type == QStringLiteral("integer"))
        {
            host = HostType::Int32;
        }
        else if (type == QStringLiteral("boolean"))
        {
            host = HostType::UInt32;
        }
        else if (type != QStringLiteral("number"))
        {
            continue;
        }
        const QString name = property.value(QStringLiteral("id")).toString();
        inoutSources.append(
        {
            .Id = id + QLatin1Char('.') + name,
            .Label = label + QStringLiteral(" · ") + property.value(QStringLiteral("label")).toString(name),
            .Kind = WorldDataColumnKind::Property,
            .Component = id,
            .Property = name,
            .Type = host,
            .Lanes = 1,
            .Unit = property.value(QStringLiteral("unit")).toString(),
            .Space = {},
        });
    }
}

[[nodiscard]] bool IsCompatible(const WorldDataSourceField& source, const WorldDataField& field)
{
    HostType type{};
    const QString space = GetWorldDataFieldSpace(field.Name);
    return TryGetWorldDataHostType(source, field, type) == true && source.Lanes == field.Lanes &&
           (space.isEmpty() == true || field.Lanes == 1 || source.Space == space);
}

/// Letters and digits without the space suffix, so `OriginWorld`, `origin` and `ORIGIN_WORLD` agree.
[[nodiscard]] QString GetNameKey(const QString& name)
{
    QString text = name.section(QLatin1Char('.'), -1);
    for (const QString& space : {WORLD_SPACE, LOCAL_SPACE})
    {
        if (text.size() > space.size() && text.endsWith(space) == true)
        {
            text.chop(space.size());
        }
    }
    QString key;
    for (const QChar character : text.toLower())
    {
        if (character.isLetterOrNumber() == true)
        {
            key.append(character);
        }
    }
    return key;
}

[[nodiscard]] bool FitsType(float64 value, ValueType type)
{
    if (type == ValueType::Float32)
    {
        return true;
    }
    const float64 minimum = type == ValueType::Int32 ? MIN_INT32 : 0.0;
    const float64 maximum = type == ValueType::Int32 ? MAX_INT32 : MAX_UINT32;
    return value >= minimum && value <= maximum && static_cast<float64>(static_cast<foundation::int64>(value)) == value;
}

[[nodiscard]] const WorldDataField* FindFieldOrNull(const WorldDataLayout& layout, const QString& name)
{
    for (const WorldDataField& field : layout.Fields)
    {
        if (field.Name == name)
        {
            return &field;
        }
    }
    return nullptr;
}

[[nodiscard]] const WorldDataMapping* FindMappingOrNull(const QList<WorldDataMapping>& mappings, const QString& name)
{
    for (const WorldDataMapping& mapping : mappings)
    {
        if (mapping.Destination == name)
        {
            return &mapping;
        }
    }
    return nullptr;
}

void OfferRemoval(const QString& what, WorldDataIssue& inoutIssue)
{
    inoutIssue.Repair = QStringLiteral("Remove Mapping");
    inoutIssue.Change = QStringLiteral("Remove the mapping from %1 to %2.").arg(what, inoutIssue.Destination);
    inoutIssue.Replacement = {};
}

[[nodiscard]] QString DescribeInput(const WorldDataMapping& mapping)
{
    return mapping.Source.isEmpty() == true ? QStringLiteral("a constant") : mapping.Source;
}

// The struct lost this field. Its mapping moves only when one unmapped field can take the same source.
[[nodiscard]] WorldDataIssue MakeUnknownFieldIssue(const WorldDataMapping& mapping,
                                                   const WorldDataLayout& layout,
                                                   const QList<WorldDataSourceField>& sources,
                                                   const QList<WorldDataMapping>& mappings)
{
    WorldDataIssue issue;
    issue.Kind = WorldDataIssueKind::UnknownField;
    issue.Destination = mapping.Destination;
    const qsizetype source = FindWorldDataSource(sources, mapping.Source);
    QString candidate;
    int32 count = 0;
    for (const WorldDataField& field : layout.Fields)
    {
        const bool canTake = mapping.Source.isEmpty() == true
                                 ? mapping.Constant.size() == field.Lanes
                                 : source >= 0 && IsCompatible(sources[source], field) == true;
        if (canTake == true && FindMappingOrNull(mappings, field.Name) == nullptr)
        {
            candidate = field.Name;
            ++count;
        }
    }
    if (count == 1)
    {
        issue.Message = QStringLiteral("%1 no longer has %2. Move its mapping to the new field %3, or remove it.")
                            .arg(layout.Type, mapping.Destination, candidate);
        issue.Repair = QStringLiteral("Move to %1").arg(candidate);
        issue.Change = QStringLiteral("Map %1 from %2 instead of the removed field %3.")
                           .arg(candidate, DescribeInput(mapping), mapping.Destination);
        issue.Replacement = mapping;
        issue.Replacement.Destination = candidate;
        return issue;
    }
    issue.Message = QStringLiteral("%1 no longer has %2. Remove its mapping, or restore the field in %3.")
                        .arg(layout.Type, mapping.Destination, layout.Source);
    OfferRemoval(DescribeInput(mapping), issue);
    return issue;
}

[[nodiscard]] bool
TryFindConstantIssue(const WorldDataMapping& mapping, const WorldDataField& field, WorldDataIssue& outIssue)
{
    bool isValid = mapping.Constant.size() == field.Lanes;
    for (const float64 lane : mapping.Constant)
    {
        isValid = isValid == true && FitsType(lane, field.Type) == true;
    }
    if (isValid == true)
    {
        return false;
    }
    outIssue.Kind = WorldDataIssueKind::ConstantMismatch;
    outIssue.Message =
        QStringLiteral("%1 is %2. Enter %3 %4 constant value(s) that fit it, or choose a source.")
            .arg(field.Name, DescribeWorldDataType(field.Type, field.Lanes))
            .arg(field.Lanes)
            .arg(field.Type == ValueType::Float32 ? QStringLiteral("finite") : QStringLiteral("whole-number"));
    OfferRemoval(QStringLiteral("the constant"), outIssue);
    return true;
}

[[nodiscard]] bool TryFindSourceIssue(const WorldDataMapping& mapping,
                                      const WorldDataField& field,
                                      const QList<WorldDataSourceField>& sources,
                                      WorldDataIssue& outIssue)
{
    const qsizetype index = FindWorldDataSource(sources, mapping.Source);
    if (index < 0)
    {
        outIssue.Kind = WorldDataIssueKind::UnknownSource;
        outIssue.Message = QStringLiteral("%1 reads %2, which the selected sources do not provide. Choose another "
                                          "source, or restore it in Selection or Extraction.")
                               .arg(field.Name, mapping.Source);
        OfferRemoval(mapping.Source, outIssue);
        return true;
    }
    const WorldDataSourceField& source = sources[index];
    HostType type{};
    if (source.Lanes != field.Lanes || TryGetWorldDataHostType(source, field, type) == false)
    {
        outIssue.Kind = WorldDataIssueKind::TypeMismatch;
        outIssue.Message = QStringLiteral("%1 is %2, but %3 does not convert to it. Choose a matching source, or "
                                          "change the field's type.")
                               .arg(field.Name, DescribeWorldDataType(field.Type, field.Lanes), Describe(source));
        OfferRemoval(mapping.Source, outIssue);
        return true;
    }
    const QString space = GetWorldDataFieldSpace(field.Name);
    if (space.isEmpty() == false && field.Lanes != 1 && source.Space != space)
    {
        outIssue.Kind = WorldDataIssueKind::SpaceMismatch;
        outIssue.Message = QStringLiteral("%1 names %2 space, but %3 is not in it. Choose a %2-space source, or "
                                          "change the target space in Extraction.")
                               .arg(field.Name, space, Describe(source));
        OfferRemoval(mapping.Source, outIssue);
        return true;
    }
    const bool isUnitChanged = source.Unit != mapping.Unit;
    if (isUnitChanged == false && source.Space == mapping.Space)
    {
        return false;
    }
    const QString accepted = isUnitChanged == true ? mapping.Unit : mapping.Space;
    const QString current = isUnitChanged == true ? source.Unit : source.Space;
    const QString what = isUnitChanged == true ? QStringLiteral("unit") : QStringLiteral("space");
    const auto name = [](const QString& text) { return text.isEmpty() == true ? QStringLiteral("none") : text; };
    outIssue.Kind = isUnitChanged == true ? WorldDataIssueKind::UnitChanged : WorldDataIssueKind::SpaceChanged;
    outIssue.Message = QStringLiteral("The %1 of %2 changed from %3 to %4 after %5 was mapped. Check the shader, then "
                                      "accept the new %1, or choose another source.")
                           .arg(what, mapping.Source, name(accepted), name(current), field.Name);
    outIssue.Repair = QStringLiteral("Accept %1").arg(name(current));
    outIssue.Change = QStringLiteral("Read %1 as %2 %3 instead of %4 for %5. No value is converted.")
                          .arg(mapping.Source, what, name(current), name(accepted), field.Name);
    outIssue.Replacement = MakeWorldDataSourceMapping(field.Name, source);
    return true;
}
} // namespace

void ReadWorldDataLayout(const QJsonObject& payload, WorldDataLayout& inoutLayout)
{
    inoutLayout.Stride = payload.value(QStringLiteral("stride")).toInteger();
    inoutLayout.Fields.clear();
    inoutLayout.Keys.clear();
    const QJsonObject record = payload.value(QStringLiteral("world_data")).toObject();
    inoutLayout.Problem = record.value(QStringLiteral("problem")).toString();
    for (const QJsonValue value : record.value(QStringLiteral("fields")).toArray())
    {
        const QJsonObject field = value.toObject();
        const QString scalar = field.value(QStringLiteral("scalar")).toString();
        inoutLayout.Fields.append(
        {
            .Name = field.value(QStringLiteral("name")).toString(),
            .Type = scalar == QStringLiteral("int32")    ? ValueType::Int32
                    : scalar == QStringLiteral("uint32") ? ValueType::UInt32
                                                         : ValueType::Float32,
            .Lanes = field.value(QStringLiteral("lanes")).toInt(1),
            .Offset = field.value(QStringLiteral("offset")).toInteger(),
        });
    }
    const QJsonObject keys = record.value(QStringLiteral("keys")).toObject();
    for (QJsonObject::const_iterator key = keys.begin(); key != keys.end(); ++key)
    {
        const QByteArray digest = QByteArray::fromHex(key.value().toString().toLatin1());
        if (digest.size() == static_cast<qsizetype>(content::render_graph_format::IDENTITY_BYTES))
        {
            inoutLayout.Keys.insert(key.key(), digest);
        }
    }
    if (inoutLayout.Problem.isEmpty() == true &&
        (inoutLayout.Fields.isEmpty() == true || inoutLayout.Stride <= 0 || inoutLayout.Keys.isEmpty() == true))
    {
        inoutLayout.Problem = QStringLiteral("The project tools returned no World Data layout for %1. Declare it in a "
                                             "shared .luslh file, and update the project's Ludus tools.")
                                  .arg(inoutLayout.Type);
    }
}

QString DescribeWorldDataType(ValueType type, int32 lanes)
{
    const QString scalar = type == ValueType::Int32    ? QStringLiteral("int32")
                           : type == ValueType::UInt32 ? QStringLiteral("uint32")
                                                       : QStringLiteral("float32");
    return lanes == 1 ? scalar : QStringLiteral("%1x%2").arg(scalar).arg(lanes);
}

QList<WorldDataSourceField> ListWorldDataSources(const QJsonObject& schema,
                                                 const WorldDataEntry& entry,
                                                 const WorldElementOperation* operationOrNull,
                                                 bool hasOtherComponents)
{
    QList<WorldDataSourceField> sources;
    for (usize i = 0; operationOrNull != nullptr && i < operationOrNull->Fields.GetSize(); ++i)
    {
        const runtime::world_data::WorldElementField& field = operationOrNull->Fields[i];
        const QString name = ReadText(field.Input.Name);
        const bool isPlaced = field.Kind != WorldElementFieldKind::Value;
        sources.append(
        {
            .Id = QStringLiteral("element.") + name,
            .Label = QStringLiteral("Element · ") + name,
            .Kind = WorldDataColumnKind::Element,
            .Component = {},
            .Property = name,
            .Type = field.Input.Type,
            .Lanes = static_cast<int32>(field.Input.Lanes),
            .Unit = ReadText(field.Input.Unit),
            .Space = isPlaced == true && entry.Extraction.Space == WorldElementSpace::World
                         ? WORLD_SPACE
                         : ReadText(field.Input.Space),
        });
    }
    if (entry.Selection.Component == QLatin1StringView(WORLD_DATA_ANALYTIC_COMPONENT) &&
        entry.Selection.Kind == QStringLiteral("halfPlane"))
    {
        sources.append(
        {
            .Id = QStringLiteral("analyticSurface.coveredDirectionWorld"),
            .Label = QStringLiteral("World covered direction"),
            .Kind = WorldDataColumnKind::Property,
            .Component = entry.Selection.Component,
            .Property = QString::fromLatin1(WORLD_DATA_COVERED_DIRECTION),
            .Type = HostType::Float32,
            .Lanes = POSE_LANES,
            .Unit = {},
            .Space = WORLD_SPACE,
        });
    }
    for (const PoseSource& pose : POSES)
    {
        sources.append(
        {
            .Id = QString::fromLatin1(pose.Id),
            .Label = QString::fromLatin1(pose.Label),
            .Kind = pose.Kind,
            .Component = {},
            .Property = {},
            .Type = HostType::Float32,
            .Lanes = POSE_LANES,
            .Unit = pose.Kind == WorldDataColumnKind::PositionWorld ? METRES : QString(),
            .Space = WORLD_SPACE,
        });
    }
    const QJsonArray components = schema.value(QStringLiteral("components")).toArray();
    for (const QJsonValue value : components)
    {
        if (value.toObject().value(QStringLiteral("id")).toString() == entry.Selection.Component)
        {
            AppendComponent(value.toObject(), sources);
        }
    }
    for (const QJsonValue value : components)
    {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        bool isMapped = false;
        for (const WorldDataMapping& mapping : entry.Mappings)
        {
            isMapped = isMapped == true || mapping.Source.startsWith(id + QLatin1Char('.')) == true;
        }
        if (id != entry.Selection.Component && (hasOtherComponents == true || isMapped == true))
        {
            AppendComponent(value.toObject(), sources);
        }
    }
    return sources;
}

const runtime::world_data::WorldElementOperation*
FindWorldDataOperationOrNull(const runtime::world_data::WorldElementProvider* providerOrNull, const QString& id)
{
    if (providerOrNull == nullptr)
    {
        return nullptr;
    }
    for (const runtime::world_data::WorldElementOperation& operation : providerOrNull->GetOperations())
    {
        if (QString::fromUtf8(operation.Id.data(), static_cast<qsizetype>(operation.Id.size())) == id)
        {
            return &operation;
        }
    }
    return nullptr;
}

qsizetype FindWorldDataSource(const QList<WorldDataSourceField>& sources, const QString& id)
{
    qsizetype index = 0;
    for (const WorldDataSourceField& source : sources)
    {
        if (source.Id == id)
        {
            return index;
        }
        ++index;
    }
    return -1;
}

bool TryGetWorldDataHostType(const WorldDataSourceField& source, const WorldDataField& field, HostType& outType)
{
    const bool isProperty = source.Kind == WorldDataColumnKind::Property;
    if (field.Type == ValueType::Float32)
    {
        // A whole-number property is also a number, so it may fill a floating-point field exactly like one.
        if (source.Type == HostType::Float32 || source.Type == HostType::Float64 ||
            (isProperty == true && source.Type == HostType::Int32))
        {
            outType = source.Type == HostType::Float32 ? HostType::Float32 : HostType::Float64;
            return true;
        }
        return false;
    }
    const HostType exact = field.Type == ValueType::Int32 ? HostType::Int32 : HostType::UInt32;
    if (source.Type == exact || (isProperty == true && source.Type == HostType::Int32))
    {
        outType = exact;
        return true;
    }
    return false;
}

QString GetWorldDataFieldSpace(const QString& name)
{
    return name.endsWith(WORLD_SPACE) == true   ? WORLD_SPACE
           : name.endsWith(LOCAL_SPACE) == true ? LOCAL_SPACE
                                                : QString();
}

QList<WorldDataIssue> FindWorldDataIssues(const WorldDataLayout& layout,
                                          const QList<WorldDataSourceField>& sources,
                                          const QList<WorldDataMapping>& mappings)
{
    QList<WorldDataIssue> issues;
    for (const WorldDataMapping& mapping : mappings)
    {
        if (FindFieldOrNull(layout, mapping.Destination) == nullptr)
        {
            issues.append(MakeUnknownFieldIssue(mapping, layout, sources, mappings));
        }
    }
    bool hasSource = false;
    for (const WorldDataField& field : layout.Fields)
    {
        const WorldDataMapping* mappingOrNull = FindMappingOrNull(mappings, field.Name);
        WorldDataIssue issue;
        issue.Destination = field.Name;
        if (mappingOrNull == nullptr)
        {
            issue.Message = QStringLiteral("%1 has no value. Choose a %2 source or a constant.")
                                .arg(field.Name, DescribeWorldDataType(field.Type, field.Lanes));
            issues.append(issue);
            continue;
        }
        hasSource = hasSource == true || mappingOrNull->Source.isEmpty() == false;
        const bool hasIssue = mappingOrNull->Source.isEmpty() == true
                                  ? TryFindConstantIssue(*mappingOrNull, field, issue)
                                  : TryFindSourceIssue(*mappingOrNull, field, sources, issue);
        if (hasIssue == true)
        {
            issues.append(issue);
        }
    }
    if (issues.isEmpty() == true && hasSource == false && layout.Fields.isEmpty() == false)
    {
        issues.append(
        {
            .Kind = WorldDataIssueKind::Missing,
            .Destination = layout.Fields.first().Name,
            .Message = QStringLiteral("Every field is a constant. Map at least one field to a World source."),
            .Repair = {},
            .Change = {},
            .Replacement = {},
        });
    }
    return issues;
}

WorldDataMapping MakeWorldDataSourceMapping(const QString& destination, const WorldDataSourceField& source)
{
    return
    {
        .Destination = destination,
        .Source = source.Id,
        .Constant = {},
        .Unit = source.Unit,
        .Space = source.Space,
    };
}

void SetWorldDataMapping(QList<WorldDataMapping>& inoutMappings,
                         const QString& destination,
                         const WorldDataMapping& mapping)
{
    for (qsizetype i = 0; i < inoutMappings.size(); ++i)
    {
        if (inoutMappings[i].Destination == destination)
        {
            if (mapping.Destination.isEmpty() == true)
            {
                inoutMappings.removeAt(i);
            }
            else
            {
                inoutMappings[i] = mapping;
            }
            return;
        }
    }
    if (mapping.Destination.isEmpty() == false)
    {
        inoutMappings.append(mapping);
    }
}

QList<WorldDataSuggestion> SuggestWorldDataMappings(const WorldDataLayout& layout,
                                                    const QList<WorldDataSourceField>& sources,
                                                    const QList<WorldDataMapping>& mappings)
{
    QList<WorldDataSuggestion> suggestions;
    for (const WorldDataField& field : layout.Fields)
    {
        if (FindMappingOrNull(mappings, field.Name) != nullptr)
        {
            continue;
        }
        const QString key = GetNameKey(field.Name);
        QStringList compatible;
        QStringList named;
        for (const WorldDataSourceField& source : sources)
        {
            if (IsCompatible(source, field) == false)
            {
                continue;
            }
            compatible.append(source.Id);
            // `position` may fill `EdgePositionWorld`, but `EdgePosition` must not fill `position`.
            const QString candidate = GetNameKey(source.Id);
            if (candidate == key || (candidate.size() > 1 && key.endsWith(candidate) == true))
            {
                named.append(source.Id);
            }
        }
        WorldDataSuggestion suggestion{ .Destination = field.Name, .Source = {}, .Reason = {}, .IsMatch = false };
        if (named.size() == 1)
        {
            suggestion.Source = named.first();
            suggestion.Reason = QStringLiteral("The names, type, unit and space agree.");
            suggestion.IsMatch = true;
        }
        else if (compatible.size() == 1)
        {
            suggestion.Source = compatible.first();
            suggestion.Reason = QStringLiteral("The only compatible source. Check that it means the same thing.");
        }
        else if (compatible.isEmpty() == true)
        {
            suggestion.Reason = QStringLiteral("No %1 source fits. Change the selection or enter a constant.")
                                    .arg(DescribeWorldDataType(field.Type, field.Lanes));
        }
        else
        {
            suggestion.Reason = QStringLiteral("%1 sources fit. Choose one of %2.")
                                    .arg(compatible.size())
                                    .arg(compatible.join(QStringLiteral(", ")));
        }
        suggestions.append(suggestion);
    }
    return suggestions;
}
} // namespace ludus::editor
