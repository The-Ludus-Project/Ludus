#include "internal/graph_schedule.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/hash/sha256.hpp>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
// The RG0 expansion limit includes metadata nodes as well as resources.
constexpr usize MAX_GRAPH_RESOURCES = 1024;
constexpr usize MAX_GRAPH_ACCESSES = MAX_GRAPH_OPERATIONS * 32;
constexpr usize MAX_PATH_BYTES = 1024;
constexpr uint64 HALF_COLOR_BYTES = 8;
constexpr uint64 FULL_COLOR_BYTES = 16;
constexpr uint64 WORD_BYTES = 4;

bool IsNameValid(GraphName name) noexcept
{
    if (name.IsValid() == false || name.IsEmpty() == true || name.GetSize() > MAX_PATH_BYTES)
    {
        return false;
    }
    for (const char value : name)
    {
        if (value == '\0')
        {
            return false;
        }
    }
    return true;
}

bool AreNamesEqual(GraphName first, GraphName second) noexcept
{
    if (first.GetSize() != second.GetSize())
    {
        return false;
    }
    for (usize index = 0; index < first.GetSize(); ++index)
    {
        if (first[index] != second[index])
        {
            return false;
        }
    }
    return true;
}

bool HasValidLayout(const GraphStorageDescription& storage) noexcept
{
    if (storage.Width == 0 || storage.Height == 0 || storage.ElementBytes == 0 ||
        (storage.IsHistory == true && storage.IsImported == true))
    {
        return false;
    }
    switch (storage.Format)
    {
        case GraphStorage::Rgba8:
        case GraphStorage::Depth32Float:
            return storage.ElementBytes == WORD_BYTES;
        case GraphStorage::Rgba16Float:
            return storage.ElementBytes == HALF_COLOR_BYTES;
        case GraphStorage::Rgba32Float:
            return storage.ElementBytes == FULL_COLOR_BYTES;
        case GraphStorage::Records:
        case GraphStorage::Opaque:
            return true;
        default:
            return false;
    }
}

bool IsBounded(const GraphTopology& graph,
               const GraphEligibility& inventory,
               const GraphScheduleRequest& request) noexcept
{
    const usize count = graph.Passes.GetSize();
    const usize owners = inventory.ExecutorCount;
    return graph.Identity != Sha256Digest{} && graph.Identity == inventory.Identity &&
           IsNameValid(graph.Configuration) == true && graph.Passes.IsValid() == true && count > 0 &&
           count <= MAX_GRAPH_OPERATIONS && count == inventory.PassCount && graph.Resources.IsValid() == true &&
           graph.Resources.GetSize() <= MAX_GRAPH_RESOURCES && graph.Order.IsValid() == true &&
           graph.Order.GetSize() <= MAX_GRAPH_OPERATIONS * MAX_GRAPH_OPERATIONS && graph.Uses.IsValid() == true &&
           graph.Uses.GetSize() <= MAX_GRAPH_ACCESSES && request.Frame.Frame != 0 && request.Frame.Scene != 0 &&
           request.Frame.Settings != 0 && request.Owners.IsValid() == true && request.Owners.GetSize() == owners &&
           owners > 0 && owners <= MAX_GRAPH_EXECUTORS && request.Heaps.IsValid() == true &&
           request.Heaps.GetSize() <= MAX_GRAPH_EXECUTORS && request.Pins.IsValid() == true &&
           request.Pins.GetSize() <= count * 2 && request.Inputs.IsValid() == true &&
           request.Inputs.GetSize() <= graph.Resources.GetSize() && request.Scratch.IsValid() == true &&
           (request.Scratch.IsEmpty() == true || request.Scratch.GetSize() == count) &&
           request.Aliases.IsValid() == true &&
           (request.Aliases.IsEmpty() == true || request.Aliases.GetSize() == graph.Resources.GetSize());
}

// Original pass ordinals describe version order. Only semantic and storage dependencies become waits.
struct ResourceState final
{
    uint32 Current = GRAPH_ABSENT;
    uint32 Input = GRAPH_ABSENT;
    uint32 Owner = GRAPH_ABSENT;
    GraphPassSet Readers;
    StaticArray<uint32, MAX_GRAPH_EXECUTORS> Replicas{};
};

