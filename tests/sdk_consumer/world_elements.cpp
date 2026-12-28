// Installed element expansion through a host loop. A synthetic rack provider turns each slot into two edges.
// Every frame compares rows, owners and counts with a full extraction by a new session.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/content/content.h>
#include <ludus/content/identity_records/world_query.h>
#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/runtime/world_data/elements.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::world_data;
using ludus::content::Digest;
namespace records = ludus::content::identity_records;
namespace staging = ludus::runtime::render_script_staging;
namespace world = ludus::gameplay::world;
using ludus::runtime::variables::Progress;

constexpr usize LANES = 3;
constexpr usize STRIDE = 32;
constexpr usize NORMAL_OFFSET = 16;
constexpr usize SIDE_OFFSET = 12;
constexpr usize ROW_CAPACITY = 6;
constexpr usize ELEMENT_BOUND = 8;
constexpr usize EDGES_PER_SLOT = 2;
constexpr usize RACK_COUNT = 2;
constexpr usize ELEMENT_LANES = 7;
constexpr usize FIELD_COUNT = 3;

constexpr StaticArray<WorldElementField, FIELD_COUNT> ELEMENT_FIELDS{{
    { .Input = {"Edge.Point", staging::HostType::Float32, LANES, "m", "Local"}, .Kind = WorldElementFieldKind::Point },
    {
        .Input = {"Edge.Normal", staging::HostType::Float32, LANES, {}, "Local"},
        .Kind = WorldElementFieldKind::Direction,
    },
    { .Input = {"Edge.Side", staging::HostType::UInt32, 1} },
}};
constexpr std::string_view RACK_COMPONENT = "rack";
constexpr WorldElementOperation SLOT_EDGES
{
    .Id = "slot-edges",
    .InputDomain = "rack",
    .ElementType = "edge",
    .Fields = ELEMENT_FIELDS,
    .Components = {&RACK_COMPONENT, 1},
    .MaxElements = ELEMENT_BOUND,
    .CanProveCoverage = true,
};

