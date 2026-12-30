#include "internal/world_data_preview.h"

#include "internal/world_data_world.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/runtime/render_script_staging/world_record.hpp>
#include <ludus/runtime/world_data/authored_world_source.hpp>

#include <bit>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace ludus::editor
{
namespace
{
namespace format = content::render_graph_format;
namespace math = foundation::math;
namespace parsing = foundation::parsing;
namespace staging = runtime::render_script_staging;
namespace world_data = runtime::world_data;
using content::identity_records::WorldQueryCardinality;
using content::identity_records::WorldQuerySource;
using foundation::BorrowedView;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::int64;
using foundation::uint32;
using foundation::uint64;
using foundation::uint8;
using foundation::usize;
using world_data::WorldDataStatus;

constexpr usize WORD_BYTES = sizeof(uint32);
constexpr usize TARGET_COUNT = 5;
/// Enough digits to tell neighbouring binary32 values apart without printing their full expansion.
constexpr int32 DISPLAY_DIGITS = 7;

struct TargetName final
{
    const char* Name;
    format::ShaderTarget Target;
};
constexpr foundation::StaticArray<TargetName, TARGET_COUNT> TARGETS{{
    {"metal", format::ShaderTarget::Metal},
    {"spirv", format::ShaderTarget::Spirv},
    {"wgsl", format::ShaderTarget::Wgsl},
    {"glsl", format::ShaderTarget::GlslEs},
    {"dxil", format::ShaderTarget::Dxil},
}};

[[nodiscard]] format::ShaderTarget GetTarget(const QString& name)
{
    for (const TargetName& target : TARGETS)
    {
        if (name == QLatin1String(target.Name))
        {
            return target.Target;
        }
    }
    return format::ShaderTarget::Spirv;
}

[[nodiscard]] bool ReadJson(const QJsonDocument& value, parsing::JsonDocument& outDocument)
{
    const QByteArray bytes = value.toJson(QJsonDocument::Compact);
    parsing::ParseError error;
    parsing::JsonLimits limits;
    limits.MaxInputBytes = WorldDocument::MAX_BYTES;
    limits.MaxObjectMembers = parsing::MAX_JSON_OBJECT_MEMBERS;
    return outDocument.Read({bytes.constData(), static_cast<usize>(bytes.size())}, error, limits) ==
           parsing::ParseStatus::Ok;
}

[[nodiscard]] QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}

[[nodiscard]] QString ToText(const content::Digest& digest)
{
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(digest.Data), static_cast<qsizetype>(sizeof(digest.Data))).toHex());
}

/// Reads the World draft and resolves poses as the viewport does: presented poses first, then authored ones.
class EditorWorldSource final : public world_data::AuthoredWorldSource
{
public:
    /// Borrow the World for one refresh. Null ends it.
    void SetWorld(const WorldDataWorld* worldOrNull, const WorldDataPoses* posesOrNull)
    {
        mWorldOrNull = worldOrNull;
        mPosesOrNull = posesOrNull;
    }

    void Index(const WorldDataWorld& world)
    {
        mEntities.clear();
        for (const QJsonValue value : world.GetDraft().value(QStringLiteral("entities")).toArray())
        {
            const QJsonObject entity = value.toObject();
            mEntities.insert(world.GetEntityKey(entity), entity);
        }
    }

    [[nodiscard]] WorldDataStatus ReadParent(std::string_view entity, content::ResourceId& outParent) noexcept override
    {
        const QHash<QString, QJsonObject>::const_iterator item = mEntities.constFind(ToText(entity));
        if (mWorldOrNull == nullptr || item == mEntities.constEnd())
        {
            return WorldDataStatus::Unresolved;
        }
        const QByteArray parent = mWorldOrNull->GetParent(*item).toUtf8();
        return outParent.Set({parent.constData(), static_cast<usize>(parent.size())}) == true
                   ? WorldDataStatus::Ready
                   : WorldDataStatus::Unresolved;
    }