bool RequiresOneOwner(const GraphStorageDescription& resource) noexcept
{
    return resource.IsLocal == true || resource.IsHistory == true || resource.Format == GraphStorage::Opaque;
}

struct Planner final
{
    const GraphTopology& Graph;
    const GraphScheduleRequest& Request;
    GraphSchedule& Plan;
    GraphPlanFailure& Failure;
    Array<ResourceState> Resources;

    bool Reject(GraphPlanError error) noexcept
    {
        Failure.Error = error;
        return false;
    }

    bool ApplyPins() noexcept
    {
        if (Request.DefaultOwner != GRAPH_ABSENT && Request.DefaultOwner >= Plan.Inventory.ExecutorCount)
        {
            return Reject(GraphPlanError::UnknownPin);
        }
        for (uint32 index = 0; index < Graph.Passes.GetSize(); ++index)
        {
            Failure = { .Pass = index };
            const GraphPassIdentity& pass = Graph.Passes[index];
            if (IsNameValid(pass.Name) == false || (pass.Group.IsEmpty() == false && IsNameValid(pass.Group) == false))
            {
                return Reject(GraphPlanError::InvalidPlan);
            }
            for (uint32 prior = 0; prior < index; ++prior)
            {
                if (AreNamesEqual(Graph.Passes[prior].Name, pass.Name) == true)
                {
                    return Reject(GraphPlanError::InvalidPlan);
                }
            }
        }
        for (uint32 index = 0; index < Request.Pins.GetSize(); ++index)
        {
            const GraphPin& pin = Request.Pins[index];
            Failure = { .Owner = pin.Owner, .Pin = index };
            if (pin.Owner >= Plan.Inventory.ExecutorCount || IsNameValid(pin.Name) == false)
            {
                return Reject(GraphPlanError::UnknownPin);
            }
            for (uint32 prior = 0; prior < index; ++prior)
            {
                if (pin.IsGroup == Request.Pins[prior].IsGroup &&
                    AreNamesEqual(pin.Name, Request.Pins[prior].Name) == true)
                {
                    return Reject(GraphPlanError::ConflictingPin);
                }
            }
            bool hasMatch = false;
            for (uint32 pass = 0; pass < Graph.Passes.GetSize(); ++pass)
            {
                const GraphPassIdentity& identity = Graph.Passes[pass];
                if (AreNamesEqual(pin.Name, pin.IsGroup == true ? identity.Group : identity.Name) == false)
                {
                    continue;
                }
                hasMatch = true;
                for (uint32 member = 0; member < Graph.Passes.GetSize(); ++member)
                {
                    if (member != pass && (identity.Group.IsEmpty() == true ||
                                           AreNamesEqual(identity.Group, Graph.Passes[member].Group) == false))
                    {
                        continue;
                    }
                    Failure.Pass = member;
                    uint32& owner = Plan.Passes[member].Owner;
                    if (owner != GRAPH_ABSENT && owner != pin.Owner)
                    {
                        return Reject(GraphPlanError::ConflictingPin);
                    }
                    owner = pin.Owner;
                }
                // A group match above assigned every member.
                break;
            }
            if (hasMatch == false)
            {
                return Reject(GraphPlanError::UnknownPin);
            }
        }
        return true;
    }

    bool Assign() noexcept
    {
        if (ApplyPins() == false)
        {
            return false;
        }
        for (uint32 index = 0; index < Plan.Passes.GetSize(); ++index)
        {
            GraphScheduledPass& pass = Plan.Passes[index];
            pass.IsOutput = Graph.Passes[index].IsOutput;
            if (pass.Owner == GRAPH_ABSENT)
            {
                pass.Owner = Request.DefaultOwner;
            }
            Failure = { .Pass = index, .Owner = pass.Owner };
            if (pass.Owner == GRAPH_ABSENT)
            {
                return Reject(GraphPlanError::UnknownPin);
            }
            Failure.Exclusion = Plan.Inventory.Decisions[index][pass.Owner];
            if (Failure.Exclusion != GraphExclusion::None)
            {
                return Reject(GraphPlanError::Excluded);
            }
            if (Request.Scratch.IsEmpty() == false)
            {
                pass.Scratch = Request.Scratch[index];
            }
        }
        for (const GraphOrdering edge : Graph.Order)
        {
            Failure = { .Pass = edge.After };
            if (edge.Before >= Plan.Passes.GetSize() || edge.After >= Plan.Passes.GetSize())
            {
                return Reject(GraphPlanError::InvalidPlan);
            }
            Plan.Passes[edge.After].Waits.Set(edge.Before);
        }
        return true;
    }