/// Stands in for the digest that the graph compiler generates.
constexpr staging::WorldRecordKey KEY{ludus::content::render_graph_format::ShaderTarget::Metal, {{2}}};
constexpr StaticArray<staging::WorldRecordField, FIELD_COUNT> FIELDS{{
    {"PointWorld", staging::ValueType::Float32, LANES, 0},
    {"Side", staging::ValueType::UInt32, 1, SIDE_OFFSET},
    {"NormalWorld", staging::ValueType::Float32, LANES, NORMAL_OFFSET},
}};
constexpr StaticArray<WorldDataColumn, FIELD_COUNT> COLUMNS{{
    {
        .Input = {"Edge.PointWorld", staging::HostType::Float32, LANES, "m", "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.Point",
    },
    {
        .Input = {"Edge.NormalWorld", staging::HostType::Float32, LANES, {}, "World"},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.Normal",
    },
    {
        .Input = {"Edge.Side", staging::HostType::UInt32, 1},
        .Kind = WorldDataColumnKind::Element,
        .Property = "Edge.Side",
    },
}};
constexpr StaticArray<staging::WorldRecordMapping, 2> MAPPINGS{{
    { .Destination = "PointWorld", .Unit = "m", .Space = "World" },
    { .Destination = "NormalWorld", .Space = "World" },
}};

struct Rack final
{
    std::string_view Key = "";
    /// Position on the World X axis.
    float32 Offset = 0;
    /// Stable ID of the first slot. The others follow it.
    uint32 FirstSlot = 0;
    uint32 SlotCount = 0;
};

[[nodiscard]] Digest HashWords(uint32 first, uint32 second) noexcept
{
    const StaticArray<uint32, 2> words{{first, second}};
    return ludus::content::Hash({reinterpret_cast<const uint8*>(words.GetData()), sizeof(words)});
}

/// Two racks on a turntable.
class Workshop final : public WorldDataSource, public WorldElementProvider
{
public:
    [[nodiscard]] records::IdentityRecordStatus Select(const records::WorldQuery& query,
                                                       records::WorldQueryResult& outResult,
                                                       records::IdentityRecordError& /*outError*/) noexcept override
    {
        records::WorldQueryResult result;
        for (const Rack& rack : Racks)
        {
            records::WorldQueryMember member;
            if (result.Members.GetSize() == query.Capacity || member.Key.Set(rack.Key) == false ||
                result.Members.TryAdd(member) == false)
            {
                return records::IdentityRecordStatus::Limit;
            }
        }
        outResult = Move(result);
        return records::IdentityRecordStatus::Success;
    }

    [[nodiscard]] WorldDataStatus ReadParent(std::string_view entity,
                                             ludus::content::ResourceId& outParent) noexcept override
    {
        return outParent.Set(entity == "turntable" ? "" : "turntable") == true ? WorldDataStatus::Ready
                                                                               : WorldDataStatus::Unresolved;
    }

    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, math::Affine3& outEntityToWorld) noexcept override
    {
        const Rack* rackOrNull = findOrNull(entity);
        const float32 offset = rackOrNull == nullptr ? 0 : rackOrNull->Offset;
        const float32 cosine = math::Cos(Angle);
        const float32 sine = math::Sin(Angle);
        outEntityToWorld = {};
        outEntityToWorld.Columns[0] = math::Vector3{cosine, sine, 0};
        outEntityToWorld.Columns[1] = math::Vector3{-sine, cosine, 0};
        outEntityToWorld.Translation = outEntityToWorld.Columns[0] * offset;
        return WorldDataStatus::Ready;
    }

    [[nodiscard]] WorldDataStatus ReadProperty(const WorldPropertyPath& /*path*/,
                                               staging::HostType /*type*/,
                                               BorrowedView<staging::HostValue> /*outLanes*/) noexcept override
    {
        return WorldDataStatus::Unresolved;
    }

    [[nodiscard]] BorrowedView<const WorldElementOperation> GetOperations() const noexcept override
    {
        return {&SLOT_EDGES, 1};
    }

    [[nodiscard]] WorldDataStatus
    Inspect(usize /*operation*/, std::string_view entity, WorldElementInspection& outInspection) noexcept override
    {
        const Rack* rackOrNull = findOrNull(entity);
        if (rackOrNull == nullptr)
        {
            return WorldDataStatus::Unresolved;
        }
        outInspection =
        {
            .Revision = HashWords(rackOrNull->FirstSlot, rackOrNull->SlotCount),
            .MaxElements = rackOrNull->SlotCount * EDGES_PER_SLOT,
        };
        return WorldDataStatus::Ready;
    }

    [[nodiscard]] WorldDataStatus
    Extract(usize /*operation*/, std::string_view entity, WorldElementWriter& inoutWriter) noexcept override
    {
        const Rack* rackOrNull = findOrNull(entity);
        if (rackOrNull == nullptr)
        {
            return WorldDataStatus::Unresolved;
        }
        for (uint32 i = 0; i < rackOrNull->SlotCount * EDGES_PER_SLOT; ++i)
        {
            const uint32 slot = rackOrNull->FirstSlot + i / EDGES_PER_SLOT;
            const uint32 side = i % EDGES_PER_SLOT;
            StaticArray<staging::HostValue, ELEMENT_LANES> lanes{};
            for (staging::HostValue& lane : lanes)
            {
                lane.Type = staging::HostType::Float32;
            }
            lanes[0].Number = static_cast<float64>(slot * EDGES_PER_SLOT + side);
            lanes[LANES].Number = side == 0 ? -1 : 1;
            lanes[ELEMENT_LANES - 1] = { .Type = staging::HostType::UInt32, .Number = static_cast<float64>(side) };
            if (inoutWriter.TryAdd(HashWords(slot, side), lanes) == false)
            {
                return WorldDataStatus::InvalidValue;
            }
        }
        return WorldDataStatus::Ready;
    }

    StaticArray<Rack, RACK_COUNT> Racks{{{ .Key = "left" }, { .Key = "right" }}};
    float32 Angle = 0;

private:
    [[nodiscard]] const Rack* findOrNull(std::string_view key) const noexcept
    {
        for (const Rack& rack : Racks)
        {
            if (rack.Key == key)
            {
                return &rack;
            }
        }
        return nullptr;
    }
};

