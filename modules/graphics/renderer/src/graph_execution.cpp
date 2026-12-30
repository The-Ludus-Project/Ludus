#include <ludus/graphics/renderer/graph_execution.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/parsing/json.hpp>

#include <cstring>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace
{
using parsing::JsonWriter;

void WriteBytes(JsonWriter& inoutWriter, BorrowedView<const uint8> bytes) noexcept
{
    inoutWriter.Raw("[");
    for (usize index = 0; index < bytes.GetSize(); ++index)
    {
        if (index != 0)
        {
            inoutWriter.Raw(",");
        }
        inoutWriter.Integer(bytes[index]);
    }
    inoutWriter.Raw("]");
}

void WriteName(JsonWriter& inoutWriter, GraphName name) noexcept
{
    inoutWriter.String({name.IsEmpty() == true ? "" : name.GetDataOrNull(), name.GetSize()});
}

const char* GetReason(const GraphExecutionRequest& request, const GraphPassIdentity& pass) noexcept
{
    if (request.Expected != Sha256Digest{})
    {
        return "replay";
    }
    for (const GraphPin& pin : request.Schedule.Pins)
    {
        const GraphName subject = pin.IsGroup == true ? pass.Group : pass.Name;
        if (pin.Name.IsValid() == true && subject.IsEmpty() == false && pin.Name.GetSize() == subject.GetSize() &&
            std::memcmp(pin.Name.GetDataOrNull(), subject.GetDataOrNull(), subject.GetSize()) == 0)
        {
            return pin.IsGroup == true ? "group pin" : "pass pin";
        }
    }
    if (pass.Group.IsEmpty() == false)
    {
        return "co-location";
    }
    if (request.Placement == GraphPlacement::Automatic)
    {
        return "automatic";
    }
    return request.Placement == GraphPlacement::Single ? "single executor" : "default executor";
}

void WriteTargets(JsonWriter& inoutWriter, const GraphSchedule& schedule) noexcept
{
    inoutWriter.Raw(",\"targets\":[");
    for (usize owner = 0; owner < schedule.Inventory.ExecutorCount; ++owner)
    {
        const GraphExecutor& executor = schedule.Inventory.Executors[owner];
        if (owner != 0)
        {
            inoutWriter.Raw(",");
        }
        inoutWriter.Raw("{\"cpu\":");
        inoutWriter.Boolean(executor.IsCpu);
        inoutWriter.Raw(",\"float64\":");
        inoutWriter.Boolean(executor.Enabled.HasShaderFloat64);
        if (executor.IsCpu == false)
        {
            inoutWriter.Raw(",\"backend\":");
            inoutWriter.Integer(static_cast<uint32>(executor.Backend));
            inoutWriter.Raw(",\"adapter\":");
            WriteBytes(inoutWriter, executor.Adapter.Bytes);
            inoutWriter.Raw(",\"driver\":");
            inoutWriter.Integer(executor.Adapter.DriverId);
            inoutWriter.Raw(",\"transfer_capacity\":");
            inoutWriter.Integer(executor.Profile.Storage.TransferBytes);
            inoutWriter.Raw(",\"presentation\":");
            inoutWriter.Boolean(executor.HasPresentation);
        }
        inoutWriter.Raw(",\"peak_bytes\":");
        inoutWriter.Integer(schedule.Peak.Owners[owner]);
        inoutWriter.Raw("}");
    }
    inoutWriter.Raw("],\"staging_bytes\":");
    inoutWriter.Integer(schedule.Peak.Staging);
}

const char* GetRouteName(GraphRoute route) noexcept
{
    switch (route)
    {
        case GraphRoute::Local:
            return "local";
        case GraphRoute::Upload:
            return "upload";
        case GraphRoute::Readback:
            return "readback";
        case GraphRoute::Staged:
            return "staged";
    }
    return "unknown";
}
} // namespace

bool PlanGraphExecution(const GraphExecutorPlan& plan,
                        const GraphTopology& topology,
                        const GraphExecutionRequest& request,
                        GraphSchedule& inoutSchedule,
                        GraphPlacementReport& outReport) noexcept
{
    outReport = {};
    GraphEligibility inventory;
    const GraphEligibilityStatus status = DescribeGraphExecutors(plan, request.Allowed, inventory);
    const bool isReplay = request.Expected != Sha256Digest{};
    if (status == GraphEligibilityStatus::StaleOwner)
    {
        outReport.Failure.Error = GraphPlanError::StaleInventory;
        return false;
    }
    if (status == GraphEligibilityStatus::InvalidRequest || request.Placement > GraphPlacement::Automatic ||
        (request.Placement == GraphPlacement::Single && inventory.ExecutorCount != 1) ||
        (isReplay == true && request.Placement == GraphPlacement::Automatic))
    {
        outReport.Failure.Error = GraphPlanError::InvalidPlan;
        return false;
    }
    GraphScheduleRequest controls = request.Schedule;
    if (request.Placement == GraphPlacement::Single && controls.DefaultOwner == GRAPH_ABSENT)
    {
        controls.DefaultOwner = 0;
    }
    if (request.Placement == GraphPlacement::Automatic)
    {
        return PlanAutomaticGraphSchedule(topology, inventory, controls, request.Costs, inoutSchedule, outReport);
    }
    GraphSchedule candidate;
    if (PlanGraphSchedule(topology, inventory, controls, candidate, outReport.Failure) == false)
    {
        return false;
    }
    if (isReplay == true && request.Expected != candidate.Digest)
    {
        outReport.Failure.Error = GraphPlanError::StaleInventory;
        return false;
    }
    inoutSchedule = core::Move(candidate);
    return true;
}