    bool MakeCopy(GraphResidentCopy copy, uint32& outIndex) noexcept
    {
        const GraphStorageDescription& storage = Graph.Resources[copy.Resource];
        const GraphOwnerLimits& owner = Request.Owners[copy.Owner];
        copy.Generation = owner.Generation;
        copy.Format = storage.Format;
        copy.IsHistory = storage.IsHistory;
        copy.Width = storage.Width;
        copy.Height = storage.Height;
        copy.ElementBytes = storage.ElementBytes;
        uint64 row = 0;
        uint64 padded = 0;
        if (TryMultiply(storage.Width, storage.ElementBytes, row) == false ||
            TryMultiply(row, storage.Height, copy.LogicalBytes) == false ||
            TryAdd(row, owner.RowAlignment - 1, padded) == false)
        {
            return Reject(GraphPlanError::Overflow);
        }
        if (copy.RowPitch == 0)
        {
            copy.RowPitch = padded & ~(owner.RowAlignment - 1);
        }
        if (copy.RowPitch < row || copy.RowPitch % owner.RowAlignment != 0)
        {
            return Reject(GraphPlanError::Layout);
        }
        if (TryMultiply(copy.RowPitch, storage.Height, copy.Bytes) == false)
        {
            return Reject(GraphPlanError::Overflow);
        }
        if (copy.Source != GRAPH_ABSENT)
        {
            const GraphResidentCopy& source = Plan.Copies[copy.Source];
            const bool isUpload = Plan.Inventory.Executors[source.Owner].IsCpu;
            const bool isReadback = Plan.Inventory.Executors[copy.Owner].IsCpu;
            const uint32 bit = GetGraphFormatBit(storage.Format);
            if (bit == 0 || (isUpload == true && isReadback == true) ||
                (isUpload == false && (Request.Owners[source.Owner].Readbacks & bit) == 0) ||
                (isReadback == false && (owner.Uploads & bit) == 0))
            {
                return Reject(GraphPlanError::Route);
            }
            copy.Route = isUpload == true ? GraphRoute::Upload
                                          : (isReadback == true ? GraphRoute::Readback : GraphRoute::Staged);
            copy.StagingBytes = isUpload == true ? copy.Bytes : source.Bytes;
            if (copy.Route == GraphRoute::Staged && TryAdd(source.Bytes, copy.Bytes, copy.StagingBytes) == false)
            {
                return Reject(GraphPlanError::Overflow);
            }
        }
        outIndex = static_cast<uint32>(Plan.Copies.GetSize());
        if (Plan.Copies.TryAdd(copy) == false)
        {
            return Reject(GraphPlanError::Capacity);
        }
        return true;
    }

