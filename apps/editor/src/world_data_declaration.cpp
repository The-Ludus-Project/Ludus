#include "internal/world_data_declaration.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QStringView>

namespace ludus::editor
{
namespace
{
using content::identity_records::WorldQueryEnabled;
using content::identity_records::WorldQuerySource;
using foundation::float64;
using foundation::int32;
using runtime::world_data::WorldElementComparison;
using runtime::world_data::WorldElementCoverage;
using runtime::world_data::WorldElementSpace;

constexpr int32 PROJECT_VERSION = 1;
constexpr foundation::usize COMPARISON_COUNT = 6;
constexpr foundation::usize ENABLED_COUNT = 3;
constexpr int32 MAX_ID_LENGTH = 48;

struct ComparisonText final
{
    const char* Id;
    const char* Symbol;
};
// Indexed by WorldElementComparison.
constexpr foundation::StaticArray<ComparisonText, COMPARISON_COUNT> COMPARISONS{{
    {"equal", "="},
    {"not-equal", "≠"},
    {"less", "<"},
    {"less-equal", "≤"},
    {"greater", ">"},
    {"greater-equal", "≥"},
}};
// Indexed by WorldQueryEnabled.
constexpr foundation::StaticArray<const char*, ENABLED_COUNT> ENABLED_STATES{{"any", "enabled", "disabled"}};

/// Reads one JSON object, rejecting unknown members and remembering the first problem with its path.
class ObjectReader final
{
public:
    ObjectReader(const QJsonValue& value, const QString& path, QString& inoutError)
        : mObject(value.toObject()), mPath(path), mError(inoutError)
    {
        if (value.isObject() == false)
        {
            Fail({}, QStringLiteral("expected an object"));
        }
    }

    void Fail(const QString& field, const QString& repair)
    {
        if (mError.isEmpty() == true)
        {
            mError = QStringLiteral("%1: %2.").arg(getPath(field), repair);
        }
    }

    [[nodiscard]] QString ReadText(const QString& key, bool canBeEmpty = false)
    {
        const QJsonValue value = take(key);
        const QString text = value.toString();
        if ((value.isUndefined() == true && canBeEmpty == true) == false &&
            (value.isString() == false || (text.isEmpty() == true && canBeEmpty == false) ||
             text.toUtf8().size() > MAX_WORLD_DATA_TEXT_BYTES))
        {
            Fail(key,
                 QStringLiteral("enter %1 text of at most %2 bytes")
                     .arg(canBeEmpty == true ? QStringLiteral("optional") : QStringLiteral("nonempty"))
                     .arg(MAX_WORLD_DATA_TEXT_BYTES));
        }
        return text;
    }

    [[nodiscard]] int32 ReadCount(const QString& key, int32 minimum)
    {
        const QJsonValue value = take(key);
        const int32 count = value.toInt(minimum - 1);
        if (value.isDouble() == false || count < minimum)
        {
            Fail(key, QStringLiteral("enter a whole number of at least %1").arg(minimum));
        }
        return count;
    }

    [[nodiscard]] float64 ReadNumber(const QString& key)
    {
        const QJsonValue value = take(key);
        if (value.isDouble() == false || foundation::math::IsFinite(value.toDouble()) == false)
        {
            Fail(key, QStringLiteral("enter a finite number"));
        }
        return value.toDouble();
    }

    [[nodiscard]] qsizetype ReadChoice(const QString& key, const QStringList& choices)
    {
        const qsizetype index = choices.indexOf(take(key).toString());
        if (index < 0)
        {
            Fail(key, QStringLiteral("choose %1").arg(choices.join(QStringLiteral(", "))));
        }
        return index < 0 ? 0 : index;
    }

    [[nodiscard]] QJsonValue ReadValue(const QString& key)
    {
        return take(key);
    }

    [[nodiscard]] QJsonArray ReadList(const QString& key, foundation::usize maximum, bool isRequired = true)
    {
        const QJsonValue value = take(key);
        const QJsonArray list = value.toArray();
        if ((value.isUndefined() == true && isRequired == false) == false &&
            (value.isArray() == false || static_cast<foundation::usize>(list.size()) > maximum))
        {
            Fail(key, QStringLiteral("supply a list of at most %1 items").arg(maximum));
        }
        return list;
    }

    [[nodiscard]] bool Has(const QString& key) const
    {
        return mObject.contains(key);
    }

    [[nodiscard]] QString GetPath(const QString& field) const
    {
        return getPath(field);
    }