    [[nodiscard]] WorldDataStatus ReadProperty(const world_data::WorldPropertyPath& path,
                                               staging::HostType type,
                                               BorrowedView<staging::HostValue> outLanes) noexcept override
    {
        if (path.Component != WORLD_DATA_ANALYTIC_COMPONENT || path.Property != WORLD_DATA_COVERED_DIRECTION)
        {
            return AuthoredWorldSource::ReadProperty(path, type, outLanes);
        }
        constexpr usize AXIS_LANES = 3;
        math::Affine3 pose;
        math::Vector3 axis;
        if (type != staging::HostType::Float32 || outLanes.GetSize() != AXIS_LANES ||
            ReadPose(path.Entity, pose) != WorldDataStatus::Ready ||
            math::TryNormalize(pose.Columns[0], axis) != math::MathStatus::Success)
        {
            return WorldDataStatus::InvalidValue;
        }
        const QJsonObject surface = mEntities.value(ToText(path.Entity))
                                        .value(QStringLiteral("components"))
                                        .toObject()
                                        .value(QLatin1StringView(WORLD_DATA_ANALYTIC_COMPONENT))
                                        .toObject();
        if (surface.value(QStringLiteral("shape")).toString() != QStringLiteral("halfPlane"))
        {
            return WorldDataStatus::Unresolved;
        }
        if (surface.value(QStringLiteral("flipCoveredSide")).toBool() == true)
        {
            axis = axis * -1.0F;
        }
        outLanes[0] = { .Type = type, .Number = static_cast<float64>(axis.X) };
        outLanes[1] = { .Type = type, .Number = static_cast<float64>(axis.Y) };
        outLanes[2] = { .Type = type, .Number = static_cast<float64>(axis.Z) };
        return WorldDataStatus::Ready;
    }

    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, math::Affine3& outEntityToWorld) noexcept override
    {
        QString key = ToText(entity);
        math::Affine3 entityToWorld;
        for (usize depth = 0; mWorldOrNull != nullptr && depth < world_data::MAX_PARENT_DEPTH; ++depth)
        {
            const WorldDataPoses::const_iterator presented = mPosesOrNull->constFind(key);
            if (presented != mPosesOrNull->constEnd())
            {
                outEntityToWorld = math::Compose(*presented, entityToWorld);
                return WorldDataStatus::Ready;
            }
            const QHash<QString, QJsonObject>::const_iterator item = mEntities.constFind(key);
            math::Affine3 entityPlacement;
            const WorldDataPlacement placement = item == mEntities.constEnd()
                                                     ? WorldDataPlacement::None
                                                     : mWorldOrNull->ReadPlacement(*item, entityPlacement);
            if (placement == WorldDataPlacement::None)
            {
                return WorldDataStatus::Unresolved;
            }
            entityToWorld = math::Compose(entityPlacement, entityToWorld);
            if (placement == WorldDataPlacement::InWorld)
            {
                outEntityToWorld = entityToWorld;
                return WorldDataStatus::Ready;
            }
            key = mWorldOrNull->GetParent(*item);
            if (key.isEmpty() == true)
            {
                outEntityToWorld = entityToWorld;
                return WorldDataStatus::Ready;
            }
        }
        return WorldDataStatus::Limit;
    }

private:
    const WorldDataWorld* mWorldOrNull = nullptr;
    const WorldDataPoses* mPosesOrNull = nullptr;
    QHash<QString, QJsonObject> mEntities;
};

/// Keeps UTF-8 text alive while the session copies a declaration.
class TextStorage final
{
public:
    [[nodiscard]] std::string_view Add(const QString& text)
    {
        // The list may move its byte arrays, but never their shared characters.
        mTexts.append(text.toUtf8());
        const QByteArray& bytes = mTexts.last();
        return {bytes.constData(), static_cast<usize>(bytes.size())};
    }
    [[nodiscard]] BorrowedView<const char> AddView(const QString& text)
    {
        const std::string_view stored = Add(text);
        return {stored.data(), stored.size()};
    }

private:
    QList<QByteArray> mTexts;
};