    bool PrepareInputs() noexcept
    {
        for (uint32 index = 0; index < Request.Owners.GetSize(); ++index)
        {
            const GraphOwnerLimits& owner = Request.Owners[index];
            Failure = { .Owner = index };
            if (owner.Generation == 0 || owner.RowAlignment == 0 ||
                (owner.RowAlignment & (owner.RowAlignment - 1)) != 0 ||
                (owner.Heap != GRAPH_ABSENT && owner.Heap >= Request.Heaps.GetSize()))
            {
                return Reject(GraphPlanError::Layout);
            }
        }
        for (uint32 index = 0; index < Graph.Resources.GetSize(); ++index)
        {
            Failure = { .Resource = index };
            const GraphStorageDescription& resource = Graph.Resources[index];
            if (IsNameValid(resource.Name) == false || HasValidLayout(resource) == false)
            {
                return Reject(GraphPlanError::Layout);
            }
            for (uint32 prior = 0; prior < index; ++prior)
            {
                if (AreNamesEqual(resource.Name, Graph.Resources[prior].Name) == true)
                {
                    return Reject(GraphPlanError::InvalidPlan);
                }
            }
        }
        for (uint32 index = 0; index < Request.Inputs.GetSize(); ++index)
        {
            const GraphInputVersion& input = Request.Inputs[index];
            Failure = { .Resource = input.Resource, .Owner = input.Owner };
            if (input.Resource >= Resources.GetSize() || input.Owner >= Request.Owners.GetSize() ||
                input.IsReady == false || input.Revision == 0 || input.RowPitch == 0 ||
                input.Generation != Request.Owners[input.Owner].Generation)
            {
                return Reject(GraphPlanError::MissingInput);
            }
            ResourceState& state = Resources[input.Resource];
            const GraphStorageDescription& resource = Graph.Resources[input.Resource];
            if (state.Input != GRAPH_ABSENT || (resource.IsImported == false && resource.IsHistory == false))
            {
                return Reject(GraphPlanError::MissingInput);
            }
            state.Input = index;
        }
        // Input enumeration order does not affect copy indices or the digest.
        for (uint32 index = 0; index < Resources.GetSize(); ++index)
        {
            ResourceState& state = Resources[index];
            if (state.Input == GRAPH_ABSENT)
            {
                continue;
            }
            const GraphInputVersion& input = Request.Inputs[state.Input];
            const GraphStorageDescription& resource = Graph.Resources[index];
            Failure = { .Resource = index, .Owner = input.Owner };
            if (MakeCopy(
                    {
                        .Resource = input.Resource,
                        .Owner = input.Owner,
                        .Revision = input.Revision,
                        .RowPitch = input.RowPitch,
                        .Readers = {},
                        .RemoteReaders = {},
                        .IsRetained = true,
                        .IsPriorHistory = resource.IsHistory,
                    },
                    state.Current) == false)
            {
                return false;
            }
            if (resource.IsHistory == true && Request.Frame.ShouldResetHistory == true)
            {
                // The prior committed allocation is still charged. It must never satisfy a reset read.
                state.Current = GRAPH_ABSENT;
                continue;
            }
            state.Owner = input.Owner;
        }
        return true;
    }

    bool Bind(const GraphVersionUse& use, GraphScheduledUse& outBinding) noexcept
    {
        Failure = { .Pass = use.Pass, .Resource = use.Resource };
        if (use.Pass >= Plan.Passes.GetSize() || use.Resource >= Resources.GetSize() ||
            (use.Read == GRAPH_ABSENT && use.Write == GRAPH_ABSENT))
        {
            return Reject(GraphPlanError::InvalidPlan);
        }
        GraphScheduledPass& pass = Plan.Passes[use.Pass];
        const uint32 owner = pass.Owner;
        Failure.Owner = owner;
        const GraphStorageDescription& resource = Graph.Resources[use.Resource];
        ResourceState& state = Resources[use.Resource];
        if (state.Owner == GRAPH_ABSENT)
        {
            state.Owner = owner;
        }
        if (RequiresOneOwner(resource) == true && state.Owner != owner)
        {
            return Reject(GraphPlanError::LocalOnly);
        }
        if (resource.IsHistory == true && state.Input == GRAPH_ABSENT && Request.Frame.ShouldResetHistory == false)
        {
            return Reject(GraphPlanError::MissingInput);
        }
        const uint32 current = state.Current;
        const uint32 version = current == GRAPH_ABSENT ? 0 : Plan.Copies[current].Version;
        const uint32 writer = current == GRAPH_ABSENT ? GRAPH_ABSENT : Plan.Copies[current].Producer;
        Failure.Predecessor = writer;
        if (writer != GRAPH_ABSENT)
        {
            pass.Waits.Set(writer);
        }
        outBinding.Pass = use.Pass;
        if (use.Read != GRAPH_ABSENT)
        {
            if (use.Read != version || (current != GRAPH_ABSENT && Plan.Copies[current].IsDefined == false))
            {
                return Reject(GraphPlanError::Version);
            }
            if (current == GRAPH_ABSENT)
            {
                if (resource.IsImported == true || (resource.IsInitialized == false && resource.IsHistory == false))
                {
                    return Reject(GraphPlanError::MissingInput);
                }
                if (MakeCopy(
                        {
                            .Resource = use.Resource,
                            .Owner = owner,
                            .Revision = Request.Frame.Frame,
                            .Readers = {},
                            .RemoteReaders = {},
                        },
                        state.Current) == false)
                {
                    return false;
                }
            }
            const uint32 source = state.Current;
            uint32 local = source;
            if (Plan.Copies[source].Owner != owner)
            {
                if (state.Replicas[owner] == 0)
                {
                    if (MakeCopy(
                            {
                                .Resource = use.Resource,
                                .Version = version,
                                .Owner = owner,
                                .Producer = writer,
                                .Source = source,
                                .Revision = Plan.Copies[source].Revision,
                                .Readers = {},
                                .RemoteReaders = {},
                            },
                            local) == false)
                    {
                        return false;
                    }
                    state.Replicas[owner] = local + 1;
                }
                local = state.Replicas[owner] - 1;
            }
            outBinding.Input = local;
            GraphResidentCopy& copy = Plan.Copies[local];
            copy.Readers.Set(use.Pass);
            if (pass.IsOutput == true)
            {
                copy.IsRetained = true;
                copy.IsPublished = true;
            }
            state.Readers.Set(use.Pass);
        }
        if (use.Write != GRAPH_ABSENT)
        {
            if (use.Write != version + 1 || Graph.Passes[use.Pass].IsOutput == true)
            {
                return Reject(GraphPlanError::Version);
            }
            state.Readers.Reset(use.Pass);
            pass.Waits |= state.Readers;
            state.Readers = {};
            state.Replicas = {};
            if (MakeCopy(
                    {
                        .Resource = use.Resource,
                        .Version = use.Write,
                        .Owner = owner,
                        .Producer = use.Pass,
                        .Revision = Request.Frame.Frame,
                        .Readers = {},
                        .RemoteReaders = {},
                        .IsDefined = use.IsStored,
                    },
                    state.Current) == false)
            {
                return false;
            }
            outBinding.Output = state.Current;
        }
        return true;
    }

