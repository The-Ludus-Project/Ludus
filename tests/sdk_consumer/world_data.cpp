// Installed World Data through a host loop: fixed ticks, presented poses, extraction, then two views. Every
// frame compares the published version with a full extraction by a new session.
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/time/time.hpp>

#include <ludus/gameplay/world/tick_driver.h>
#include <ludus/runtime/world_data/authored_world_source.hpp>
#include <ludus/runtime/world_data/session.hpp>

#include <string_view>

namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::world_data;
namespace records = ludus::content::identity_records;
namespace staging = ludus::runtime::render_script_staging;
namespace world = ludus::gameplay::world;
using ludus::runtime::variables::Progress;

constexpr std::string_view SCHEMA = R"({"id":"stage","components":[
  {"id":"knife","properties":[{"id":"reach","type":"number","default":1}]},{"id":"edge","properties":[]}
]})";
constexpr std::string_view ORIGINAL = R"({"version":1,"schema":"stage","entities":[
  {"id":"arm","components":{}},{"id":"camera","components":{}},
  {"id":"a","components":{"knife":{"reach":2},"edge":{}},"scene":{"parent":"arm"}},
  {"id":"b","components":{"knife":{},"edge":{}}}
]})";
constexpr std::string_view DELETED = R"({"version":1,"schema":"stage","entities":[
  {"id":"arm","components":{}},{"id":"camera","components":{}},
  {"id":"b","components":{"knife":{},"edge":{}}}
]})";

constexpr usize LANES = 3;
constexpr usize STRIDE = 32;
constexpr usize DIRECTION_OFFSET = 16;
constexpr usize REACH_OFFSET = 12;
constexpr usize CAPACITY = 4;
constexpr usize FIELD_COUNT = 3;
/// Stands in for the digest that the graph compiler generates.
constexpr staging::WorldRecordKey KEY{ludus::content::render_graph_format::ShaderTarget::Metal, {{1}}};
constexpr StaticArray<staging::WorldRecordField, FIELD_COUNT> FIELDS{{
    {"OriginWorld", staging::ValueType::Float32, LANES, 0},
    {"Reach", staging::ValueType::Float32, 1, REACH_OFFSET},
    {"DirectionWorld", staging::ValueType::Float32, LANES, DIRECTION_OFFSET},
}};
constexpr StaticArray<WorldDataColumn, FIELD_COUNT> COLUMNS{{
    {
        .Input = {"Knife.OriginWorld", staging::HostType::Float32, LANES, "m", "World"},
        .Kind = WorldDataColumnKind::PositionWorld,
    },
    {
        .Input = {"Knife.DirectionWorld", staging::HostType::Float32, LANES, {}, "World"},
        .Kind = WorldDataColumnKind::AxisXWorld,
    },
    { .Input = {"Knife.Reach", staging::HostType::Float32, 1}, .Component = "knife", .Property = "reach" },
}};
constexpr StaticArray<staging::WorldRecordMapping, 2> MAPPINGS{{
    { .Destination = "OriginWorld", .Unit = "m", .Space = "World" },
    { .Destination = "DirectionWorld", .Space = "World" },
}};

/// The arm spins in the simulation. Everything else rests at the origin.
class Stage final : public AuthoredWorldSource
{
public:
    [[nodiscard]] WorldDataStatus ReadPose(std::string_view entity, math::Affine3& outEntityToWorld) noexcept override
    {
        const bool isMoving = entity == "arm" || entity == "a";
        const float32 angle = isMoving == true ? Angle : 0.0F;
        outEntityToWorld = {
            {{math::Cos(angle), math::Sin(angle), 0}, {-math::Sin(angle), math::Cos(angle), 0}, {0, 0, 1}},
            {0, 0, 0}};
        return WorldDataStatus::Ready;
    }

    float32 Angle = 0;
};

[[nodiscard]] bool MatchesFullExtraction(Stage& inoutStage,
                                         const WorldDataDeclaration& declaration,
                                         const WorldDataRecords& records) noexcept
{
    WorldDataSession full;
    WorldDataError error;
    if (full.Activate({&declaration, 1}, inoutStage, nullptr, error) != WorldDataStatus::Ready ||
        full.Present(1) != Progress::Ready)
    {
        return false;
    }
    const WorldDataRecords expected = full.GetRecords(0);
    if (records.Bytes.GetSize() != expected.Bytes.GetSize() || records.Members.GetSize() != expected.Members.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < expected.Bytes.GetSize(); ++i)
    {
        if (records.Bytes[i] != expected.Bytes[i])
        {
            return false;
        }
    }
    return true;
}