[[nodiscard]] bool AreBytesEqual(const WorldDataRecords& left, const WorldDataRecords& right) noexcept
{
    if (left.Bytes.GetSize() != right.Bytes.GetSize() || left.Stride != right.Stride ||
        (left.LayoutKey == right.LayoutKey) == false)
    {
        return false;
    }
    for (usize i = 0; i < left.Bytes.GetSize(); ++i)
    {
        if (left.Bytes[i] != right.Bytes[i])
        {
            return false;
        }
    }
    return true;
}

/// Compare the rows, their owners and the counts as one unit.
[[nodiscard]] bool MatchesFullExtraction(Workshop& inoutWorkshop,
                                         const WorldDataDeclaration& declaration,
                                         const WorldDataRecords& actual) noexcept
{
    WorldDataSession full;
    WorldDataError error;
    if (full.Activate({&declaration, 1}, inoutWorkshop, nullptr, error) != WorldDataStatus::Ready ||
        full.Present(1) != Progress::Ready)
    {
        return false;
    }
    const WorldDataRecords expected = full.GetRecords(0);
    if (AreBytesEqual(actual, expected) == false || actual.GetActiveCount() != expected.GetActiveCount() ||
        actual.ExtractedCount != expected.ExtractedCount ||
        actual.Bytes.GetSize() != actual.GetActiveCount() * actual.Stride)
    {
        return false;
    }
    for (usize row = 0; row < actual.GetActiveCount(); ++row)
    {
        const WorldElementRow& owner = actual.Elements[row];
        usize found = 0;
        if (owner.Member != expected.Elements[row].Member || (owner.Key == expected.Elements[row].Key) == false ||
            actual.FindElement(
                {
                    .Entity = actual.Members[owner.Member].Key.View(),
                    .Key = owner.Key,
                },
                found) == false ||
            found != row)
        {
            return false;
        }
    }
    return true;
}

world::Status Turn(void* contextOrNull, world::TickInput /*input*/) noexcept
{
    constexpr float32 RADIANS_PER_TICK = 0.05F;
    LUDUS_REQUIRE(contextOrNull != nullptr);
    static_cast<Workshop*>(contextOrNull)->Angle += RADIANS_PER_TICK;
    return world::Status::Success;
}

/// Two slots on one rack and one slot on each of two racks give the same rows with different owners.
[[nodiscard]] bool HasSameRowsFromOneOrTwoSources(const WorldDataDeclaration& declaration) noexcept
{
    constexpr float32 SLOT_WIDTH = 2;
    Workshop one;
    one.Racks[0].SlotCount = 2;
    Workshop two;
    two.Racks[0].SlotCount = 1;
    two.Racks[1].SlotCount = 1;
    two.Racks[1].Offset = SLOT_WIDTH;
    WorldDataDeclaration first = declaration;
    first.Elements.ProviderOrNull = &one;
    WorldDataDeclaration second = declaration;
    second.Elements.ProviderOrNull = &two;
    WorldDataSession firstSession;
    WorldDataSession secondSession;
    WorldDataError error;
    if (firstSession.Activate({&first, 1}, one, nullptr, error) != WorldDataStatus::Ready ||
        secondSession.Activate({&second, 1}, two, nullptr, error) != WorldDataStatus::Ready ||
        firstSession.Present(1) != Progress::Ready || secondSession.Present(1) != Progress::Ready)
    {
        return false;
    }
    const WorldDataRecords left = firstSession.GetRecords(0);
    const WorldDataRecords right = secondSession.GetRecords(0);
    return left.GetActiveCount() == 2 * EDGES_PER_SLOT && AreBytesEqual(left, right) == true &&
           left.Elements[2].Member == 0 && right.Elements[2].Member == 1;
}
} // namespace