    bool Resolve() noexcept
    {
        if (Resources.TryResize(Graph.Resources.GetSize()) == false ||
            Plan.Passes.TryResize(Graph.Passes.GetSize()) == false ||
            Plan.Uses.TryResize(Graph.Uses.GetSize()) == false ||
            Plan.Order.TryEnsureCapacity(Graph.Passes.GetSize()) == false)
        {
            return Reject(GraphPlanError::Capacity);
        }
        if (Assign() == false || PrepareInputs() == false)
        {
            return false;
        }
        for (usize index = 0; index < Graph.Uses.GetSize(); ++index)
        {
            const GraphVersionUse& use = Graph.Uses[index];
            if (index > 0 && use.Pass < Graph.Uses[index - 1].Pass)
            {
                Failure = { .Pass = use.Pass, .Resource = use.Resource };
                return Reject(GraphPlanError::Version);
            }
            if (Bind(use, Plan.Uses[index]) == false)
            {
                return false;
            }
        }
        for (uint32 index = 0; index < Resources.GetSize(); ++index)
        {
            const uint32 current = Resources[index].Current;
            const GraphStorageDescription& storage = Graph.Resources[index];
            if (storage.ExportVersion != GRAPH_ABSENT || (current != GRAPH_ABSENT && storage.IsHistory == true))
            {
                Failure = { .Resource = index };
                if (current == GRAPH_ABSENT || Plan.Copies[current].IsDefined == false ||
                    (storage.ExportVersion != GRAPH_ABSENT && Plan.Copies[current].Version != storage.ExportVersion))
                {
                    return Reject(GraphPlanError::Version);
                }
                Plan.Copies[current].IsRetained = true;
                Plan.Copies[current].IsPublished = true;
            }
        }
        GraphPassSet done;
        while (Plan.Order.GetSize() < Plan.Passes.GetSize())
        {
            uint32 selected = GRAPH_ABSENT;
            for (uint32 pass = 0; pass < Plan.Passes.GetSize(); ++pass)
            {
                if (done.IsSet(pass) == true)
                {
                    continue;
                }
                Failure = { .Pass = pass, .Owner = Plan.Passes[pass].Owner };
                if ((Plan.Passes[pass].Waits & ~done).IsNoneSet() == true)
                {
                    selected = pass;
                    break;
                }
            }
            if (selected == GRAPH_ABSENT)
            {
                for (uint32 before = 0; before < Plan.Passes.GetSize(); ++before)
                {
                    if (done.IsSet(before) == false && Plan.Passes[Failure.Pass].Waits.IsSet(before) == true)
                    {
                        Failure.Predecessor = before;
                        break;
                    }
                }
                return Reject(GraphPlanError::Cycle);
            }
            done.Set(selected);
            Plan.Order.Add(selected);
        }
        return true;
    }
};