/// Write a selection's names and predicates, without its bindings and count contract.
/// @return False when a name is too long for a World ID.
[[nodiscard]] bool TryWriteFilters(const WorldDataSelection& selection,
                                   TextStorage& inoutTexts,
                                   content::identity_records::WorldQuery& outQuery)
{
    outQuery.Source = selection.Source;
    outQuery.Enabled = selection.Enabled;
    return outQuery.Component.Set(inoutTexts.Add(selection.Component)) == true &&
           outQuery.Tag.Set(inoutTexts.Add(selection.Tag)) == true &&
           outQuery.Kind.Set(inoutTexts.Add(selection.Kind)) == true;
}

[[nodiscard]] QString DecodeField(const uint8* record, const WorldDataField& field)
{
    QStringList lanes;
    for (int32 lane = 0; lane < field.Lanes; ++lane)
    {
        uint32 word = 0;
        const usize offset = static_cast<usize>(field.Offset) + static_cast<usize>(lane) * WORD_BYTES;
        LUDUS_REQUIRE(foundation::TryReadLittleEndian({record + offset, WORD_BYTES}, word) == true);
        lanes.append(field.Type == staging::ValueType::Float32
                         ? QString::number(static_cast<float64>(std::bit_cast<float32>(word)), 'g', DISPLAY_DIGITS)
                     : field.Type == staging::ValueType::Int32 ? QString::number(std::bit_cast<int32>(word))
                                                               : QString::number(word));
    }
    return field.Lanes == 1 ? lanes.first() : QStringLiteral("(%1)").arg(lanes.join(QStringLiteral(", ")));
}
} // namespace

struct WorldDataPreview::State final
{
    parsing::JsonDocument World;
    parsing::JsonDocument Schema;
    /// Outlives the session's declaration, whose query borrows it.
    parsing::JsonDocument Bindings;
    EditorWorldSource Source;
    world_data::WorldDataSession Session;
    world_data::WorldDataCapture Capture;
    QJsonObject Draft;
    QJsonObject SchemaObject;
    QString WorldKey;
    WorldDataEntry Entry;
    WorldDataLayout Layout;
    QString Target;
    const world_data::WorldElementProvider* ProviderOrNull = nullptr;
    WorldDataPoses Poses;
    QString Cause;
    uint64 Frame = 0;
    bool IsWorldBound = false;
    bool IsDeclared = false;
};

WorldDataPreview::WorldDataPreview()
{
    mState.Reset(new State);
}

WorldDataPreview::~WorldDataPreview() = default;

void WorldDataPreview::Reset()
{
    mState.Reset(new State);
    mSnapshot = {};
}

void WorldDataPreview::Fail(WorldDataProblemPlace place, const QString& problem)
{
    mSnapshot.Place = place;
    mSnapshot.Problem = problem;
    mSnapshot.ProblemEntity.clear();
    mSnapshot.ProblemElement.clear();
}

bool WorldDataPreview::bindWorld(const WorldDataPreviewInput& input)
{
    State& state = *mState;
    if (state.IsWorldBound == true && state.Draft == input.World.GetDraft() &&
        state.SchemaObject == input.World.GetSchema())
    {
        return true;
    }
    parsing::JsonDocument world;
    parsing::JsonDocument schema;
    content::identity_records::IdentityRecordError error;
    if (ReadJson(QJsonDocument(input.World.GetDraft()), world) == false ||
        ReadJson(QJsonDocument(input.World.GetSchema()), schema) == false)
    {
        Fail(WorldDataProblemPlace::Selection, QStringLiteral("Open a World to preview its records."));
        return false;
    }
    state.World = foundation::Move(world);
    state.Schema = foundation::Move(schema);
    if (state.Source.Bind(state.World.Root(), state.Schema.Root(), error) !=
        content::identity_records::IdentityRecordStatus::Success)
    {
        state.IsWorldBound = false;
        Fail(WorldDataProblemPlace::Selection, ToText(error.Message.View()));
        return false;
    }
    state.Source.Index(input.World);
    state.Draft = input.World.GetDraft();
    state.SchemaObject = input.World.GetSchema();
    state.IsWorldBound = true;
    return true;
}