bool ExerciseInstalledWorldElements() noexcept
{
    Workshop workshop;
    WorldDataDeclaration declaration;
    declaration.Layout = {"Main/edges", KEY, STRIDE, ROW_CAPACITY, FIELDS};
    declaration.Columns = COLUMNS;
    declaration.Mappings = MAPPINGS;
    declaration.Query.Capacity = RACK_COUNT;
    declaration.Elements =
    {
        .ProviderOrNull = &workshop,
        .Operation = SLOT_EDGES.Id,
        .InputDomain = SLOT_EDGES.InputDomain,
        .ElementType = SLOT_EDGES.ElementType,
        .MaxElements = ELEMENT_BOUND,
    };
    WorldDataSession session;
    WorldDataError error;
    if (declaration.Query.Component.Set(RACK_COMPONENT) == false ||
        session.Activate({&declaration, 1}, workshop, nullptr, error) != WorldDataStatus::Ready)
    {
        return false;
    }

    // Zero, two, four and six rows, a replacement of the same count, an overflow, then its repair.
    struct Step final
    {
        uint32 FirstSlot = 0;
        uint32 SlotCount = 0;
        bool IsAccepted = true;
    };
    constexpr usize STEP_COUNT = 7;
    constexpr uint32 OVERFLOWING_SLOTS = 4;
    constexpr StaticArray<Step, STEP_COUNT> STEPS{{
        {0, 0, true},
        {0, 1, true},
        {0, 2, true},
        {0, 3, true},
        {1, 3, true},
        {0, OVERFLOWING_SLOTS, false},
        {2, 1, true},
    }};
    constexpr uint64 FRAMES_PER_STEP = 4;
    constexpr uint64 FRAME_MILLISECONDS = 17;
    world::TickDriver driver;
    uint64 frame = 0;
    for (const Step& step : STEPS)
    {
        workshop.Racks[1].FirstSlot = step.FirstSlot;
        workshop.Racks[1].SlotCount = step.SlotCount;
        const WorldChange edited{ .Entity = "right", .Kind = WorldChangeKind::Component, .Component = RACK_COMPONENT };
        const uint64 version = session.GetRecords(0).Version;
        const uint64 expansions = session.GetCounters().Expansions;
        if (session.Commit({&edited, 1}) != Progress::Ready)
        {
            return false;
        }
        for (uint64 i = 0; i < FRAMES_PER_STEP; ++i)
        {
            const float32 previousAngle = workshop.Angle;
            const time::Timestamp now{++frame * FRAME_MILLISECONDS * time::NANOSECONDS_PER_MILLISECOND};
            const WorldChange turned{ .Entity = "turntable" };
            if (driver.Advance({ .Run = Turn, .ContextOrNull = &workshop }, now, {}) != world::Status::Success ||
                (workshop.Angle != previousAngle && session.Commit({&turned, 1}) != Progress::Ready))
            {
                return false;
            }
            const Progress progress = session.Present(frame);
            if (step.IsAccepted == false)
            {
                if (progress != Progress::Blocked || session.GetError(0).Status != WorldDataStatus::Limit ||
                    session.GetRecords(0).Version != version)
                {
                    return false;
                }
                continue;
            }
            const WorldDataRecords published = session.GetRecords(0);
            if (progress != Progress::Ready ||
                session.Prepare({ .View = 1, .Render = frame, .Revision = session.GetRevision() }) != Progress::Ready ||
                published.GetActiveCount() != step.SlotCount * EDGES_PER_SLOT ||
                MatchesFullExtraction(workshop, declaration, published) == false)
            {
                return false;
            }
        }
        // The turntable moves every step, but only the edit extracts elements again.
        constexpr uint64 MAX_EXPANSIONS = 2;
        if (session.GetCounters().Expansions - expansions > MAX_EXPANSIONS)
        {
            return false;
        }
    }
    return session.GetCounters().Selections == 1 && HasSameRowsFromOneOrTwoSources(declaration);
}