// Canonical integer fields only. Never hash object padding, native handles or addresses.
struct ScheduleDigest final
{
    Sha256Hasher Hasher;
    bool IsValid = true;

    void Add(uint64 value) noexcept
    {
        StaticArray<uint8, sizeof(uint64)> bytes{};
        IsValid = IsValid == true && TryWriteLittleEndian(value, bytes) == true &&
                  Hasher.Add({bytes.GetData(), bytes.GetSize()}) == true;
    }

    void AddFlag(bool isSet) noexcept
    {
        Add(static_cast<uint64>(isSet));
    }

    void AddName(GraphName name) noexcept
    {
        Add(name.GetSize());
        IsValid = IsValid == true &&
                  Hasher.Add({reinterpret_cast<const uint8*>(name.GetDataOrNull()), name.GetSize()}) == true;
    }
};

Sha256Digest ComputeScheduleDigest(const GraphTopology& graph,
                                   const GraphScheduleRequest& request,
                                   const GraphSchedule& schedule) noexcept
{
    ScheduleDigest digest;
    digest.IsValid = digest.Hasher.Add(graph.Identity.Bytes);
    digest.AddName(graph.Configuration);
    digest.Add(request.Frame.Frame);
    digest.Add(request.Frame.Scene);
    digest.Add(request.Frame.Settings);
    digest.AddFlag(request.Frame.ShouldResetHistory);
    digest.AddFlag(request.CanOverlap);
    digest.Add(request.Owners.GetSize());
    for (usize index = 0; index < request.Owners.GetSize(); ++index)
    {
        const GraphOwnerLimits& owner = request.Owners[index];
        const GraphExecutor& executor = schedule.Inventory.Executors[index];
        digest.Add(owner.Generation);
        digest.Add(owner.RowAlignment);
        digest.Add(owner.Uploads);
        digest.Add(owner.Readbacks);
        digest.Add(owner.Heap);
        digest.Add(owner.Bytes);
        digest.AddFlag(executor.IsCpu);
        digest.Add(static_cast<uint64>(executor.Backend));
        digest.AddFlag(executor.HasPresentation);
        digest.AddFlag(executor.HasMetalFxSpatial);
        digest.Add(static_cast<uint64>(executor.Kind));
        digest.Add(executor.Profile.Storage.ResourceBytes);
        digest.Add(executor.Profile.Storage.TransferBytes);
        digest.Add(executor.Profile.Storage.TransferSlices);
        digest.AddFlag(executor.Enabled.HasShaderFloat64);
        digest.AddFlag(executor.Enabled.RayQueries);
        digest.Add(executor.Adapter.DriverId);
        for (const uint8 byte : executor.Adapter.Bytes)
        {
            digest.Add(byte);
        }
    }
    digest.Add(request.StagingBytes);
    digest.Add(request.Heaps.GetSize());
    for (const uint64 bytes : request.Heaps)
    {
        digest.Add(bytes);
    }
    digest.Add(graph.Resources.GetSize());
    for (usize index = 0; index < graph.Resources.GetSize(); ++index)
    {
        const GraphStorageDescription& resource = graph.Resources[index];
        digest.AddName(resource.Name);
        digest.Add(static_cast<uint64>(resource.Format));
        digest.Add(resource.Width);
        digest.Add(resource.Height);
        digest.Add(resource.ElementBytes);
        digest.AddFlag(resource.IsHistory);
        digest.AddFlag(resource.IsImported);
        digest.AddFlag(resource.IsInitialized);
        digest.AddFlag(resource.IsLocal);
        digest.Add(resource.ExportVersion);
        digest.Add(request.Aliases.IsEmpty() == true ? 0 : request.Aliases[index]);
    }
    digest.Add(schedule.Order.GetSize());
    for (const uint32 index : schedule.Order)
    {
        digest.Add(index);
        digest.AddName(graph.Passes[index].Name);
        digest.AddName(graph.Passes[index].Group);
        digest.AddFlag(graph.Passes[index].IsOutput);
        digest.Add(schedule.Passes[index].Owner);
        digest.Add(schedule.Passes[index].Scratch);
        for (const uint64 word : schedule.Passes[index].Waits.GetWords())
        {
            digest.Add(word);
        }
    }
    digest.Add(schedule.Uses.GetSize());
    for (const GraphScheduledUse& use : schedule.Uses)
    {
        digest.Add(use.Pass);
        digest.Add(use.Input);
        digest.Add(use.Output);
    }
    digest.Add(schedule.Copies.GetSize());
    for (const GraphResidentCopy& copy : schedule.Copies)
    {
        digest.Add(copy.Resource);
        digest.Add(copy.Version);
        digest.Add(copy.Owner);
        digest.Add(copy.Producer);
        digest.Add(copy.Source);
        digest.Add(copy.Revision);
        digest.Add(copy.RowPitch);
        digest.AddFlag(copy.IsRetained);
        digest.AddFlag(copy.IsDefined);
    }
    return digest.IsValid == true ? digest.Hasher.Finish() : Sha256Digest{};
}
} // namespace

