#include "fence_world.hpp"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <catch2/catch_test_macros.hpp>

#include <bit>
#include <span>

namespace ludus::runtime::world_data::tests
{
namespace
{
using content::Digest;
using content::Hasher;
using content::identity_records::IdentityRecordError;
using content::identity_records::IdentityRecordStatus;
using content::identity_records::WorldQuery;
using content::identity_records::WorldQueryCardinality;
using content::identity_records::WorldQueryResult;

constexpr usize EDGE_LANES = 8;
constexpr StaticArray<WorldElementField, 4> EDGE_FIELDS{{
    {
        .Input = {"Edge.PointLocal", HostType::Float32, FLOAT3_LANES, "m", "Local"},
        .Kind = WorldElementFieldKind::Point,
    },
    {
        .Input = {"Edge.NormalLocal", HostType::Float32, FLOAT3_LANES, {}, "Local"},
        .Kind = WorldElementFieldKind::Direction,
    },
    { .Input = {"Edge.Width", HostType::Float64, 1, "m"} },
    { .Input = {"Edge.Side", HostType::UInt32, 1} },
}};
constexpr StaticArray<std::string_view, 2> EDGE_COMPONENTS{{"fence", "gate"}};
constexpr StaticArray<WorldElementOperation, 2> OPERATIONS{{
    {
        .Id = "sketch",
        .InputDomain = "fence",
        .ElementType = "edge",
        .Fields = EDGE_FIELDS,
        .Components = EDGE_COMPONENTS,
        .MaxElements = MAX_FENCE_EDGES,
    },
    {
        .Id = "edges",
        .InputDomain = "fence",
        .ElementType = "edge",
        .Fields = EDGE_FIELDS,
        .Components = EDGE_COMPONENTS,
        .MaxElements = MAX_FENCE_EDGES,
        .CanProveCoverage = true,
    },
}};

constexpr StaticArray<WorldRecordField, EDGE_FIELD_COUNT> RECORD_FIELDS{{
    {"PointWorld", ValueType::Float32, FLOAT3_LANES, 0},
    {"Width", ValueType::Float32, 1, 12},
    {"NormalWorld", ValueType::Float32, FLOAT3_LANES, 16},
    {"Side", ValueType::UInt32, 1, SIDE_OFFSET},
    {"Tint", ValueType::Float32, 1, TINT_OFFSET},
}};
constexpr StaticArray<WorldDataColumn, EDGE_FIELD_COUNT> EDGE_COLUMNS{{
    {
        .Input = {"Edge.PointWorld", HostType::Float32, FLOAT3_LANES, "m", "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.PointLocal",
    },
    {
        .Input = {"Edge.NormalWorld", HostType::Float32, FLOAT3_LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.NormalLocal",
    },
    {
        .Input = {"Edge.Width", HostType::Float64, 1, "m"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.Width",
    },
    {
        .Input = {"Edge.Side", HostType::UInt32, 1},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.Side",
    },
    { .Input = {"Fence.Tint", HostType::Float32, 1}, .Component = "fence", .Property = "tint" },
}};
constexpr StaticArray<WorldRecordMapping, 3> EDGE_MAPPINGS{{
    { .Destination = "PointWorld", .Source = "Edge.PointWorld", .Unit = "m", .Space = "World" },
    { .Destination = "NormalWorld", .Source = "Edge.NormalWorld", .Space = "World" },
    {
        .Destination = "Width",
        .Source = "Edge.Width",
        .Unit = "m",
        .Convert = render_script_staging::Conversion::RoundToNearest,
    },
}};

template <typename ValueType>
void AddValue(Hasher& inoutHasher, const ValueType& value) noexcept
{
    (void)inoutHasher.Add({reinterpret_cast<const uint8*>(&value), sizeof(value)});
}

void AddText(Hasher& inoutHasher, std::string_view text) noexcept
{
    AddValue(inoutHasher, text.size());
    (void)inoutHasher.Add({reinterpret_cast<const uint8*>(text.data()), text.size()});
}

[[nodiscard]] bool AreEqual(const WorldDataRecords& left, const WorldDataRecords& right) noexcept
{
    if (left.Bytes.GetSize() != right.Bytes.GetSize() || left.Members.GetSize() != right.Members.GetSize() ||
        left.Elements.GetSize() != right.Elements.GetSize() || left.ExtractedCount != right.ExtractedCount ||
        left.OmittedCount != right.OmittedCount || left.IsExpanded != right.IsExpanded)
    {
        return false;
    }
    bool isEqual = true;
    for (usize i = 0; i < left.Bytes.GetSize(); ++i)
    {
        isEqual = isEqual == true && left.Bytes[i] == right.Bytes[i];
    }
    for (usize i = 0; i < left.Members.GetSize(); ++i)
    {
        isEqual = isEqual == true && left.Members[i].Key.View() == right.Members[i].Key.View();
    }
    for (usize row = 0; row < left.Elements.GetSize(); ++row)
    {
        isEqual = isEqual == true && left.Elements[row].Member == right.Elements[row].Member &&
                  left.Elements[row].Key == right.Elements[row].Key;
    }
    return isEqual;
}

/// Each row's owner must lead back to that row.
void RequireOwners(const WorldDataRecords& records)
{
    REQUIRE(records.GetActiveCount() * records.Stride == records.Bytes.GetSize());
    bool areFound = true;
    usize total = 0;
    for (const content::identity_records::WorldQueryMember& member : records.Members)
    {
        WorldDataRange rows;
        areFound = areFound == true && records.FindRows(member.Key.View(), rows) == true && rows.First == total;
        total += rows.Count;
    }
    for (usize row = 0; row < records.Elements.GetSize(); ++row)
    {
        const WorldElementRow& owner = records.Elements[row];
        usize found = records.Elements.GetSize();
        areFound = areFound == true && owner.Member < records.Members.GetSize() &&
                   records.FindElement(
                       {
                           .Entity = records.Members[owner.Member].Key.View(),
                           .Key = owner.Key,
                       },
                       found) == true &&
                   found == row;
    }
    REQUIRE(areFound == true);
    REQUIRE((records.IsExpanded == false || total == records.Elements.GetSize()) == true);
}
} // namespace

FenceEntity& FenceWorld::Add(std::string_view key, usize postCount, std::string_view parent)
{
    FenceEntity entity;
    REQUIRE(entity.Key.Set(key) == true);
    REQUIRE(entity.Parent.Set(parent) == true);
    REQUIRE(postCount <= MAX_POSTS);
    entity.PostCount = postCount;
    for (usize i = 0; i < MAX_POSTS; ++i)
    {
        entity.Posts[i] = static_cast<uint32>(i);
    }
    REQUIRE(Entities.TryAdd(entity) == true);
    foundation::Sort(
        Entities.GetData(),
        Entities.GetSize(),
        [](const FenceEntity& left, const FenceEntity& right) noexcept { return left.Key.View() < right.Key.View(); });
    return Get(key);
}

void FenceWorld::Remove(std::string_view key)
{
    usize kept = 0;
    for (usize i = 0; i < Entities.GetSize(); ++i)
    {
        if (Entities[i].Key.View() != key)
        {
            Entities[kept++] = Entities[i];
        }
    }
    REQUIRE(kept + 1 == Entities.GetSize());
    REQUIRE(Entities.TryResize(kept) == true);
}

FenceEntity& FenceWorld::Get(std::string_view key)
{
    for (FenceEntity& entity : Entities)
    {
        if (entity.Key.View() == key)
        {
            return entity;
        }
    }
    FAIL("Unknown fence entity");
    return Entities[0];
}

const FenceEntity* FenceWorld::findOrNull(std::string_view key) const noexcept
{
    for (const FenceEntity& entity : Entities)
    {
        if (entity.Key.View() == key)
        {
            return &entity;
        }
    }
    return nullptr;
}

IdentityRecordStatus
FenceWorld::Select(const WorldQuery& query, WorldQueryResult& outResult, IdentityRecordError& outError) noexcept
{
    WorldQueryResult result;
    for (const FenceEntity& entity : Entities)
    {
        if (entity.IsFence == false)
        {
            continue;
        }
        // The shape is left out, so only the provider's revision can reveal an unannounced edit of it.
        Hasher hasher;
        AddText(hasher, entity.Parent.View());
        AddValue(hasher, entity.Tint);
        AddValue(hasher, entity.Position);
        if (result.Members.TryAdd({ .Key = entity.Key, .FieldRevision = hasher.Finish() }) == false)
        {
            return IdentityRecordStatus::OutOfMemory;
        }
    }
    const usize count = result.Members.GetSize();
    if (count > query.Capacity || (query.Cardinality == WorldQueryCardinality::ExactlyOne && count != 1))
    {
        (void)outError.Message.Set("Narrow the fence query");
        return IdentityRecordStatus::Limit;
    }
    outResult = foundation::Move(result);
    return IdentityRecordStatus::Success;
}

WorldDataStatus FenceWorld::ReadParent(std::string_view entity, content::ResourceId& outParent) noexcept
{
    const FenceEntity* itemOrNull = findOrNull(entity);
    if (itemOrNull == nullptr)
    {
        return WorldDataStatus::Unresolved;
    }
    outParent = itemOrNull->Parent;
    return WorldDataStatus::Ready;
}

WorldDataStatus FenceWorld::ReadPose(std::string_view entity, Affine3& outEntityToWorld) noexcept
{
    Affine3 entityToWorld;
    while (entity.empty() == false)
    {
        const FenceEntity* itemOrNull = findOrNull(entity);
        if (itemOrNull == nullptr)
        {
            return WorldDataStatus::Unresolved;
        }
        const float32 cosine = foundation::math::Cos(itemOrNull->Angle);
        const float32 sine = foundation::math::Sin(itemOrNull->Angle);
        const Vector3 scale = itemOrNull->Scale;
        const Affine3 entityToParent{
            {{cosine * scale.X, sine * scale.X, 0}, {-sine * scale.Y, cosine * scale.Y, 0}, {0, 0, scale.Z}},
            itemOrNull->Position};
        entityToWorld = foundation::math::Compose(entityToParent, entityToWorld);
        entity = itemOrNull->Parent.View();
    }
    outEntityToWorld = entityToWorld;
    return WorldDataStatus::Ready;
}

WorldDataStatus
FenceWorld::ReadProperty(const WorldPropertyPath& path, HostType type, BorrowedView<HostValue> outLanes) noexcept
{
    const FenceEntity* itemOrNull = findOrNull(path.Entity);
    if (itemOrNull == nullptr || path.Component != "fence" || path.Property != "tint")
    {
        return WorldDataStatus::Unresolved;
    }
    if (outLanes.GetSize() != 1)
    {
        return WorldDataStatus::InvalidValue;
    }
    outLanes[0] = { .Type = type, .Number = itemOrNull->Tint };
    return WorldDataStatus::Ready;
}

BorrowedView<const WorldElementOperation> FenceWorld::GetOperations() const noexcept
{
    return OPERATIONS;
}

WorldDataStatus
FenceWorld::Inspect(usize /*operation*/, std::string_view entity, WorldElementInspection& outInspection) noexcept
{
    const FenceEntity* itemOrNull = findOrNull(entity);
    if (itemOrNull == nullptr)
    {
        return WorldDataStatus::Unresolved;
    }
    if (itemOrNull->IsMesh == true)
    {
        return WorldDataStatus::Unsupported;
    }
    Hasher hasher;
    AddValue(hasher, itemOrNull->Width);
    AddValue(hasher, itemOrNull->CurveCount);
    AddValue(hasher, itemOrNull->PostCount);
    for (usize i = 0; i < itemOrNull->PostCount; ++i)
    {
        AddValue(hasher, itemOrNull->Posts[i]);
    }
    AddText(hasher, itemOrNull->Gate.View());
    if (itemOrNull->Gate.Length != 0)
    {
        const FenceEntity* gateOrNull = findOrNull(itemOrNull->Gate.View());
        if (gateOrNull == nullptr)
        {
            return WorldDataStatus::Unresolved;
        }
        AddValue(hasher, gateOrNull->Position);
        AddValue(hasher, gateOrNull->Width);
    }
    outInspection.Revision = hasher.Finish();
    outInspection.MaxElements = itemOrNull->PostCount * EDGES_PER_POST;
    return WorldDataStatus::Ready;
}

WorldDataStatus
FenceWorld::Extract(usize /*operation*/, std::string_view entity, WorldElementWriter& inoutWriter) noexcept
{
    const FenceEntity* itemOrNull = findOrNull(entity);
    if (itemOrNull == nullptr)
    {
        return WorldDataStatus::Unresolved;
    }
    float32 shift = 0;
    float64 width = itemOrNull->Width;
    if (itemOrNull->Gate.Length != 0)
    {
        const FenceEntity* gateOrNull = findOrNull(itemOrNull->Gate.View());
        if (gateOrNull == nullptr || inoutWriter.TryAddDependency(itemOrNull->Gate.View()) == false)
        {
            return WorldDataStatus::Unresolved;
        }
        // The gate is a child of the fence, so its own position is relative to the fence.
        shift = gateOrNull->Position.X;
        width += gateOrNull->Width;
    }
    for (usize i = 0; i < itemOrNull->CurveCount; ++i)
    {
        inoutWriter.AddOmission();
    }
    const usize extraCount = Fault == ProviderFault::ExceededBound ? 1 : 0;
    for (usize i = 0; i < itemOrNull->PostCount + extraCount; ++i)
    {
        const uint32 post = itemOrNull->Posts[i];
        for (uint32 side = 0; side < EDGES_PER_POST; ++side)
        {
            const float32 direction = side == 0 ? -1.0F : 1.0F;
            const float32 center = static_cast<float32>(post) * 2 + shift;
            StaticArray<HostValue, EDGE_LANES> lanes{};
            for (HostValue& lane : lanes)
            {
                lane.Type = HostType::Float32;
            }
            lanes[0].Number = static_cast<float64>(center + direction * 0.5F);
            lanes[FLOAT3_LANES].Number = static_cast<float64>(direction) * (Fault == ProviderFault::LongNormal ? 2 : 1);
            lanes[EDGE_LANES - 2] = { .Type = HostType::Float64, .Number = width };
            lanes[EDGE_LANES - 1] = { .Type = HostType::UInt32, .Number = static_cast<float64>(side) };
            const Digest key = Fault == ProviderFault::RepeatedKey ? Digest{} : MakeEdgeKey(post, side);
            const usize laneCount = Fault == ProviderFault::MissingLane ? EDGE_LANES - 1 : EDGE_LANES;
            if (inoutWriter.TryAdd(key, {lanes.GetData(), laneCount}) == false)
            {
                return Fault == ProviderFault::InvisibleRefusal ? WorldDataStatus::Ready
                                                                : WorldDataStatus::InvalidValue;
            }
        }
    }
    return WorldDataStatus::Ready;
}

content::Digest MakeEdgeKey(uint32 post, uint32 side)
{
    const StaticArray<uint32, 2> words{{post, side}};
    return content::Hash({reinterpret_cast<const uint8*>(words.GetData()), sizeof(words)});
}

WorldDataDeclaration MakeEdgeDeclaration(FenceWorld& inoutWorld, usize capacity)
{
    WorldDataDeclaration declaration;
    REQUIRE(declaration.Query.Component.Set("fence") == true);
    declaration.Query.Capacity = MAX_FENCE_EDGES;
    declaration.Layout = {"Main/fence", EDGE_KEY, EDGE_STRIDE, capacity, RECORD_FIELDS};
    declaration.Columns = EDGE_COLUMNS;
    declaration.Mappings = EDGE_MAPPINGS;
    declaration.Elements.ProviderOrNull = &inoutWorld;
    declaration.Elements.Operation = "edges";
    declaration.Elements.InputDomain = "fence";
    declaration.Elements.ElementType = "edge";
    declaration.Elements.MaxElements = EDGE_BOUND;
    return declaration;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
uint32 ReadWord(const WorldDataRecords& records, usize row, usize offset)
{
    StaticArray<uint8, sizeof(uint32)> bytes{};
    REQUIRE(row * records.Stride + offset + bytes.GetSize() <= records.Bytes.GetSize());
    for (usize i = 0; i < bytes.GetSize(); ++i)
    {
        bytes[i] = records.Bytes[row * records.Stride + offset + i];
    }
    return std::bit_cast<uint32>(bytes);
}

float32 ReadFloat(const WorldDataRecords& records, usize row, usize offset)
{
    return std::bit_cast<float32>(ReadWord(records, row, offset));
}

void RequireFullElementParity(FenceWorld& inoutWorld,
                              const WorldDataSession& session,
                              const WorldDataDeclaration& declaration)
{
    WorldDataSession full;
    WorldDataError error;
    REQUIRE(full.Activate({&declaration, 1}, inoutWorld, nullptr, error) == WorldDataStatus::Ready);
    const Progress progress = full.Present(1);
    REQUIRE(full.GetError(0).Status == session.GetError(0).Status);
    if (progress == Progress::Ready)
    {
        REQUIRE(AreEqual(session.GetRecords(0), full.GetRecords(0)) == true);
    }
}

void RequireIdentityChanges(const WorldDataRecords& before, const WorldDataRecords& after)
{
    if (before.Version == after.Version)
    {
        REQUIRE(AreEqual(before, after) == true);
        return;
    }
    REQUIRE(after.Version == before.Version + 1);
    bool isRemapped = before.GetActiveCount() != after.GetActiveCount();
    usize removed = 0;
    bool areRemovedNamed = true;
    for (usize row = 0; row < before.Elements.GetSize(); ++row)
    {
        const WorldElementId owner
        {
            .Entity = before.Members[before.Elements[row].Member].Key.View(),
            .Key = before.Elements[row].Key,
        };
        usize next = after.GetActiveCount();
        const bool isKept = after.FindElement(owner, next);
        isRemapped = isRemapped == true || isKept == false || next != row;
        if (isKept == true)
        {
            continue;
        }
        bool isNamed = false;
        for (const WorldRemovedElement& element : after.RemovedElements)
        {
            isNamed = isNamed == true || (element.Entity.View() == owner.Entity && element.Key == owner.Key);
        }
        areRemovedNamed = areRemovedNamed == true && isNamed == true;
        ++removed;
    }
    REQUIRE(areRemovedNamed == true);
    REQUIRE(after.RemovedElements.GetSize() == removed);
    REQUIRE(after.IsRemapped == isRemapped);
    usize removedMembers = 0;
    for (const content::identity_records::WorldQueryMember& member : before.Members)
    {
        WorldDataRange rows;
        removedMembers += after.FindRows(member.Key.View(), rows) == true ? 0 : 1;
    }
    REQUIRE(after.Removed.GetSize() == removedMembers);
}

FenceFixture::FenceFixture() : Declaration(MakeEdgeDeclaration(World)) {}

void FenceFixture::Activate(WorldDataJobRunner* inoutRunnerOrNull)
{
    WorldDataError error;
    REQUIRE(Session.Activate({&Declaration, 1}, World, inoutRunnerOrNull, error) == WorldDataStatus::Ready);
}

void FenceFixture::Commit(const WorldChange& change)
{
    REQUIRE(Session.Commit({&change, 1}) == Progress::Ready);
}

void FenceFixture::CommitEdit(std::string_view entity)
{
    Commit({ .Entity = entity, .Kind = WorldChangeKind::Component, .Component = "fence" });
}

void FenceFixture::Replace()
{
    WorldDataError error;
    REQUIRE(Session.Replace(0, Declaration, error) == WorldDataStatus::Ready);
}

WorldDataRecords FenceFixture::Present()
{
    WorldDataCapture before;
    REQUIRE(before.TryCopy(Session.GetRecords(0)) == true);
    const Progress progress = Session.Present(++Frame);
    INFO(Session.GetError(0).Message.View());
    REQUIRE(progress == Progress::Ready);
    const WorldDataRecords records = Session.GetRecords(0);
    Consumer.Follow(records);
    REQUIRE(Consumer.Matches(records) == true);
    REQUIRE(records.LastRevision == Session.GetRevision());
    RequireOwners(records);
    if (before.GetRecords().IsExpanded == true && records.IsExpanded == true)
    {
        RequireIdentityChanges(before.GetRecords(), records);
    }
    RequireFullElementParity(World, Session, Declaration);
    return records;
}

WorldDataError FenceFixture::PresentFailure()
{
    WorldDataCapture before;
    REQUIRE(before.TryCopy(Session.GetRecords(0)) == true);
    REQUIRE(Session.Present(++Frame) == Progress::Blocked);
    const WorldDataRecords records = Session.GetRecords(0);
    REQUIRE(records.Version == before.GetRecords().Version);
    REQUIRE(AreEqual(records, before.GetRecords()) == true);
    const WorldDataError error = Session.GetError(0);
    REQUIRE(error.Status != WorldDataStatus::Ready);
    REQUIRE(error.Message.Length != 0);
    RequireFullElementParity(World, Session, Declaration);
    return error;
}
} // namespace ludus::runtime::world_data::tests