world::Status Spin(void* contextOrNull, world::TickInput /*input*/) noexcept
{
    constexpr float32 RADIANS_PER_TICK = 0.05F;
    LUDUS_REQUIRE(contextOrNull != nullptr);
    static_cast<Stage*>(contextOrNull)->Angle += RADIANS_PER_TICK;
    return world::Status::Success;
}
} // namespace

bool ExerciseInstalledWorldData() noexcept
{
    parsing::JsonDocument schema;
    parsing::JsonDocument original;
    parsing::JsonDocument deleted;
    parsing::ParseError parseError;
    records::IdentityRecordError identityError;
    Stage stage;
    WorldDataDeclaration declaration;
    declaration.Layout = {"Main/edges", KEY, STRIDE, CAPACITY, FIELDS};
    declaration.Columns = COLUMNS;
    declaration.Mappings = MAPPINGS;
    declaration.Query.Capacity = CAPACITY;
    WorldDataSession session;
    WorldDataError error;
    if (schema.Read(SCHEMA, parseError) != parsing::ParseStatus::Ok ||
        original.Read(ORIGINAL, parseError) != parsing::ParseStatus::Ok ||
        deleted.Read(DELETED, parseError) != parsing::ParseStatus::Ok ||
        declaration.Query.Component.Set("knife") == false || declaration.Query.Tag.Set("edge") == false ||
        stage.Bind(original.Root(), schema.Root(), identityError) != records::IdentityRecordStatus::Success ||
        session.Activate({&declaration, 1}, stage, nullptr, error) != WorldDataStatus::Ready)
    {
        return false;
    }

    constexpr uint64 FRAME_COUNT = 24;
    constexpr uint64 PAUSE_FRAME = 8;
    constexpr uint64 DELETE_FRAME = 16;
    constexpr uint64 UNDO_FRAME = 20;
    constexpr uint64 FRAME_MILLISECONDS = 17;
    constexpr uint64 MAIN_VIEW = 1;
    constexpr uint64 SECOND_VIEW = 2;
    world::TickDriver driver;
    WorldDataCapture capture;
    for (uint64 frame = 1; frame <= FRAME_COUNT; ++frame)
    {
        if (frame == PAUSE_FRAME)
        {
            driver.SetMode(world::TickMode::Paused);
        }
        const float32 previousAngle = stage.Angle;
        const time::Timestamp now{frame * FRAME_MILLISECONDS * time::NANOSECONDS_PER_MILLISECOND};
        if (driver.Advance({ .Run = Spin, .ContextOrNull = &stage }, now, {}) != world::Status::Success)
        {
            return false;
        }
        WorldChange change{ .Entity = "camera" };
        if (stage.Angle != previousAngle)
        {
            change.Entity = "arm";
        }
        if (frame == DELETE_FRAME || frame == UNDO_FRAME)
        {
            const parsing::JsonDocument& document = frame == DELETE_FRAME ? deleted : original;
            if (stage.Bind(document.Root(), schema.Root(), identityError) != records::IdentityRecordStatus::Success)
            {
                return false;
            }
            change = { .Entity = "a", .Kind = WorldChangeKind::Structure };
        }
        const WorldDataCounters before = session.GetCounters();
        const uint64 version = session.GetRecords(0).Version;
        if (session.Commit({&change, 1}) != Progress::Ready || session.Present(frame) != Progress::Ready ||
            session.Prepare({ .View = MAIN_VIEW, .Render = frame, .Revision = session.GetRevision() }) !=
                Progress::Ready ||
            session.Prepare({ .View = SECOND_VIEW, .Render = frame, .Revision = session.GetRevision() }) !=
                Progress::Ready ||
            MatchesFullExtraction(stage, declaration, session.GetRecords(0)) == false)
        {
            return false;
        }
        // The camera is never read, so a frame that moved nothing else reuses the version.
        if (change.Entity == "camera" && version != 0 &&
            (session.GetCounters().RowVisits != before.RowVisits || session.GetRecords(0).Version != version))
        {
            return false;
        }
        if (frame == 1 && capture.TryCopy(session.GetRecords(0)) == false)
        {
            return false;
        }
        if (frame == DELETE_FRAME &&
            (session.GetRecords(0).Members.GetSize() != 1 || session.GetRecords(0).Removed.GetSize() != 1))
        {
            return false;
        }
    }
    const WorldDataCounters counters = session.GetCounters();
    // First use, the deletion and its undo select. Motion only updates rows.
    constexpr uint64 SELECTION_COUNT = 3;
    constexpr uint64 STRUCTURE_VERSIONS = 3;
    return counters.Selections == SELECTION_COUNT && counters.Failures == 0 &&
           session.GetRecords(0).Version > STRUCTURE_VERSIONS && capture.GetRecords().Version == 1 &&
           capture.GetRecords().Members.GetSize() == 2;
}