const char* GetGraphPlanRepair(GraphPlanError error) noexcept
{
    switch (error)
    {
        case GraphPlanError::None:
            return "";
        case GraphPlanError::InvalidPlan:
            return "Rebuild the selected topology and supply the matching bounded tables.";
        case GraphPlanError::StaleInventory:
            return "Refresh executor eligibility and rebind the current sessions.";
        case GraphPlanError::UnknownPin:
            return "Choose a live pass or group and an allowed owner. Supply a default for unpinned passes.";
        case GraphPlanError::ConflictingPin:
            return "Remove duplicate pins and assign the whole group to one owner.";
        case GraphPlanError::Excluded:
            return "Check the exclusion, enable the required feature or supply the matching trusted stage.";
        case GraphPlanError::Cycle:
            return "Remove the ordering edge that contradicts a predecessor or resource hazard.";
        case GraphPlanError::Version:
            return "Read the last stored version and give each write a new consecutive version.";
        case GraphPlanError::MissingInput:
            return "Supply a ready current input or explicitly reset history.";
        case GraphPlanError::LocalOnly:
            return "Keep this resource on its original owner or reset its history.";
        case GraphPlanError::Route:
            return "Co-locate these passes or enable exact readback and upload for this format.";
        case GraphPlanError::Layout:
            return "Match the declared format, element size, row pitch and owner alignment.";
        case GraphPlanError::Alias:
            return "Give overlapping or incompatible versions separate storage.";
        case GraphPlanError::Overflow:
            return "Check timing units and reduce excessive dimensions, pitches or reservation sizes.";
        case GraphPlanError::Budget:
            return "Reduce concurrent storage or supply enough owner, heap and staging space.";
        case GraphPlanError::Capacity:
            return "Reduce graph complexity or release memory before retrying.";
    }
    return "Rebuild the graph.";
}

