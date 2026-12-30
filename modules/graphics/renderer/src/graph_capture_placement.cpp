#include <ludus/graphics/renderer/graph_capture_placement.hpp>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/timers.hpp>
#include <ludus/graphics/render_graph_cpu/resource_store.hpp>
#include <ludus/graphics/renderer/graph_execution.hpp>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/rhi.h>

#include <cstring>
#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
using parsing::JsonValue;
using render_graph_cpu::CpuCancellation;
using render_graph_cpu::CpuGraphStatus;
namespace
{
constexpr uint32 IMAGE_FORMATS = GetGraphFormatBit(GraphStorage::Rgba8) | GetGraphFormatBit(GraphStorage::Rgba16Float) |
                                 GetGraphFormatBit(GraphStorage::Rgba32Float) |
                                 GetGraphFormatBit(GraphStorage::Depth32Float);
constexpr uint32 GPU_TARGETS = (uint32{1} << content::render_graph_format::SHADER_TARGET_COUNT) - 1;
constexpr usize REPORT_CAPACITY = usize{2} * 1024 * 1024;
constexpr uint64 EXPORT_TIMEOUT_SECONDS = 30;
constexpr const char* INVALID_REQUEST = "Rebuild the capture with matching tools and a valid execution request.";
constexpr const char* MISSING_DEVICE = "GPU unavailable. Choose a live catalog entry or remove the GPU and its pins.";

bool IsText(JsonValue value, const char* expected) noexcept
{
    LUDUS_ASSERT(expected != nullptr);
    std::string_view text;
    return value.String(text) == true && text == expected;
}

GraphName ReadName(JsonValue value) noexcept
{
    std::string_view text;
    return value.String(text) == true ? GraphName{text.data(), text.size()} : GraphName{};
}

bool ReadIndex(JsonValue value, uint32& outIndex) noexcept
{
    uint64 number = 0;
    return value.Integer(number) == true && TryIntegerCast(number, outIndex) == true && outIndex != GRAPH_ABSENT;
}

bool ReadVersion(JsonValue value, uint32& outVersion) noexcept
{
    outVersion = GRAPH_ABSENT;
    return value.Null() == true || ReadIndex(value, outVersion) == true;
}

bool ReadDigest(JsonValue value, Sha256Digest& outDigest) noexcept
{
    if (value.Count() != SHA256_DIGEST_BYTES)
    {
        return false;
    }
    for (usize index = 0; index < SHA256_DIGEST_BYTES; ++index)
    {
        uint64 byte = 0;
        if (value.At(index).Integer(byte) == false || TryIntegerCast(byte, outDigest.Bytes[index]) == false)
        {
            return false;
        }
    }
    return outDigest != Sha256Digest{};
}

bool ReadStorage(JsonValue value, GraphStorageDescription& outStorage) noexcept
{
    const JsonValue format = value.Get("format");
    if (IsText(format, "Rgba8") == true)
    {
        outStorage.Format = GraphStorage::Rgba8;
    }
    else if (IsText(format, "Rgba16Float") == true)
    {
        outStorage.Format = GraphStorage::Rgba16Float;
    }
    else if (IsText(format, "Rgba32Float") == true)
    {
        outStorage.Format = GraphStorage::Rgba32Float;
    }
    else if (IsText(format, "Depth32Float") == true)
    {
        outStorage.Format = GraphStorage::Depth32Float;
    }
    else if (IsText(format, "Records") == true)
    {
        outStorage.Format = GraphStorage::Records;
    }
    else if (IsText(format, "Opaque") == false)
    {
        return false;
    }
    outStorage.Name = ReadName(value.Get("name"));
    return value.Get("width").Integer(outStorage.Width) == true &&
           value.Get("height").Integer(outStorage.Height) == true &&
           value.Get("stride").Integer(outStorage.ElementBytes) == true &&
           value.Get("initialized").Boolean(outStorage.IsInitialized) == true &&
           value.Get("history").Boolean(outStorage.IsHistory) == true &&
           value.Get("local").Boolean(outStorage.IsLocal) == true &&
           value.Get("imported").Boolean(outStorage.IsImported) == true && outStorage.IsImported == false &&
           ReadVersion(value.Get("version"), outStorage.ExportVersion) == true;
}

struct CaptureTables final
{
    Array<GraphPassRequirements> Requirements;
    Array<GraphPassIdentity> Passes;
    Array<GraphOrdering> Order;
    Array<GraphStorageDescription> Resources;
    Array<GraphVersionUse> Uses;
    Array<GraphPin> Pins;
    StaticArray<GraphOwnerLimits, MAX_GRAPH_EXECUTORS> Limits{};