void WorldDataPreview::findMatches(const WorldDataEntry& entry)
{
    mSnapshot.Matches.clear();
    const WorldDataSelection& selection = entry.Selection;
    if (selection.Source == WorldQuerySource::Component && selection.Component.isEmpty() == true)
    {
        return;
    }
    TextStorage texts;
    parsing::JsonDocument bindings;
    content::identity_records::WorldQuery query;
    if (TryWriteFilters(selection, texts, query) == false ||
        ReadJson(QJsonDocument(QJsonArray::fromStringList(selection.Entities)), bindings) == false)
    {
        return;
    }
    // A selection above its declared limit still shows what it matched, so the author can narrow it.
    query.Capacity = static_cast<usize>(WorldDocument::MAX_ENTITIES);
    query.Bindings = bindings.Root();
    content::identity_records::WorldQueryResult result;
    content::identity_records::IdentityRecordError error;
    if (mState->Source.Select(query, result, error) != content::identity_records::IdentityRecordStatus::Success)
    {
        return;
    }
    for (const content::identity_records::WorldQueryMember& member : result.Members)
    {
        mSnapshot.Matches.append(ToText(member.Key.View()));
    }
    if (mSnapshot.HasRecords == false)
    {
        mSnapshot.MatchedCount = mSnapshot.Matches.size();
    }
}

