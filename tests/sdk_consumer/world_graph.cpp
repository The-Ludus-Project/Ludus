#include <ludus/content/world_restore/world_graph.h>

#include <ludus/foundation/containers/span_compatibility.hpp>
#include <ludus/foundation/containers/static_array.hpp>

namespace
{
using namespace ludus::content;
using namespace ludus::content::world_restore;
using namespace ludus::foundation;
using namespace ludus::foundation::identity;
using ludus::gameplay::world::EntityId;

constexpr WorldGraphTypeId GROUP{1};
constexpr WorldGraphTypeId SIGNAL{2};
constexpr WorldGraphTypeId DISPLAY{3};
constexpr WorldGraphType TYPES[] = {{GROUP, {}, true, false},
                                    {SIGNAL, {}, false, false},
                                    {DISPLAY, SIGNAL, false, false}};
constexpr WorldGraphRecordId LEFT{11};
constexpr WorldGraphRecordId RIGHT{12};
constexpr WorldGraphRecordId SUBTREE{21};
constexpr WorldGraphRecordId FIRST_SIGNAL{31};
constexpr WorldGraphRecordId SECOND_SIGNAL{32};
constexpr WorldGraphRecordId PANEL{41};
constexpr uint32 FIRST_OUTPUT = 10;
constexpr uint32 SECOND_OUTPUT = 99;
constexpr usize RECORD_COUNT = 6;

constexpr Uuid MakeUuid(uint8 identity) noexcept
{
    Uuid uuid;
    uuid.Bytes[0] = identity;
    uuid.Bytes[UUID_VERSION_BYTE_INDEX] = 0x40;
    uuid.Bytes[UUID_VARIANT_BYTE_INDEX] = UUID_STANDARD_VARIANT_BITS;
    return uuid;
}

constexpr SourceObjectId LEFT_OBJECT{MakeUuid(1)};
constexpr SourceObjectId RIGHT_OBJECT{MakeUuid(2)};
constexpr SourceObjectId SUBTREE_OBJECT{MakeUuid(3)};
constexpr SourceObjectId FIRST_OBJECT{MakeUuid(4)};
constexpr SourceObjectId SECOND_OBJECT{MakeUuid(5)};
constexpr SourceObjectId PANEL_OBJECT{MakeUuid(6)};
constexpr InstanceId INSTANCE{MakeUuid(7)};
constexpr WorldGraphSchema SCHEMA{MakeUuid(8), 1, TYPES};

struct ExpectedLink final
{
    SourceObjectId Owner;
    WorldGraphRecordId OwnerRecord;
    SourceObjectId Parent;
    SourceObjectId Input;
};

using ExpectedLinks = StaticArray<ExpectedLink, RECORD_COUNT>;

// Thanks to Sebastian Erdweg, Tamás Szabó and André Pacak, "Concise, Type-Safe,
// and Efficient Structural Diffing", PLDI 2021, §§1–2, doi:10.1145/3453483.3454052.
// The fixture moves a subtree independently of its identity and checks the
// affected typed links using a whole save, without using a tree-patch algorithm.
// Thanks to Eduardo Rinaldi, Davide Sforza and Fabio Pellacini, "NodeGit: Diffing
// and Merging Node Graphs", SIGGRAPH Asia 2023, https://github.com/edu-rinaldi/NodeGit.
// The fixture's expected edges are keyed by authored ID and the declared port.
constexpr ExpectedLinks ORIGINAL = {{
    {LEFT_OBJECT, LEFT, {}, {}},
    {RIGHT_OBJECT, RIGHT, {}, {}},
    {SUBTREE_OBJECT, SUBTREE, LEFT_OBJECT, {}},
    {FIRST_OBJECT, FIRST_SIGNAL, SUBTREE_OBJECT, {}},
    {SECOND_OBJECT, SECOND_SIGNAL, RIGHT_OBJECT, {}},
    {PANEL_OBJECT, PANEL, {}, FIRST_OBJECT},
}};

constexpr ExpectedLinks MOVED = {{
    {LEFT_OBJECT, LEFT, {}, {}},
    {RIGHT_OBJECT, RIGHT, {}, {}},
    {SUBTREE_OBJECT, SUBTREE, RIGHT_OBJECT, {}},
    {FIRST_OBJECT, FIRST_SIGNAL, SUBTREE_OBJECT, {}},
    {SECOND_OBJECT, SECOND_SIGNAL, RIGHT_OBJECT, {}},
    {PANEL_OBJECT, PANEL, {}, FIRST_OBJECT},
}};

constexpr ExpectedLinks REDIRECTED = {{
    {LEFT_OBJECT, LEFT, {}, {}},
    {RIGHT_OBJECT, RIGHT, {}, {}},
    {SUBTREE_OBJECT, SUBTREE, RIGHT_OBJECT, {}},
    {FIRST_OBJECT, FIRST_SIGNAL, SUBTREE_OBJECT, {}},
    {SECOND_OBJECT, SECOND_SIGNAL, RIGHT_OBJECT, {}},
    {PANEL_OBJECT, PANEL, {}, SECOND_OBJECT},
}};

[[nodiscard]] const WorldGraphNode* ResolveNodeOrNull(WorldGraph& inoutGraph, SourceObjectId object) noexcept
{
    EntityId entity;
    return inoutGraph.TryResolve(object, entity) == true ? inoutGraph.FindNodeOrNull(entity) : nullptr;
}

[[nodiscard]] bool MatchesObject(const WorldGraph& graph, EntityId entity, SourceObjectId expected) noexcept
{
    if (expected.IsNil() == true)
    {
        return entity == EntityId{};
    }
    const WorldGraphNode* nodeOrNull = graph.FindNodeOrNull(entity);
    return nodeOrNull != nullptr && nodeOrNull->Record.Object == expected;
}

[[nodiscard]] bool MatchesGraph(WorldGraph& inoutGraph, const ExpectedLinks& expected) noexcept
{
    if (inoutGraph.GetInstance() != INSTANCE || inoutGraph.GetNodes().GetSize() != expected.GetSize())
    {
        return false;
    }
    for (const ExpectedLink& link : expected)
    {
        const WorldGraphNode* ownerOrNull = ResolveNodeOrNull(inoutGraph, link.Owner);
        if (ownerOrNull == nullptr || ownerOrNull->Record.Id != link.OwnerRecord ||
            MatchesObject(inoutGraph, ownerOrNull->Parent, link.Parent) == false ||
            MatchesObject(inoutGraph, ownerOrNull->Input, link.Input) == false)
        {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool DisplaysOutput(WorldGraph& inoutGraph, uint32 value) noexcept
{
    const WorldGraphNode* panelOrNull = ResolveNodeOrNull(inoutGraph, PANEL_OBJECT);
    if (panelOrNull == nullptr)
    {
        return false;
    }
    const WorldGraphNode* signalOrNull = inoutGraph.FindNodeOrNull(panelOrNull->Input);
    return signalOrNull != nullptr && signalOrNull->Record.Value == value &&
           signalOrNull->Record.Name.GetView() == "Output";
}

[[nodiscard]] bool
SaveRecords(WorldGraph& inoutGraph, BorrowedView<const WorldGraphRecord> records, Bytes& outBytes) noexcept
{
    WorldGraphError error;
    return TryBuildWorldGraph(SCHEMA, INSTANCE, records, {}, inoutGraph, error) == WorldGraphStatus::Success &&
           TrySaveWorldGraph(inoutGraph, outBytes) == WorldGraphStatus::Success;
}

[[nodiscard]] bool ReplaceInputInSave(Bytes& inoutBytes, uint8 target) noexcept
{
    // LWGR v1 header + first record's input. The panel is deliberately first.
    constexpr usize FIRST_INPUT_OFFSET = 48 + 28;
    if (inoutBytes.Data().size() <= FIRST_INPUT_OFFSET)
    {
        return false;
    }
    inoutBytes.Data()[FIRST_INPUT_OFFSET] = target;
    return true;
}

[[nodiscard]] bool ReportsPanelInput(const WorldGraphError& error) noexcept
{
    return error.Object == PANEL_OBJECT && error.Record == PANEL && error.Field == WorldGraphField::Input;
}
} // namespace

int ExerciseInstalledWorldGraph() noexcept
{
    WorldGraphRecord original[RECORD_COUNT] = {
        { .Id = PANEL, .Object = PANEL_OBJECT, .Type = DISPLAY, .Input = FIRST_SIGNAL },
        { .Id = SUBTREE, .Object = SUBTREE_OBJECT, .Type = GROUP, .Parent = LEFT },
        { .Id = FIRST_SIGNAL, .Object = FIRST_OBJECT, .Type = SIGNAL, .Parent = SUBTREE, .Value = FIRST_OUTPUT },
        { .Id = SECOND_SIGNAL, .Object = SECOND_OBJECT, .Type = SIGNAL, .Parent = RIGHT, .Value = SECOND_OUTPUT },
        { .Id = LEFT, .Object = LEFT_OBJECT, .Type = GROUP },
        { .Id = RIGHT, .Object = RIGHT_OBJECT, .Type = GROUP },
    };
    if (original[2].Name.TryAssign("Output") != StringStatus::Ok ||
        original[3].Name.TryAssign("Output") != StringStatus::Ok)
    {
        return 1;
    }

    WorldGraph authoring;
    Bytes originalBytes;
    WorldGraph active;
    WorldGraphError error;
    if (SaveRecords(authoring, original, originalBytes) == false ||
        TryLoadWorldGraph(MakeBorrowedView(originalBytes.Data()), SCHEMA, {}, active, error) !=
            WorldGraphStatus::Success ||
        MatchesGraph(active, ORIGINAL) == false || DisplaysOutput(active, FIRST_OUTPUT) == false)
    {
        return 2;
    }

    const WorldGraphNode* initialSignalOrNull = ResolveNodeOrNull(active, FIRST_OBJECT);
    if (initialSignalOrNull == nullptr)
    {
        return 3;
    }
    const EntityId initialSignal = initialSignalOrNull->Entity;

    original[1].Parent = RIGHT;
    Bytes movedBytes;
    if (SaveRecords(authoring, original, movedBytes) == false ||
        TryLoadWorldGraph(MakeBorrowedView(movedBytes.Data()), SCHEMA, {}, active, error) !=
            WorldGraphStatus::Success ||
        MatchesGraph(active, MOVED) == false || active.FindNodeOrNull(initialSignal) != nullptr)
    {
        return 4;
    }

    WorldGraph clean;
    if (TryLoadWorldGraph(MakeBorrowedView(movedBytes.Data()), SCHEMA, {}, clean, error) != WorldGraphStatus::Success ||
        MatchesGraph(clean, MOVED) == false)
    {
        return 5;
    }
    const WorldGraphNode* movedSignalOrNull = ResolveNodeOrNull(active, FIRST_OBJECT);
    if (movedSignalOrNull == nullptr)
    {
        return 6;
    }
    const EntityId movedSignal = movedSignalOrNull->Entity;
    const WorldGraphRecord reordered[RECORD_COUNT] =
        {original[0], original[5], original[4], original[3], original[2], original[1]};
    Bytes reorderedBytes;
    if (SaveRecords(authoring, reordered, reorderedBytes) == false ||
        TryLoadWorldGraph(MakeBorrowedView(reorderedBytes.Data()), SCHEMA, {}, clean, error) !=
            WorldGraphStatus::Success ||
        MatchesGraph(clean, MOVED) == false)
    {
        return 7;
    }
    const WorldGraphNode* reorderedSignalOrNull = ResolveNodeOrNull(clean, FIRST_OBJECT);
    if (reorderedSignalOrNull == nullptr || reorderedSignalOrNull->Entity.Slot == movedSignal.Slot)
    {
        return 8;
    }

    const BorrowedView<const uint8> source = MakeBorrowedView(movedBytes.Data());
    constexpr uint8 DANGLING = 250;
    if (ReplaceInputInSave(movedBytes, static_cast<uint8>(LEFT.Value)) == false ||
        TryLoadWorldGraph(source, SCHEMA, {}, active, error) != WorldGraphStatus::TypeMismatch ||
        ReportsPanelInput(error) == false || active.FindNodeOrNull(movedSignal) != movedSignalOrNull ||
        DisplaysOutput(active, FIRST_OUTPUT) == false || ReplaceInputInSave(movedBytes, DANGLING) == false ||
        TryLoadWorldGraph(source, SCHEMA, {}, active, error) != WorldGraphStatus::MissingReference ||
        ReportsPanelInput(error) == false || MatchesGraph(active, MOVED) == false ||
        active.FindNodeOrNull(movedSignal) != movedSignalOrNull || DisplaysOutput(active, FIRST_OUTPUT) == false)
    {
        return 9;
    }

    if (ReplaceInputInSave(movedBytes, static_cast<uint8>(FIRST_SIGNAL.Value)) == false ||
        TryLoadWorldGraph(source, SCHEMA, {}, active, error) != WorldGraphStatus::Success ||
        error.Field != WorldGraphField::None || active.FindNodeOrNull(movedSignal) != nullptr ||
        MatchesGraph(active, MOVED) == false || DisplaysOutput(active, FIRST_OUTPUT) == false)
    {
        return 10;
    }

    // Compare all records against the redirected edge list so the single port
    // edit accounts for the removed edge and the added edge.
    if (ReplaceInputInSave(movedBytes, static_cast<uint8>(SECOND_SIGNAL.Value)) == false ||
        TryLoadWorldGraph(source, SCHEMA, {}, active, error) != WorldGraphStatus::Success ||
        MatchesGraph(active, REDIRECTED) == false || DisplaysOutput(active, SECOND_OUTPUT) == false)
    {
        return 11;
    }
    return 0;
}