    bool Read(JsonValue root, GraphExecutionRequest& outRequest) noexcept
    {
        const JsonValue passes = root.Get("passes");
        const JsonValue order = root.Get("order");
        const JsonValue resources = root.Get("resources");
        const JsonValue uses = root.Get("uses");
        const JsonValue pins = root.Get("pins");
        if (passes.Count() == 0 || passes.Count() > MAX_GRAPH_OPERATIONS || order.Array() == false ||
            resources.Array() == false || uses.Array() == false || pins.Array() == false ||
            Requirements.TryResize(passes.Count()) == false || Passes.TryResize(passes.Count()) == false ||
            Order.TryResize(order.Count()) == false || Resources.TryResize(resources.Count()) == false ||
            Uses.TryResize(uses.Count()) == false || Pins.TryResize(pins.Count()) == false)
        {
            return false;
        }
        for (usize index = 0; index < Passes.GetSize(); ++index)
        {
            const JsonValue row = passes.At(index);
            GraphPassIdentity& pass = Passes[index];
            pass.Name = ReadName(row.Get("name"));
            pass.Group = ReadName(row.Get("group"));
            GraphPassRequirements& stage = Requirements[index];
            stage.Requirements.CanRunOnCpu = true;
            if (row.Get("output").Boolean(pass.IsOutput) == false ||
                row.Get("float64").Boolean(stage.Requirements.IsFloat64Required) == false)
            {
                return false;
            }
            // The freshly admitted CPU package contains no GPU shader artifacts. Only
            // exact, portable offscreen exports have a second implementation here.
            if (pass.IsOutput == true)
            {
                stage.Requirements.TargetMask = GPU_TARGETS;
            }
            else
            {
                stage.Operation =
                    IsText(row.Get("kind"), "Raster") == true ? GraphOperation::Raster : GraphOperation::Compute;
                stage.HasCpuArtifact = true;
            }
        }
        for (usize index = 0; index < Order.GetSize(); ++index)
        {
            const JsonValue edge = order.At(index);
            if (ReadIndex(edge.At(0), Order[index].Before) == false ||
                ReadIndex(edge.At(1), Order[index].After) == false)
            {
                return false;
            }
        }
        for (usize index = 0; index < Resources.GetSize(); ++index)
        {
            if (ReadStorage(resources.At(index), Resources[index]) == false)
            {
                return false;
            }
        }
        for (usize index = 0; index < Uses.GetSize(); ++index)
        {
            const JsonValue row = uses.At(index);
            GraphVersionUse& use = Uses[index];
            if (ReadIndex(row.Get("pass"), use.Pass) == false ||
                ReadIndex(row.Get("resource"), use.Resource) == false ||
                ReadVersion(row.Get("read"), use.Read) == false || ReadVersion(row.Get("write"), use.Write) == false ||
                row.Get("stored").Boolean(use.IsStored) == false)
            {
                return false;
            }
        }
        for (usize index = 0; index < Pins.GetSize(); ++index)
        {
            const JsonValue row = pins.At(index);
            Pins[index].Name = ReadName(row.Get("name"));
            if (ReadIndex(row.Get("owner"), Pins[index].Owner) == false ||
                row.Get("group").Boolean(Pins[index].IsGroup) == false)
            {
                return false;
            }
        }
        const JsonValue placement = root.Get("placement");
        if (IsText(placement, "automatic") == true)
        {
            outRequest.Placement = GraphPlacement::Automatic;
        }
        else if (IsText(placement, "explicit") == true)
        {
            outRequest.Placement = GraphPlacement::Explicit;
        }
        else if (IsText(placement, "single") == false)
        {
            return false;
        }
        const JsonValue schedule = root.Get("schedule");
        outRequest.Schedule.CanOverlap = IsText(schedule, "concurrent") == true;
        outRequest.Schedule.Pins = {Pins.GetData(), Pins.GetSize()};
        outRequest.Schedule.Frame = {1, 1, 1, true};
        outRequest.Schedule.StagingBytes = render_graph_cpu::DEFAULT_CPU_RETAINED_BYTES;
        Limits[0] =
        {
            .Generation = 1,
            .Bytes = render_graph_cpu::DEFAULT_CPU_STORAGE_BYTES,
            .Readbacks = IMAGE_FORMATS,
        };
        return (IsText(schedule, "serial") == true || IsText(schedule, "concurrent") == true) &&
               ReadIndex(root.Get("default"), outRequest.Schedule.DefaultOwner) == true &&
               (root.Get("expected").Null() == true || ReadDigest(root.Get("expected"), outRequest.Expected) == true);
    }
};

struct ExportReplica final
{
    uint32 Resource = GRAPH_ABSENT;
    uint32 Owner = GRAPH_ABSENT;
    Array<uint8> Bytes;
    rhi::BufferHandle Buffer{};
    rhi::ReadbackTicket Ticket{};
    usize Offset = 0;
    usize Pending = 0;
};
} // namespace