bool WorldDataPreview::declare(const WorldDataPreviewInput& input)
{
    State& state = *mState;
    const WorldDataEntry& entry = input.Entry;
    const WorldDataLayout& layout = input.Layout;
    const bool isExpanded = entry.Extraction.IsReadComponent() == false;
    const world_data::WorldElementOperation* operationOrNull =
        FindWorldDataOperationOrNull(input.ProviderOrNull, entry.Extraction.Operation);
    if (entry.Selection.Source == WorldQuerySource::Component && entry.Selection.Component.isEmpty() == true)
    {
        Fail(WorldDataProblemPlace::Selection, QStringLiteral("Choose the component that identifies the sources."));
        return false;
    }
    if (isExpanded == true && operationOrNull == nullptr)
    {
        Fail(WorldDataProblemPlace::Extraction,
             QStringLiteral("No connected provider offers %1. Connect %2, or choose another operation.")
                 .arg(entry.Extraction.Operation, entry.Extraction.Provider));
        return false;
    }
    if (layout.IsReady() == false)
    {
        Fail(WorldDataProblemPlace::Layout,
             layout.Problem.isEmpty() == false ? layout.Problem
             : layout.Type.isEmpty() == true   ? QStringLiteral("Choose the shader struct of one record.")
                                               : QStringLiteral("Reading the layout of %1…").arg(layout.Type));
        return false;
    }
    const QByteArray digest = layout.Keys.value(input.Target);
    if (digest.isEmpty() == true)
    {
        Fail(WorldDataProblemPlace::Layout,
             QStringLiteral("The project tools returned no %1 layout for %2. Update the project's Ludus tools.")
                 .arg(input.Target, layout.Type));
        return false;
    }
    if (isExpanded == false && entry.Selection.IsExactlyOne == false && entry.Selection.Capacity > layout.Capacity)
    {
        Fail(WorldDataProblemPlace::Selection,
             QStringLiteral("The selection allows %1 sources, but the graph input holds %2 records. Lower the "
                            "selection limit, or raise the capacity in Output Layout.")
                 .arg(entry.Selection.Capacity)
                 .arg(layout.Capacity));
        return false;
    }
    const QList<WorldDataSourceField> sources = ListWorldDataSources(state.SchemaObject, entry, operationOrNull);
    const QList<WorldDataIssue> issues = FindWorldDataIssues(layout, sources, entry.Mappings);
    if (issues.isEmpty() == false)
    {
        Fail(WorldDataProblemPlace::Mapping, issues.first().Message);
        return false;
    }

    TextStorage texts;
    world_data::WorldDataDeclaration declaration;
    content::identity_records::WorldQuery& query = declaration.Query;
    parsing::JsonDocument bindings;
    if (TryWriteFilters(entry.Selection, texts, query) == false ||
        ReadJson(QJsonDocument(QJsonArray::fromStringList(entry.Selection.Entities)), bindings) == false)
    {
        Fail(WorldDataProblemPlace::Selection, QStringLiteral("Shorten the component, tag and kind of the selection."));
        return false;
    }
    query.Cardinality =
        entry.Selection.IsExactlyOne == true ? WorldQueryCardinality::ExactlyOne : WorldQueryCardinality::Array;
    query.Capacity = static_cast<usize>(entry.Selection.Capacity);
    query.Bindings = bindings.Root();

    foundation::StaticArray<staging::WorldRecordField, staging::MAX_RECORD_FIELDS> fields{};
    foundation::StaticArray<world_data::WorldDataColumn, staging::MAX_RECORD_FIELDS> columns{};
    foundation::StaticArray<staging::WorldRecordMapping, staging::MAX_RECORD_FIELDS> mappings{};
    foundation::StaticArray<foundation::StaticArray<staging::HostValue, staging::MAX_VECTOR_LANES>,
                            staging::MAX_RECORD_FIELDS>
        constants{};
    usize fieldCount = 0;
    usize columnCount = 0;
    for (const WorldDataField& field : layout.Fields)
    {
        if (fieldCount == staging::MAX_RECORD_FIELDS)
        {
            Fail(WorldDataProblemPlace::Layout,
                 QStringLiteral("Reduce %1 to at most %2 fields.").arg(layout.Type).arg(staging::MAX_RECORD_FIELDS));
            return false;
        }
        const BorrowedView<const char> name = texts.AddView(field.Name);
        const usize lanes = static_cast<usize>(field.Lanes);
        fields[fieldCount] =
        {
            .Name = name,
            .Type = field.Type,
            .Lanes = lanes,
            .Offset = static_cast<usize>(field.Offset),
        };
        // FindWorldDataIssues proved that each field has exactly one valid mapping.
        for (const WorldDataMapping& mapping : entry.Mappings)
        {
            if (mapping.Destination != field.Name)
            {
                continue;
            }
            staging::WorldRecordMapping& output = mappings[fieldCount];
            output.Destination = name;
            staging::HostType type = field.Type == staging::ValueType::Int32    ? staging::HostType::Int32
                                     : field.Type == staging::ValueType::UInt32 ? staging::HostType::UInt32
                                                                                : staging::HostType::Float64;
            if (mapping.Source.isEmpty() == true)
            {
                for (usize lane = 0; lane < lanes; ++lane)
                {
                    constants[fieldCount][lane] =
                    {
                        .Type = type,
                        .Number = mapping.Constant[static_cast<qsizetype>(lane)],
                    };
                }
                output.Constant = {constants[fieldCount].GetData(), lanes};
            }
            else
            {
                const WorldDataSourceField& source = sources[FindWorldDataSource(sources, mapping.Source)];
                static_cast<void>(TryGetWorldDataHostType(source, field, type));
                // One column for each field: two fields may read the same source with different host types.
                output.Source = texts.AddView(QStringLiteral("%1.%2").arg(source.Id, field.Name));
                output.Unit = texts.AddView(source.Unit);
                output.Space = texts.AddView(source.Space);
                columns[columnCount++] =
                {
                    .Input =
                    {
                        .Name = output.Source,
                        .Type = type,
                        .Lanes = lanes,
                        .Unit = output.Unit,
                        .Space = output.Space,
                    },
                    .Kind = source.Kind,
                    .Component = texts.Add(source.Component),
                    .Property = texts.Add(source.Property),
                };
            }
            output.Convert =
                type == staging::HostType::Float64 ? staging::Conversion::RoundToNearest : staging::Conversion::Exact;
        }
        ++fieldCount;
    }
    declaration.Layout.Resource =
        texts.AddView(entry.Input.isEmpty() == true ? QStringLiteral("World Data") : entry.Input);
    declaration.Layout.Key.Target = GetTarget(input.Target);
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        declaration.Layout.Key.Digest[i] = static_cast<uint8>(digest[static_cast<qsizetype>(i)]);
    }
    declaration.Layout.Stride = static_cast<usize>(layout.Stride);
    declaration.Layout.Capacity = static_cast<usize>(layout.Capacity);
    declaration.Layout.Fields = {fields.GetData(), fieldCount};
    declaration.Columns = {columns.GetData(), columnCount};
    declaration.Mappings = {mappings.GetData(), fieldCount};

    foundation::StaticArray<world_data::WorldElementPredicate, world_data::MAX_ELEMENT_PREDICATES> predicates{};
    if (isExpanded == true)
    {
        usize predicateCount = 0;
        for (const WorldDataPredicate& predicate : entry.Extraction.Predicates)
        {
            if (predicateCount == world_data::MAX_ELEMENT_PREDICATES)
            {
                break;
            }
            predicates[predicateCount++] =
            {
                .Field = texts.Add(predicate.Field),
                .Lane = static_cast<usize>(predicate.Lane),
                .Comparison = predicate.Comparison,
                .Value = predicate.Value,
            };
        }
        declaration.Elements =
        {
            .ProviderOrNull = input.ProviderOrNull,
            .Operation = texts.Add(entry.Extraction.Operation),
            .InputDomain = texts.Add(entry.Extraction.InputDomain),
            .ElementType = texts.Add(entry.Extraction.ElementType),
            .Space = entry.Extraction.Space,
            .Coverage = entry.Extraction.Coverage,
            .Cardinality = entry.Extraction.IsExactlyOne == true ? WorldQueryCardinality::ExactlyOne
                                                                 : WorldQueryCardinality::Array,
            .MaxElements = static_cast<usize>(entry.Extraction.MaxElements),
            .Filter = { .Predicates = {predicates.GetData(), predicateCount} },
        };
    }
    world_data::WorldDataError error;
    if (state.Session.Activate({&declaration, 1}, state.Source, nullptr, error) != WorldDataStatus::Ready)
    {
        acceptError(error);
        return false;
    }
    // The new activation borrows these bindings; the previous one no longer needs the old document.
    state.Bindings = foundation::Move(bindings);
    return true;
}