    /// Reject members that no Read call asked for.
    void Finish()
    {
        for (const QString& key : mObject.keys())
        {
            if (mRead.contains(key) == false)
            {
                Fail(key, QStringLiteral("remove this unknown field, or open the project with a newer Ludus"));
            }
        }
    }

private:
    [[nodiscard]] QJsonValue take(const QString& key)
    {
        mRead.insert(key);
        return mObject.value(key);
    }
    [[nodiscard]] QString getPath(const QString& field) const
    {
        return field.isEmpty() == true ? mPath : mPath.isEmpty() == true ? field : mPath + QLatin1Char('.') + field;
    }

    QJsonObject mObject;
    QString mPath;
    QString& mError;
    QSet<QString> mRead;
};

[[nodiscard]] QStringList ListComparisons()
{
    QStringList ids;
    for (const ComparisonText& comparison : COMPARISONS)
    {
        ids.append(QString::fromLatin1(comparison.Id));
    }
    return ids;
}

[[nodiscard]] QStringList ListEnabledStates()
{
    QStringList ids;
    for (const char* state : ENABLED_STATES)
    {
        ids.append(QString::fromLatin1(state));
    }
    return ids;
}

[[nodiscard]] QStringList ListCardinalities()
{
    return {QStringLiteral("array"), QStringLiteral("exactly-one")};
}

[[nodiscard]] WorldDataSelection ReadSelection(const QJsonValue& value, const QString& path, QString& inoutError)
{
    ObjectReader reader(value, path, inoutError);
    WorldDataSelection selection;
    selection.Source =
        reader.ReadChoice(QStringLiteral("source"), {QStringLiteral("component"), QStringLiteral("entities")}) == 0
            ? WorldQuerySource::Component
            : WorldQuerySource::Entities;
    selection.Component = reader.ReadText(QStringLiteral("component"), true);
    selection.Tag = reader.ReadText(QStringLiteral("tag"), true);
    selection.Kind = reader.ReadText(QStringLiteral("kind"), true);
    selection.Enabled =
        static_cast<WorldQueryEnabled>(reader.ReadChoice(QStringLiteral("enabled"), ListEnabledStates()));
    for (const QJsonValue entity : reader.ReadList(QStringLiteral("entities"),
                                                   MAX_WORLD_DATA_ENTITIES,
                                                   selection.Source == WorldQuerySource::Entities))
    {
        if (entity.isString() == false || entity.toString().isEmpty() == true ||
            selection.Entities.contains(entity.toString()) == true)
        {
            reader.Fail(QStringLiteral("entities"), QStringLiteral("list each stable World key once"));
        }
        selection.Entities.append(entity.toString());
    }
    selection.IsExactlyOne = reader.ReadChoice(QStringLiteral("cardinality"), ListCardinalities()) != 0;
    selection.Capacity = reader.ReadCount(QStringLiteral("capacity"), 1);
    reader.Finish();
    return selection;
}

[[nodiscard]] WorldDataExtraction ReadExtraction(const QJsonValue& value, const QString& path, QString& inoutError)
{
    ObjectReader reader(value, path, inoutError);
    WorldDataExtraction extraction;
    const QString operation = reader.ReadText(QStringLiteral("operation"));
    if (operation == QStringLiteral("read-component") && reader.Has(QStringLiteral("provider")) == false)
    {
        reader.Finish();
        return extraction;
    }
    extraction.Operation = operation;
    extraction.Provider = reader.ReadText(QStringLiteral("provider"));
    extraction.InputDomain = reader.ReadText(QStringLiteral("input_domain"));
    extraction.ElementType = reader.ReadText(QStringLiteral("element_type"));
    extraction.Space =
        reader.ReadChoice(QStringLiteral("space"), {QStringLiteral("local"), QStringLiteral("world")}) == 0
            ? WorldElementSpace::Local
            : WorldElementSpace::World;
    extraction.Coverage =
        reader.ReadChoice(QStringLiteral("coverage"), {QStringLiteral("complete"), QStringLiteral("partial")}) == 0
            ? WorldElementCoverage::Complete
            : WorldElementCoverage::Partial;
    extraction.IsExactlyOne = reader.ReadChoice(QStringLiteral("cardinality"), ListCardinalities()) != 0;
    extraction.MaxElements = reader.ReadCount(QStringLiteral("max_elements"), 1);
    int32 index = 0;
    for (const QJsonValue item :
         reader.ReadList(QStringLiteral("filter"), runtime::world_data::MAX_ELEMENT_PREDICATES, false))
    {
        ObjectReader predicate(item, reader.GetPath(QStringLiteral("filter[%1]").arg(index)), inoutError);
        extraction.Predicates.append(
        {
            .Field = predicate.ReadText(QStringLiteral("field")),
            .Lane = predicate.ReadCount(QStringLiteral("lane"), 0),
            .Comparison = static_cast<WorldElementComparison>(
                predicate.ReadChoice(QStringLiteral("comparison"), ListComparisons())),
            .Value = predicate.ReadNumber(QStringLiteral("value")),
        });
        predicate.Finish();
        ++index;
    }
    reader.Finish();
    return extraction;
}

[[nodiscard]] WorldDataMapping ReadMapping(const QJsonValue& value, const QString& path, QString& inoutError)
{
    ObjectReader reader(value, path, inoutError);
    WorldDataMapping mapping;
    mapping.Destination = reader.ReadText(QStringLiteral("field"));
    if (reader.Has(QStringLiteral("constant")) == true)
    {
        for (const QJsonValue lane :
             reader.ReadList(QStringLiteral("constant"), runtime::render_script_staging::MAX_VECTOR_LANES))
        {
            if (lane.isDouble() == false || foundation::math::IsFinite(lane.toDouble()) == false)
            {
                reader.Fail(QStringLiteral("constant"), QStringLiteral("enter one finite number for each lane"));
            }
            mapping.Constant.append(lane.toDouble());
        }
        if (mapping.Constant.isEmpty() == true)
        {
            reader.Fail(QStringLiteral("constant"), QStringLiteral("enter one finite number for each lane"));
        }
    }
    else
    {
        mapping.Source = reader.ReadText(QStringLiteral("source"));
        mapping.Unit = reader.ReadText(QStringLiteral("unit"), true);
        mapping.Space = reader.ReadText(QStringLiteral("space"), true);
    }
    reader.Finish();
    return mapping;
}

[[nodiscard]] WorldDataEntry ReadEntry(const QJsonValue& value, const QString& path, QString& inoutError)
{
    ObjectReader reader(value, path, inoutError);
    WorldDataEntry entry;
    entry.Id = reader.ReadText(QStringLiteral("id"));
    entry.Name = reader.ReadText(QStringLiteral("name"));
    entry.Graph = reader.ReadText(QStringLiteral("graph"), true);
    entry.Input = reader.ReadText(QStringLiteral("input"), true);
    entry.Selection = ReadSelection(reader.ReadValue(QStringLiteral("selection")),
                                    reader.GetPath(QStringLiteral("selection")),
                                    inoutError);
    entry.Extraction = ReadExtraction(reader.ReadValue(QStringLiteral("extraction")),
                                      reader.GetPath(QStringLiteral("extraction")),
                                      inoutError);
    int32 index = 0;
    for (const QJsonValue item :
         reader.ReadList(QStringLiteral("mapping"), runtime::render_script_staging::MAX_RECORD_FIELDS))
    {
        entry.Mappings.append(ReadMapping(item, reader.GetPath(QStringLiteral("mapping[%1]").arg(index)), inoutError));
        ++index;
    }
    // World scope and automatic dependencies are the only schedule. Naming them keeps the file explicit.
    ObjectReader schedule(reader.ReadValue(QStringLiteral("scheduling")),
                          reader.GetPath(QStringLiteral("scheduling")),
                          inoutError);
    static_cast<void>(schedule.ReadChoice(QStringLiteral("scope"), {QStringLiteral("world")}));
    static_cast<void>(schedule.ReadChoice(QStringLiteral("trigger"), {QStringLiteral("inputs-changed")}));
    schedule.Finish();
    reader.Finish();
    return entry;
}

void InsertText(QJsonObject& inoutObject, const QString& key, const QString& text)
{
    if (text.isEmpty() == false)
    {
        inoutObject.insert(key, text);
    }
}

[[nodiscard]] QJsonObject WriteSelection(const WorldDataSelection& selection)
{
    const bool isList = selection.Source == WorldQuerySource::Entities;
    QJsonObject object{
        {QStringLiteral("source"), isList == true ? QStringLiteral("entities") : QStringLiteral("component")},
        {QStringLiteral("enabled"), ListEnabledStates()[static_cast<qsizetype>(selection.Enabled)]},
        {QStringLiteral("cardinality"), ListCardinalities()[selection.IsExactlyOne == true ? 1 : 0]},
        {QStringLiteral("capacity"), selection.Capacity},
    };
    InsertText(object, QStringLiteral("component"), selection.Component);
    InsertText(object, QStringLiteral("tag"), selection.Tag);
    InsertText(object, QStringLiteral("kind"), selection.Kind);
    if (isList == true)
    {
        object.insert(QStringLiteral("entities"), QJsonArray::fromStringList(selection.Entities));
    }
    return object;
}

[[nodiscard]] QJsonObject WriteExtraction(const WorldDataExtraction& extraction)
{
    if (extraction.IsReadComponent() == true)
    {
        return {{QStringLiteral("operation"), QStringLiteral("read-component")}};
    }
    QJsonArray filter;
    for (const WorldDataPredicate& predicate : extraction.Predicates)
    {
        filter.append(QJsonObject{
            {QStringLiteral("field"), predicate.Field},
            {QStringLiteral("lane"), predicate.Lane},
            {QStringLiteral("comparison"), ListComparisons()[static_cast<qsizetype>(predicate.Comparison)]},
            {QStringLiteral("value"), predicate.Value},
        });
    }
    QJsonObject object{
        {QStringLiteral("provider"), extraction.Provider},
        {QStringLiteral("operation"), extraction.Operation},
        {QStringLiteral("input_domain"), extraction.InputDomain},
        {QStringLiteral("element_type"), extraction.ElementType},
        {QStringLiteral("space"),
         extraction.Space == WorldElementSpace::Local ? QStringLiteral("local") : QStringLiteral("world")},
        {QStringLiteral("coverage"),
         extraction.Coverage == WorldElementCoverage::Complete ? QStringLiteral("complete")
                                                               : QStringLiteral("partial")},
        {QStringLiteral("cardinality"), ListCardinalities()[extraction.IsExactlyOne == true ? 1 : 0]},
        {QStringLiteral("max_elements"), extraction.MaxElements},
    };
    if (filter.isEmpty() == false)
    {
        object.insert(QStringLiteral("filter"), filter);
    }
    return object;
}

[[nodiscard]] QJsonObject WriteMapping(const WorldDataMapping& mapping)
{
    QJsonObject object{{QStringLiteral("field"), mapping.Destination}};
    if (mapping.Source.isEmpty() == true)
    {
        QJsonArray lanes;
        for (const float64 lane : mapping.Constant)
        {
            lanes.append(lane);
        }
        object.insert(QStringLiteral("constant"), lanes);
        return object;
    }
    object.insert(QStringLiteral("source"), mapping.Source);
    InsertText(object, QStringLiteral("unit"), mapping.Unit);
    InsertText(object, QStringLiteral("space"), mapping.Space);
    return object;
}
} // namespace

QString GetWorldDataFileName()
{
    return QStringLiteral("ludus.world-data.json");
}

QString DescribeWorldDataComparison(WorldElementComparison comparison)
{
    return QString::fromUtf8(COMPARISONS[static_cast<foundation::usize>(comparison)].Symbol);
}

QString FindWorldDataProblem(const WorldDataProject& project)
{
    if (project.Entries.size() > MAX_WORLD_DATA_ENTRIES)
    {
        return QStringLiteral("Keep at most %1 World Data declarations.").arg(MAX_WORLD_DATA_ENTRIES);
    }
    QSet<QString> ids;
    QSet<QString> inputs;
    for (const WorldDataEntry& entry : project.Entries)
    {
        if (ids.contains(entry.Id) == true)
        {
            return QStringLiteral("Two World Data declarations use the ID %1. Give each its own ID.").arg(entry.Id);
        }
        ids.insert(entry.Id);
        if (entry.Graph.isEmpty() != entry.Input.isEmpty())
        {
            return QStringLiteral("%1 names only a graph or only an input. Bind both, or clear both.").arg(entry.Name);
        }
        const QString input = entry.Graph + QLatin1Char('\n') + entry.Input;
        if (entry.IsBound() == true && inputs.contains(input) == true)
        {
            return QStringLiteral("Two World Data declarations publish %1 of %2. Remove one, or bind it to another "
                                  "input.")
                .arg(entry.Input, entry.Graph);
        }
        inputs.insert(input);
        QSet<QString> destinations;
        for (const WorldDataMapping& mapping : entry.Mappings)
        {
            if (destinations.contains(mapping.Destination) == true)
            {
                return QStringLiteral("%1 maps %2 twice. Keep one source for each field.")
                    .arg(entry.Name, mapping.Destination);
            }
            destinations.insert(mapping.Destination);
        }
    }
    return {};
}

bool ReadWorldDataProject(const QByteArray& bytes, WorldDataProject& outProject, QString& outError)
{
    namespace parsing = foundation::parsing;
    outError.clear();
    if (bytes.size() > MAX_WORLD_DATA_BYTES)
    {
        outError = QStringLiteral("%1 exceeds %L2 bytes. Remove unused World Data declarations.")
                       .arg(GetWorldDataFileName())
                       .arg(MAX_WORLD_DATA_BYTES);
        return false;
    }
    // The Ludus parser rejects duplicate keys, which Qt silently collapses.
    parsing::JsonDocument document;
    parsing::ParseError diagnostic;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = static_cast<foundation::usize>(MAX_WORLD_DATA_BYTES);
    if (document.Read({bytes.constData(), static_cast<foundation::usize>(bytes.size())}, diagnostic, limits) !=
        parsing::ParseStatus::Ok)
    {
        outError = QStringLiteral("%1 is not valid JSON, or repeats a key (line %2). Repair the file, or restore the "
                                  "last valid version.")
                       .arg(GetWorldDataFileName())
                       .arg(bytes.first(qMin(static_cast<qsizetype>(diagnostic.Offset), bytes.size())).count('\n') + 1);
        return false;
    }
    ObjectReader reader(QJsonDocument::fromJson(bytes).object(), {}, outError);
    if (reader.ReadCount(QStringLiteral("version"), 1) != PROJECT_VERSION)
    {
        reader.Fail(QStringLiteral("version"),
                    QStringLiteral("use version %1, or open the project with a newer Ludus").arg(PROJECT_VERSION));
    }
    WorldDataProject project;
    int32 index = 0;
    for (const QJsonValue value :
         reader.ReadList(QStringLiteral("world_data"), static_cast<foundation::usize>(MAX_WORLD_DATA_ENTRIES)))
    {
        project.Entries.append(ReadEntry(value, QStringLiteral("world_data[%1]").arg(index), outError));
        ++index;
    }
    reader.Finish();
    if (outError.isEmpty() == true)
    {
        outError = FindWorldDataProblem(project);
    }
    if (outError.isEmpty() == false)
    {
        return false;
    }
    outProject = foundation::Move(project);
    return true;
}

QByteArray WriteWorldDataProject(const WorldDataProject& project)
{
    QJsonArray entries;
    for (const WorldDataEntry& entry : project.Entries)
    {
        QJsonArray mappings;
        for (const WorldDataMapping& mapping : entry.Mappings)
        {
            mappings.append(WriteMapping(mapping));
        }
        QJsonObject object{
            {QStringLiteral("id"), entry.Id},
            {QStringLiteral("name"), entry.Name},
            {QStringLiteral("selection"), WriteSelection(entry.Selection)},
            {QStringLiteral("extraction"), WriteExtraction(entry.Extraction)},
            {QStringLiteral("mapping"), mappings},
            {QStringLiteral("scheduling"),
             QJsonObject{{QStringLiteral("scope"), QStringLiteral("world")},
                         {QStringLiteral("trigger"), QStringLiteral("inputs-changed")}}},
        };
        InsertText(object, QStringLiteral("graph"), entry.Graph);
        InsertText(object, QStringLiteral("input"), entry.Input);
        entries.append(object);
    }
    return QJsonDocument(
               QJsonObject{{QStringLiteral("version"), PROJECT_VERSION}, {QStringLiteral("world_data"), entries}})
        .toJson(QJsonDocument::Indented);
}

qsizetype FindWorldDataEntry(const WorldDataProject& project, const QString& id)
{
    qsizetype index = 0;
    for (const WorldDataEntry& entry : project.Entries)
    {
        if (entry.Id == id)
        {
            return index;
        }
        ++index;
    }
    return -1;
}

qsizetype FindWorldDataBinding(const WorldDataProject& project, const QString& graph, const QString& input)
{
    qsizetype index = 0;
    for (const WorldDataEntry& entry : project.Entries)
    {
        if (entry.Graph == graph && entry.Input == input)
        {
            return index;
        }
        ++index;
    }
    return -1;
}

QString MakeWorldDataId(const WorldDataProject& project, const QString& name)
{
    QString base;
    for (const QChar character : name.toLower())
    {
        const bool isPlain = (character >= QLatin1Char('a') && character <= QLatin1Char('z')) ||
                             (character >= QLatin1Char('0') && character <= QLatin1Char('9'));
        if (isPlain == true)
        {
            base.append(character);
        }
        else if (base.isEmpty() == false && base.endsWith(QLatin1Char('-')) == false)
        {
            base.append(QLatin1Char('-'));
        }
    }
    base.truncate(MAX_ID_LENGTH);
    while (base.endsWith(QLatin1Char('-')) == true)
    {
        base.chop(1);
    }
    if (base.isEmpty() == true)
    {
        base = QStringLiteral("world-data");
    }
    QString id = base;
    for (int32 suffix = 2; FindWorldDataEntry(project, id) >= 0; ++suffix)
    {
        id = QStringLiteral("%1-%2").arg(base).arg(suffix);
    }
    return id;
}
} // namespace ludus::editor