struct GraphCapturePlacement::State final
{
    parsing::JsonDocument Document;
    StaticArray<rhi::DeviceHandle, rhi::MAX_DEVICE_OWNERS> Devices{};
    GraphName Subject;
    Array<uint8> Report;
    usize ReportSize = 0;
    GraphSchedule Schedule;
    Array<ExportReplica> Replicas;
    bool IsComplete = false;

    ~State() noexcept
    {
        for (ExportReplica& replica : Replicas)
        {
            const rhi::DeviceHandle device = Devices[replica.Owner - 1];
            if (replica.Pending != 0)
            {
                static_cast<void>(rhi::Release(device, replica.Ticket));
            }
            if (replica.Buffer != rhi::BufferHandle{})
            {
                static_cast<void>(rhi::Destroy(device, replica.Buffer));
            }
        }
        for (rhi::DeviceHandle& device : Devices)
        {
            if (device != rhi::DeviceHandle{})
            {
                static_cast<void>(rhi::DestroyDevice(device));
            }
        }
    }

    bool OpenDevices(JsonValue root, CaptureTables& inoutTables, GraphExecutionRequest& inoutRequest) noexcept
    {
        const JsonValue adapters = root.Get("adapters");
        const JsonValue allowed = root.Get("allowed");
        rhi::AdapterCatalog catalog;
        if (adapters.Array() == false || adapters.Count() > Devices.GetSize() ||
            allowed.Count() != 1 + adapters.Count() || IsText(allowed.At(0), "cpu") == false)
        {
            return false;
        }
        for (usize index = 0; index < adapters.Count(); ++index)
        {
            Subject = ReadName(allowed.At(index + 1));
            uint32 ordinal = 0;
            if ((index == 0 && rhi::GetAdapterCatalog(catalog) != rhi::AdapterStatus::Ready) ||
                ReadIndex(adapters.At(index), ordinal) == false || ordinal >= catalog.Count ||
                catalog.Adapters[ordinal].Identity.IsAutomatic() == true)
            {
                return false;
            }
            rhi::DeviceDescription description;
            description.Adapter = catalog.Adapters[ordinal].Identity;
            description.Required.PortableRaster = true;
            rhi::SurfaceHandle surface;
            rhi::DeviceInfo information;
            if (rhi::CreateDevice({}, { .Width = 1, .Height = 1 }, description, Devices[index], surface) !=
                    rhi::DeviceStatus::Ready ||
                rhi::GetDeviceInfo(Devices[index], information) != rhi::DeviceStatus::Ready ||
                information.Adapter.Identity != description.Adapter)
            {
                return false;
            }
            inoutTables.Limits[index + 1] =
            {
                .Generation = 1,
                .Bytes = information.Profile.Storage.ResourceBytes,
                .Uploads = IMAGE_FORMATS,
                .Readbacks = IMAGE_FORMATS,
            };
        }
        Subject = {};
        inoutRequest.Allowed.IsCpuAllowed = true;
        inoutRequest.Allowed.Devices = {Devices.GetData(), adapters.Count()};
        inoutRequest.Schedule.Owners = {inoutTables.Limits.GetData(), allowed.Count()};
        return true;
    }

    bool ReserveExports(JsonValue outputs) noexcept
    {
        for (const GraphResidentCopy& copy : Schedule.Copies)
        {
            if (copy.Route == GraphRoute::Local)
            {
                continue;
            }
            const rhi::DeviceProfile& profile = Schedule.Inventory.Executors[copy.Owner].Profile;
            usize size = 0;
            if (copy.Route != GraphRoute::Upload || copy.IsPublished == false ||
                TryIntegerCast(copy.Bytes, size) == false || size > profile.Raster.MaxBufferSize ||
                profile.Storage.TransferBytes < sizeof(uint32) || size % sizeof(uint32) != 0)
            {
                return false;
            }
            ExportReplica replica;
            replica.Owner = copy.Owner;
            for (usize index = 0; index < outputs.Count(); ++index)
            {
                uint32 resource = GRAPH_ABSENT;
                if (ReadIndex(outputs.At(index), resource) == true && resource == copy.Resource)
                {
                    replica.Resource = static_cast<uint32>(index);
                    break;
                }
            }
            if (replica.Resource == GRAPH_ABSENT || replica.Bytes.TryResize(size) == false ||
                Replicas.TryAdd(core::Move(replica)) == false)
            {
                return false;
            }
        }
        return true;
    }