bool WorldDataPreview::Refresh(const WorldDataPreviewInput& input)
{
    if (mState->WorldKey != input.WorldKey)
    {
        // A repeated version number would make another World's records look like the ones already published.
        const uint64 version = mSnapshot.Version;
        Reset();
        mSnapshot.Version = version;
        mState->WorldKey = input.WorldKey;
    }
    State& state = *mState;
    const bool isEntryChanged = (state.Entry == input.Entry) == false;
    const bool isLayoutChanged = (state.Layout == input.Layout) == false || state.Target != input.Target;
    const bool isProviderChanged = state.ProviderOrNull != input.ProviderOrNull;
    const bool arePosesChanged = (state.Poses == input.Poses) == false;
    if (isEntryChanged == true || isLayoutChanged == true || isProviderChanged == true)
    {
        state.IsDeclared = false;
        state.Entry = input.Entry;
        state.Layout = input.Layout;
        state.Target = input.Target;
        state.ProviderOrNull = input.ProviderOrNull;
    }
    state.Cause = mSnapshot.HasRecords == false ? QStringLiteral("First version")
                  : isEntryChanged == true      ? QStringLiteral("Declaration edited")
                  : isLayoutChanged == true     ? QStringLiteral("Shader layout changed")
                  : isProviderChanged == true   ? QStringLiteral("Provider changed")
                  : arePosesChanged == true     ? QStringLiteral("Pose presented")
                                                : QStringLiteral("World edited");
    state.Poses = input.Poses;
    const QJsonObject previousSchema = state.SchemaObject;
    state.Source.SetWorld(&input.World, &state.Poses);
    bool isReady = bindWorld(input);
    if (isReady == true)
    {
        findMatches(input.Entry);
    }
    if (isReady == true && (state.IsDeclared == false || previousSchema != state.SchemaObject))
    {
        // A schema edit can invalidate a mapping, so check the declaration again.
        state.IsDeclared = declare(input);
        isReady = state.IsDeclared;
    }
    if (isReady == true)
    {
        static_cast<void>(state.Session.Invalidate());
        ++state.Frame;
        if (state.Session.Present(state.Frame) == runtime::variables::Progress::Ready)
        {
            const world_data::WorldDataRecords records = state.Session.GetRecords(0);
            if (input.ShouldCountFilteredElements == true &&
                input.Entry.Extraction.Coverage == world_data::WorldElementCoverage::Complete &&
                records.GetActiveCount() != records.ExtractedCount)
            {
                Fail(WorldDataProblemPlace::Extraction,
                     QStringLiteral("The filter keeps %1 of %2 elements. Remove the filter or choose Partial coverage.")
                         .arg(records.GetActiveCount())
                         .arg(records.ExtractedCount));
                isReady = false;
            }
            else
            {
                acceptRecords(input);
            }
        }
        else
        {
            acceptError(state.Session.GetError(0));
            isReady = false;
        }
    }
    state.Source.SetWorld(nullptr, nullptr);
    return isReady;
}