bool WriteGraphExecution(const GraphTopology& topology,
                         const GraphExecutionRequest& request,
                         const GraphSchedule& schedule,
                         const GraphPlacementReport& report,
                         BorrowedView<uint8> outBytes,
                         usize& outSize) noexcept
{
    if (outBytes.IsValid() == false || topology.Configuration.IsValid() == false ||
        topology.Identity != schedule.Inventory.Identity || schedule.Digest == Sha256Digest{} ||
        topology.Passes.GetSize() != schedule.Passes.GetSize() || topology.Passes.IsValid() == false ||
        topology.Resources.IsValid() == false || request.Schedule.Pins.IsValid() == false ||
        schedule.Inventory.ExecutorCount > MAX_GRAPH_EXECUTORS || schedule.Passes.GetSize() > MAX_GRAPH_OPERATIONS ||
        schedule.Order.GetSize() != schedule.Passes.GetSize())
    {
        return false;
    }
    JsonWriter writer({outBytes.GetDataOrNull(), outBytes.GetSize()});
    writer.Raw("{\"configuration\":");
    WriteName(writer, topology.Configuration);
    writer.Raw(",\"digest\":");
    WriteBytes(writer, schedule.Digest.Bytes);
    writer.Raw(",\"identity\":");
    WriteBytes(writer, topology.Identity.Bytes);
    writer.Raw(",\"schedule\":");
    writer.String(schedule.CanOverlap == true ? "concurrent" : "serial");
    WriteTargets(writer, schedule);
    if (report.Selected < report.Trials.GetSize())
    {
        const GraphPlacementTrial& trial = report.Trials[report.Selected];
        writer.Raw(",\"automatic\":{\"trials\":");
        writer.Integer(report.Trials.GetSize());
        writer.Raw(",\"truncated\":");
        writer.Boolean(report.IsTruncated);
        writer.Raw(",\"missing\":");
        writer.Integer(trial.Missing);
        writer.Raw(",\"estimated\":");
        writer.Integer(trial.Estimated);
        writer.Raw(",\"critical_path_ns\":");
        writer.Integer(trial.CriticalPath);
        writer.Raw("}");
    }
    writer.Raw(",\"order\":[");
    for (usize index = 0; index < schedule.Order.GetSize(); ++index)
    {
        if (index != 0)
        {
            writer.Raw(",");
        }
        writer.Integer(schedule.Order[index]);
    }
    writer.Raw("],\"passes\":[");
    for (usize index = 0; index < schedule.Passes.GetSize(); ++index)
    {
        const GraphPassIdentity& pass = topology.Passes[index];
        const GraphScheduledPass& assignment = schedule.Passes[index];
        if (pass.Name.IsValid() == false || pass.Group.IsValid() == false ||
            assignment.Owner >= schedule.Inventory.ExecutorCount)
        {
            return false;
        }
        if (index != 0)
        {
            writer.Raw(",");
        }
        writer.Raw("{\"pass\":");
        WriteName(writer, pass.Name);
        writer.Raw(",\"owner\":");
        writer.Integer(assignment.Owner);
        writer.Raw(",\"reason\":");
        writer.String(GetReason(request, pass));
        writer.Raw(",\"group\":");
        WriteName(writer, pass.Group);
        writer.Raw(",\"waits\":[");
        bool hasPredecessor = false;
        for (usize prior = 0; prior < schedule.Passes.GetSize(); ++prior)
        {
            if (assignment.Waits.IsSet(prior) == true)
            {
                if (hasPredecessor == true)
                {
                    writer.Raw(",");
                }
                writer.Integer(prior);
                hasPredecessor = true;
            }
        }
        writer.Raw("]}");
    }
    writer.Raw("],\"copies\":[");
    for (usize index = 0; index < schedule.Copies.GetSize(); ++index)
    {
        const GraphResidentCopy& copy = schedule.Copies[index];
        if (copy.Resource >= topology.Resources.GetSize() || topology.Resources[copy.Resource].Name.IsValid() == false)
        {
            return false;
        }
        if (index != 0)
        {
            writer.Raw(",");
        }
        writer.Raw("{\"resource\":");
        WriteName(writer, topology.Resources[copy.Resource].Name);
        writer.Raw(",\"version\":");
        writer.Integer(copy.Version);
        writer.Raw(",\"owner\":");
        writer.Integer(copy.Owner);
        writer.Raw(",\"route\":");
        writer.String(GetRouteName(copy.Route));
        if (copy.Source != GRAPH_ABSENT)
        {
            writer.Raw(",\"source\":");
            writer.Integer(copy.Source);
        }
        writer.Raw(",\"bytes\":");
        writer.Integer(copy.Bytes);
        writer.Raw(",\"logical_bytes\":");
        writer.Integer(copy.LogicalBytes);
        writer.Raw(",\"staging_bytes\":");
        writer.Integer(copy.StagingBytes);
        writer.Raw("}");
    }
    writer.Raw("]}");
    std::span<const uint8> bytes;
    if (writer.Finish(bytes) != parsing::ParseStatus::Ok)
    {
        return false;
    }
    outSize = bytes.size();
    return true;
}
} // namespace ludus::graphics::renderer