    const char* Plan(JsonValue root) noexcept
    {
        GraphExecutionRequest request;
        CaptureTables tables;
        GraphExecutorPlan plan;
        if (ReadDigest(root.Get("identity"), plan.Identity) == false || tables.Read(root, request) == false)
        {
            return INVALID_REQUEST;
        }
        if (OpenDevices(root, tables, request) == false)
        {
            return MISSING_DEVICE;
        }
        plan.Configuration.CanRunOnCpu = true;
        plan.Configuration.TargetMask = GPU_TARGETS;
        plan.Passes = {tables.Requirements.GetData(), tables.Requirements.GetSize()};
        const GraphTopology topology
        {
            .Identity = plan.Identity,
            .Configuration = ReadName(root.Get("configuration")),
            .Passes = {tables.Passes.GetData(), tables.Passes.GetSize()},
            .Order = {tables.Order.GetData(), tables.Order.GetSize()},
            .Resources = {tables.Resources.GetData(), tables.Resources.GetSize()},
            .Uses = {tables.Uses.GetData(), tables.Uses.GetSize()},
        };
        GraphPlacementReport report;
        if (PlanGraphExecution(plan, topology, request, Schedule, report) == false)
        {
            const GraphPlanFailure& failure = report.Failure;
            if (failure.Pass < tables.Passes.GetSize())
            {
                Subject = tables.Passes[failure.Pass].Name;
            }
            else if (failure.Pin < tables.Pins.GetSize())
            {
                Subject = tables.Pins[failure.Pin].Name;
            }
            else if (failure.Resource < tables.Resources.GetSize())
            {
                Subject = tables.Resources[failure.Resource].Name;
            }
            if (failure.Error == GraphPlanError::Excluded)
            {
                return "The selected package has only host shaders. Pin the shader to cpu or provide GPU stages "
                       "through the SDK.";
            }
            if (failure.Error == GraphPlanError::StaleInventory)
            {
                return "Configuration, view, assignment or device changed. Validate and export a fresh assignment.";
            }
            return GetGraphPlanRepair(failure.Error);
        }
        if (ReserveExports(root.Get("outputs")) == false)
        {
            return "Cannot reserve offscreen copies. Reduce the view size or place the export on cpu.";
        }
        if (Report.TryResize(REPORT_CAPACITY) == false || WriteGraphExecution(topology,
                                                                              request,
                                                                              Schedule,
                                                                              report,
                                                                              {Report.GetData(), Report.GetSize()},
                                                                              ReportSize) == false)
        {
            return "Execution report too large. Reduce the selected graph.";
        }
        return nullptr;
    }

    bool Advance(const CpuRenderGraph& graph, ExportReplica& inoutReplica) noexcept
    {
        using Result = rhi::RasterStatus;
        const GraphExecutor& executor = Schedule.Inventory.Executors[inoutReplica.Owner];
        const rhi::DeviceHandle device = executor.Device;
        Array<uint8>& bytes = inoutReplica.Bytes;
        if (inoutReplica.Buffer == rhi::BufferHandle{})
        {
            if (graph.ReadOutput(inoutReplica.Resource, {bytes.GetData(), bytes.GetSize()}) != CpuGraphStatus::Success)
            {
                return false;
            }
            const Result created = rhi::CreateBuffer(device,
                                                     {rhi::BufferRole::Vertex, bytes.GetSize()},
                                                     {bytes.GetData(), bytes.GetSize()},
                                                     inoutReplica.Buffer);
            return created == Result::Pending || created == Result::Ready;
        }
        if (rhi::PollLifetime(device) != Result::Ready)
        {
            return false;
        }
        if (inoutReplica.Pending == 0)
        {
            const Result ready = rhi::GetStatus(device, inoutReplica.Buffer);
            if (ready == Result::Pending)
            {
                return true;
            }
            const usize remaining = bytes.GetSize() - inoutReplica.Offset;
            const usize limit = executor.Profile.Storage.TransferBytes;
            const usize count = remaining < limit ? remaining : limit;
            if (ready != Result::Ready || rhi::RequestBufferReadback(device,
                                                                     inoutReplica.Buffer,
                                                                     inoutReplica.Offset,
                                                                     count,
                                                                     inoutReplica.Ticket) != Result::Pending)
            {
                return false;
            }
            inoutReplica.Pending = count;
            return true;
        }
        const Result result = rhi::GetStatus(device, inoutReplica.Ticket);
        if (result == Result::Pending)
        {
            return true;
        }
        if (result != Result::Ready ||
            rhi::CopyReadback(device,
                              inoutReplica.Ticket,
                              bytes.GetData() + inoutReplica.Offset,
                              inoutReplica.Pending) != Result::Ready ||
            rhi::Release(device, inoutReplica.Ticket) != Result::Ready)
        {
            return false;
        }
        inoutReplica.Offset += inoutReplica.Pending;
        inoutReplica.Pending = 0;
        return inoutReplica.Offset != bytes.GetSize() || rhi::Destroy(device, inoutReplica.Buffer) == Result::Ready;
    }
};