void WorldDataPreview::acceptRecords(const WorldDataPreviewInput& input)
{
    State& state = *mState;
    const world_data::WorldDataRecords records = state.Session.GetRecords(0);
    const world_data::WorldDataRecords previous = state.Capture.GetRecords();
    const QByteArray bytes(reinterpret_cast<const char*>(records.Bytes.GetDataOrNull()),
                           static_cast<qsizetype>(records.Bytes.GetSize()));
    const QByteArray key = input.Layout.Keys.value(input.Target);
    bool isSame = mSnapshot.HasRecords == true && bytes == mSnapshot.Bytes && key == mSnapshot.Key &&
                  mSnapshot.Capacity == input.Layout.Capacity && previous.IsExpanded == records.IsExpanded &&
                  previous.Elements.GetSize() == records.Elements.GetSize() &&
                  previous.Members.GetSize() == records.Members.GetSize();
    for (usize i = 0; isSame == true && i < records.Members.GetSize(); ++i)
    {
        isSame = previous.Members[i].Key.View() == records.Members[i].Key.View();
    }
    for (usize i = 0; isSame == true && i < records.Elements.GetSize(); ++i)
    {
        isSame = previous.Elements[i].Member == records.Elements[i].Member &&
                 previous.Elements[i].Key == records.Elements[i].Key;
    }
    int64 changedRows = static_cast<int64>(records.GetActiveCount());
    if (mSnapshot.HasRecords == true && mSnapshot.Stride == input.Layout.Stride && mSnapshot.Key == key)
    {
        changedRows = 0;
        for (int64 row = 0; row < static_cast<int64>(records.GetActiveCount()); ++row)
        {
            const qsizetype offset = static_cast<qsizetype>(row * mSnapshot.Stride);
            const qsizetype size = static_cast<qsizetype>(mSnapshot.Stride);
            changedRows +=
                offset + size > mSnapshot.Bytes.size() || QByteArrayView(bytes).sliced(offset, size) !=
                                                              QByteArrayView(mSnapshot.Bytes).sliced(offset, size)
                    ? 1
                    : 0;
        }
    }
    if (state.Capture.TryCopy(records) == false)
    {
        Fail(WorldDataProblemPlace::Selection, QStringLiteral("Memory is full. Free memory, then preview again."));
        return;
    }
    mSnapshot.Problem.clear();
    mSnapshot.Place = WorldDataProblemPlace::None;
    mSnapshot.ProblemEntity.clear();
    mSnapshot.ProblemElement.clear();
    mSnapshot.MatchedCount = static_cast<int64>(records.Members.GetSize());
    mSnapshot.ExtractedCount =
        static_cast<int64>(records.IsExpanded == true ? records.ExtractedCount : records.Members.GetSize());
    mSnapshot.OmittedCount = static_cast<int64>(records.OmittedCount);
    mSnapshot.ActiveCount = static_cast<int64>(records.GetActiveCount());
    if (isSame == true)
    {
        return;
    }
    mSnapshot.HasRecords = true;
    ++mSnapshot.Version;
    mSnapshot.Capacity = input.Layout.Capacity;
    mSnapshot.Stride = input.Layout.Stride;
    mSnapshot.Bytes = bytes;
    mSnapshot.Key = key;
    mSnapshot.Fields = input.Layout.Fields;
    mSnapshot.Members.clear();
    for (const content::identity_records::WorldQueryMember& member : records.Members)
    {
        mSnapshot.Members.append(ToText(member.Key.View()));
    }
    mSnapshot.Reason =
        QStringLiteral("%1 · %2 of %3 records changed").arg(state.Cause).arg(changedRows).arg(mSnapshot.ActiveCount);
}