bool internal::ResolveGraphPlacement(const GraphTopology& topology,
                                     const GraphEligibility& inventory,
                                     const GraphScheduleRequest& request,
                                     GraphPlacementDomain& outDomain,
                                     GraphPlanFailure& outFailure) noexcept
{
    if (IsBounded(topology, inventory, request) == false)
    {
        outFailure = { .Error = GraphPlanError::InvalidPlan };
        return false;
    }
    GraphSchedule pinned;
    pinned.Inventory = inventory;
    if (pinned.Passes.TryResize(inventory.PassCount) == false)
    {
        outFailure = { .Error = GraphPlanError::Capacity };
        return false;
    }
    Planner planner{topology, request, pinned, outFailure, {}};
    if (planner.ApplyPins() == false)
    {
        return false;
    }
    // Collapse overlapping name groups and local resources onto their earliest member.
    GraphAssignments& leaders = outDomain.Leaders;
    for (uint32 pass = 0; pass < inventory.PassCount; ++pass)
    {
        leaders[pass] = pass;
        const GraphName group = topology.Passes[pass].Group;
        for (uint32 prior = 0; prior < pass && group.IsEmpty() == false; ++prior)
        {
            if (AreNamesEqual(group, topology.Passes[prior].Group) == true)
            {
                leaders[pass] = prior;
                break;
            }
        }
        outDomain.Allowed[pass] = (uint32{1} << inventory.ExecutorCount) - 1;
    }
    StaticArray<uint32, MAX_GRAPH_RESOURCES> first{};
    for (uint32& pass : first)
    {
        pass = GRAPH_ABSENT;
    }
    for (const GraphVersionUse& use : topology.Uses)
    {
        if (use.Pass >= inventory.PassCount || use.Resource >= topology.Resources.GetSize())
        {
            outFailure = { .Error = GraphPlanError::InvalidPlan, .Pass = use.Pass, .Resource = use.Resource };
            return false;
        }
        if (RequiresOneOwner(topology.Resources[use.Resource]) == false)
        {
            continue;
        }
        uint32& member = first[use.Resource];
        if (member == GRAPH_ABSENT)
        {
            member = use.Pass;
        }
        const uint32 left = leaders[member];
        const uint32 right = leaders[use.Pass];
        if (left != right)
        {
            for (usize index = 0; index < inventory.PassCount; ++index)
            {
                if (leaders[index] == left || leaders[index] == right)
                {
                    leaders[index] = left < right ? left : right;
                }
            }
        }
    }
    for (const GraphInputVersion& input : request.Inputs)
    {
        if (input.Resource >= topology.Resources.GetSize() || input.Owner >= inventory.ExecutorCount)
        {
            outFailure = { .Error = GraphPlanError::MissingInput, .Resource = input.Resource, .Owner = input.Owner };
            return false;
        }
        const uint32 pass = first[input.Resource];
        if (pass != GRAPH_ABSENT &&
            (topology.Resources[input.Resource].IsHistory == false || request.Frame.ShouldResetHistory == false))
        {
            outDomain.Allowed[leaders[pass]] &= uint32{1} << input.Owner;
        }
    }
    for (uint32 pass = 0; pass < inventory.PassCount; ++pass)
    {
        const uint32 pin = pinned.Passes[pass].Owner;
        uint32& mask = outDomain.Allowed[leaders[pass]];
        if (pin != GRAPH_ABSENT)
        {
            mask &= uint32{1} << pin;
        }
        if (mask == 0)
        {
            outFailure = { .Error = GraphPlanError::LocalOnly, .Pass = pass, .Owner = pin };
            return false;
        }
        for (uint32 owner = 0; owner < inventory.ExecutorCount; ++owner)
        {
            if (inventory.Decisions[pass][owner] != GraphExclusion::None)
            {
                mask &= ~(uint32{1} << owner);
                if (mask == 0)
                {
                    outFailure =
                    {
                        .Error = GraphPlanError::Excluded,
                        .Pass = pass,
                        .Owner = owner,
                        .Exclusion = inventory.Decisions[pass][owner],
                    };
                    return false;
                }
            }
        }
    }
    outFailure = {};
    return true;
}

bool internal::BuildGraphSchedule(const GraphTopology& topology,
                                  const GraphEligibility& inventory,
                                  const GraphScheduleRequest& request,
                                  GraphSchedule& inoutSchedule,
                                  GraphPlanFailure& outFailure) noexcept
{
    if (IsBounded(topology, inventory, request) == false)
    {
        outFailure = { .Error = GraphPlanError::InvalidPlan };
        return false;
    }
    GraphSchedule candidate;
    candidate.Frame = request.Frame;
    candidate.CanOverlap = request.CanOverlap;
    candidate.Inventory = inventory;
    for (usize owner = 0; owner < request.Owners.GetSize(); ++owner)
    {
        candidate.Generations[owner] = request.Owners[owner].Generation;
    }
    Planner planner{topology, request, candidate, outFailure, {}};
    if (planner.Resolve() == false || ReserveGraphStorage(topology, request, candidate, outFailure) == false)
    {
        return false;
    }
    candidate.Digest = ComputeScheduleDigest(topology, request, candidate);
    if (candidate.Digest == Sha256Digest{})
    {
        outFailure = { .Error = GraphPlanError::Overflow };
        return false;
    }
    inoutSchedule = core::Move(candidate);
    outFailure = {};
    return true;
}

bool PlanGraphSchedule(const GraphTopology& topology,
                       const GraphEligibility& inventory,
                       const GraphScheduleRequest& request,
                       GraphSchedule& inoutSchedule,
                       GraphPlanFailure& outFailure) noexcept
{
    if (IsGraphInventoryCurrent(inventory, topology.Identity) == false)
    {
        outFailure = { .Error = GraphPlanError::StaleInventory };
        return false;
    }
    return internal::BuildGraphSchedule(topology, inventory, request, inoutSchedule, outFailure);
}
} // namespace ludus::graphics::renderer