GraphCapturePlacement::GraphCapturePlacement() noexcept = default;
GraphCapturePlacement::~GraphCapturePlacement() noexcept = default;

const char* GraphCapturePlacement::Prepare(BorrowedView<const uint8> description) noexcept
{
    if (mState.Get() != nullptr || description.IsValid() == false)
    {
        return INVALID_REQUEST;
    }
    if (description.IsEmpty() == true)
    {
        return nullptr;
    }
    mState.Reset(new (std::nothrow) State());
    parsing::ParseError error;
    if (mState.Get() == nullptr ||
        mState->Document.Read({reinterpret_cast<const char*>(description.GetDataOrNull()), description.GetSize()},
                              error) != parsing::ParseStatus::Ok)
    {
        return INVALID_REQUEST;
    }
    return mState->Plan(mState->Document.Root());
}

BorrowedView<const uint8> GraphCapturePlacement::GetReport() const noexcept
{
    if (mState.Get() == nullptr)
    {
        return {};
    }
    return {mState->Report.GetData(), mState->ReportSize};
}

GraphName GraphCapturePlacement::GetSubject() const noexcept
{
    return mState.Get() == nullptr ? GraphName{} : mState->Subject;
}

bool GraphCapturePlacement::FinishExports(const CpuRenderGraph& graph, CpuCancellation cancellation) noexcept
{
    if (mState.Get() == nullptr)
    {
        return true;
    }
    if (mState->ReportSize == 0)
    {
        return false;
    }
    mState->IsComplete = false;
    for (ExportReplica& replica : mState->Replicas)
    {
        replica.Offset = 0;
    }
    time::Deadline deadline;
    if (deadline.Arm(time::Now(), time::Seconds(EXPORT_TIMEOUT_SECONDS)) != time::TimeStatus::Ok)
    {
        return false;
    }
    while (deadline.IsExpired(time::Now()) == false)
    {
        if (cancellation.IsRequestedOrNull != nullptr &&
            cancellation.IsRequestedOrNull(cancellation.ContextOrNull) == true)
        {
            return false;
        }
        StaticArray<bool, MAX_GRAPH_EXECUTORS> isBusy{};
        bool hasWork = false;
        for (ExportReplica& replica : mState->Replicas)
        {
            if (replica.Offset == replica.Bytes.GetSize() || isBusy[replica.Owner] == true)
            {
                continue;
            }
            if (mState->Advance(graph, replica) == false)
            {
                return false;
            }
            hasWork = true;
            isBusy[replica.Owner] = true;
            if (mState->Schedule.CanOverlap == false)
            {
                break;
            }
        }
        if (hasWork == false)
        {
            mState->IsComplete = true;
            return true;
        }
        threading::SleepFor(time::Milliseconds(1));
    }
    return false;
}

CpuGraphStatus GraphCapturePlacement::ReadOutput(const CpuRenderGraph& graph,
                                                 uint32 resource,
                                                 BorrowedView<uint8> outBytes) const noexcept
{
    if (mState.Get() != nullptr)
    {
        if (mState->IsComplete == false)
        {
            return CpuGraphStatus::NotInitialized;
        }
        for (const ExportReplica& replica : mState->Replicas)
        {
            if (replica.Resource == resource)
            {
                if (outBytes.IsValid() == false || outBytes.GetSize() != replica.Bytes.GetSize())
                {
                    return CpuGraphStatus::InvalidArgument;
                }
                std::memcpy(outBytes.GetDataOrNull(), replica.Bytes.GetData(), replica.Bytes.GetSize());
                return CpuGraphStatus::Success;
            }
        }
    }
    return graph.ReadOutput(resource, outBytes);
}
} // namespace ludus::graphics::renderer