void WorldDataPreview::acceptError(const world_data::WorldDataError& error)
{
    const bool isExpanded = mState->Entry.Extraction.IsReadComponent() == false;
    WorldDataProblemPlace place = WorldDataProblemPlace::Selection;
    if (error.HasElement == true || error.Status == WorldDataStatus::Unsupported ||
        error.Status == WorldDataStatus::Incomplete ||
        (isExpanded == true &&
         (error.Status == WorldDataStatus::InvalidPlan || error.Status == WorldDataStatus::Limit)))
    {
        place = WorldDataProblemPlace::Extraction;
    }
    else if (error.Status == WorldDataStatus::InvalidValue || error.Status == WorldDataStatus::InvalidPlan)
    {
        place = WorldDataProblemPlace::Mapping;
    }
    Fail(place, ToText(error.Message.View()));
    if (mSnapshot.Problem.isEmpty() == true)
    {
        mSnapshot.Problem = QStringLiteral("The World Data could not be packed. Check its selection and mapping.");
    }
    if (mSnapshot.Problem.endsWith(QLatin1Char('.')) == false)
    {
        mSnapshot.Problem += QLatin1Char('.');
    }
    mSnapshot.ProblemEntity = ToText(error.Entity.View());
    mSnapshot.ProblemElement = error.HasElement == true ? ToText(error.Element) : QString();
}

WorldDataRow WorldDataPreview::GetRow(int64 index) const
{
    WorldDataRow row;
    const world_data::WorldDataRecords records = mState->Capture.GetRecords();
    if (index < 0 || static_cast<usize>(index) >= records.GetActiveCount())
    {
        return row;
    }
    const usize position = static_cast<usize>(index);
    const usize member = records.IsExpanded == true ? records.Elements[position].Member : position;
    row.Entity = ToText(records.Members[member].Key.View());
    row.Element = records.IsExpanded == true ? ToText(records.Elements[position].Key) : QString();
    const uint8* record =
        reinterpret_cast<const uint8*>(mSnapshot.Bytes.constData()) + position * static_cast<usize>(mSnapshot.Stride);
    for (const WorldDataField& field : mSnapshot.Fields)
    {
        row.Values.append(DecodeField(record, field));
    }
    return row;
}
} // namespace ludus::editor
