#include <ludus/graphics/renderer/world_preparation.hpp>

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/device.h>
#include <ludus/graphics/rhi/graph.h>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include "internal/external_input.h"

#include <new>

namespace ludus::graphics::renderer
{
namespace
{
using namespace foundation;
namespace data = runtime::world_data;
namespace format = content::render_graph_format;
using Status = rhi::RasterStatus;
using Snapshot = SharedPtr<const data::WorldDataSnapshot>;
constexpr usize PORT_COUNT = WORLD_PREPARATION_READS + 1;
using Streams = StaticArray<data::WorldDataBufferView, WORLD_PREPARATION_READS>;
struct StreamVersion final
{
    uint64 Version = 0;
    rhi::BufferHandle Buffer;
    [[nodiscard]] bool operator==(const StreamVersion&) const noexcept = default;
};
using Versions = StaticArray<StreamVersion, WORLD_PREPARATION_READS>;

bool IsAccepted(Status status) noexcept
{
    return status == Status::Ready || status == Status::Pending;
}

bool HasBinding(const rhi::RasterShaderDescription& shader, uint32 slot, rhi::RasterBindingKind kind) noexcept
{
    for (const rhi::RasterBinding& binding : shader.Bindings)
    {
        if (binding.Binding == slot)
        {
            return binding.Kind == kind && binding.Visibility == rhi::RasterVisibility::Compute && binding.Count == 1 &&
                   binding.HasDynamicOffset == false;
        }
    }
    return false;
}

Status Validate(rhi::DeviceHandle device, const WorldPreparationDescription& plan) noexcept
{
    using Kind = rhi::RasterBindingKind;
    const rhi::RasterShaderDescription& shader = plan.Shader;
    if (plan.IsPersistent == false || plan.Scope != runtime::variables::Scope::Target ||
        plan.When != runtime::variables::Trigger::InputsChanged || plan.Capacity == 0 || shader.WorkgroupSize[0] == 0 ||
        shader.WorkgroupSize[1] != 1 || shader.WorkgroupSize[2] != 1 || shader.Bindings.IsValid() == false ||
        shader.Bindings.GetSize() != PORT_COUNT || plan.Reads[0].Stream == plan.Reads[1].Stream ||
        plan.Reads[0].Binding == plan.Reads[1].Binding ||
        HasBinding(shader, plan.Output.Binding, Kind::StorageReadWrite) == false)
    {
        return Status::InvalidDescription;
    }
    for (const WorldPreparationPort& read : plan.Reads)
    {
        if (read.Stream >= data::MAX_DECLARATIONS || read.Stream == plan.Output.Stream ||
            HasBinding(shader, read.Binding, Kind::StorageRead) == false)
        {
            return Status::InvalidDescription;
        }
    }
    rhi::ComputeCapabilities limits;
    const Status status = rhi::GetComputeCapabilities(device, limits);
    if (status != Status::Ready)
    {
        return status;
    }
    rhi::DeviceInfo info;
    if (rhi::GetDeviceInfo(device, info) != rhi::DeviceStatus::Ready)
    {
        return Status::NotReady;
    }
    const format::ShaderTarget target = internal::GetShaderTarget(info.Startup.SelectedBackend);
    for (const WorldPreparationPort& port : {plan.Reads[0], plan.Reads[1], plan.Output})
    {
        if (port.Key.Target != target || port.Key.Digest == runtime::render_script_staging::WorldRecordKey{}.Digest ||
            port.Stride == 0 || port.Stride % sizeof(uint32) != 0)
        {
            return Status::InvalidDescription;
        }
        if (port.Stride > format::MAX_EXTERNAL_INPUT_STRIDE ||
            plan.Capacity > (format::MAX_RAY_BUFFER_BYTES - sizeof(format::ExternalInputHeader)) / port.Stride ||
            format::GetExternalInputBytes(
            {
                .Stride = static_cast<uint32>(port.Stride),
                .Count = static_cast<uint32>(plan.Capacity),
            }) > limits.MaxStorageRange)
        {
            return Status::CapacityExceeded;
        }
    }
    return (plan.Capacity - 1) / shader.WorkgroupSize[0] < limits.MaxDispatch[0] ? Status::Ready
                                                                                 : Status::CapacityExceeded;
}

/// Never zip equal-sized but differently selected or differently expanded arrays.
bool HaveSameOwners(const data::WorldDataBufferView& left, const data::WorldDataBufferView& right) noexcept
{
    if (left.IsExpanded != right.IsExpanded || left.ActiveCount != right.ActiveCount ||
        left.Members.GetSize() != right.Members.GetSize())
    {
        return false;
    }
    for (usize i = 0; i < left.Members.GetSize(); ++i)
    {
        if (left.Members[i].Key.View() != right.Members[i].Key.View())
        {
            return false;
        }
    }
    if (left.IsExpanded == true)
    {
        for (usize i = 0; i < left.ActiveCount; ++i)
        {
            if (left.Elements[i].Member != right.Elements[i].Member || left.Elements[i].Key != right.Elements[i].Key)
            {
                return false;
            }
        }
    }
    return true;
}
} // namespace

struct WorldPreparation::State final
{
    enum class Phase : uint8
    {
        Storage,
        Bindings,
        Submit,
        Completion,
    };

    rhi::DeviceHandle Device;
    rhi::RasterShaderHandle Shader;
    rhi::BindingLayoutHandle Layout;
    rhi::ComputePipelineHandle Pipeline;
    bool HasPipeline = false;
    StaticArray<WorldPreparationPort, WORLD_PREPARATION_READS> Reads{};
    WorldPreparationPort Output;
    usize Capacity = 0;
    uint32 GroupWidth = 0;
    bool HasReadback = false;
    uint64 Activation = 0;
    uint64 Revision = 0;
    Versions Published{};
    RenderGraphExternalInput Drawable;
    StaticArray<WeakPtr<internal::ExternalInputPublication>, data::DEFAULT_BACKINGS_PER_STREAM> Owners{};
    WorldPreparationCounters Counters;

    Phase Stage = Phase::Storage;
    Snapshot Frozen;
    RenderGraphExternalInput Candidate;
    rhi::BindingSetHandle Bindings;
    rhi::OrderedGraph Graph;
    rhi::SubmissionToken Completion;

    void ReleaseCandidate() noexcept
    {
        static_cast<void>(rhi::DiscardOrderedGraph(Device, Graph));
        static_cast<void>(rhi::Destroy(Device, Bindings));
        Candidate.Reset();
        Frozen.Reset();
        Completion = {};
        Stage = Phase::Storage;
    }

    ~State() noexcept
    {
        ReleaseCandidate();
        static_cast<void>(rhi::Destroy(Device, Pipeline));
        static_cast<void>(rhi::Destroy(Device, Layout));
        static_cast<void>(rhi::Destroy(Device, Shader));
    }

    [[nodiscard]] Status PreparePipeline() noexcept
    {
        if (HasPipeline == false)
        {
            for (Status status : {rhi::GetStatus(Device, Shader), rhi::GetStatus(Device, Layout)})
            {
                if (status != Status::Ready)
                {
                    return status;
                }
            }
            const Status created = rhi::CreateComputePipeline(Device, {Shader, Layout}, Pipeline);
            HasPipeline = IsAccepted(created);
            return created;
        }
        return rhi::GetStatus(Device, Pipeline);
    }

    [[nodiscard]] Status Start(const Snapshot& snapshot, usize count) noexcept
    {
        usize slot = 0;
        while (slot < Owners.GetSize() && Owners[slot].IsExpired() == false)
        {
            ++slot;
        }
        if (slot == Owners.GetSize())
        {
            return Status::CapacityExceeded;
        }
        const RenderGraphExternalInputDescription description
        {
            .Target = Output.Key.Target,
            .LayoutDigest = Output.Key.Digest,
            .Stride = Output.Stride,
            .Capacity = Capacity,
            .Revision = snapshot->GetRevision(),
            .ActiveCount = count,
            .Records = {},
        };
        const Status created = Candidate.create(Device, description, RenderGraphExternalInput::DataSource::Gpu);
        if (IsAccepted(created) == true)
        {
            Frozen = snapshot;
            Owners[slot] = Candidate.mPublication;
            Counters.InitializationBytes += Candidate.mPublication->ByteSize;
        }
        return created;
    }

    [[nodiscard]] Status Bind() noexcept
    {
        StaticArray<rhi::RasterBindingResource, PORT_COUNT> resources{};
        for (usize i = 0; i < Reads.GetSize(); ++i)
        {
            const data::WorldDataBufferView stream = Frozen->GetStream(Reads[i].Stream);
            resources[i] = { .Binding = Reads[i].Binding, .Buffer = stream.Buffer, .Size = stream.ByteSize };
        }
        resources[WORLD_PREPARATION_READS] =
        {
            .Binding = Output.Binding,
            .Buffer = Candidate.mPublication->Buffer,
            .Size = Candidate.mPublication->ByteSize,
        };
        const Status status = rhi::CreateBindingSet(Device, Layout, resources, Bindings);
        if (IsAccepted(status) == true)
        {
            Stage = Phase::Bindings;
        }
        return status;
    }

    [[nodiscard]] Status Compile(uint32 groups) noexcept
    {
        Status status = rhi::CreateOrderedGraph(Device, Graph);
        constexpr rhi::GraphUse READ
        {
            .Access = rhi::GraphAccessMode::StorageRead,
            .Visibility = rhi::RasterVisibility::Compute,
        };
        StaticArray<rhi::GraphUse, PORT_COUNT> uses{{
            READ,
            READ,
            {
                .Access = rhi::GraphAccessMode::StorageReadWrite,
                .Size = Candidate.mPublication->ByteSize,
                .Visibility = rhi::RasterVisibility::Compute,
            },
        }};
        for (usize i = 0; i < Reads.GetSize() && status == Status::Ready; ++i)
        {
            const data::WorldDataBufferView stream = Frozen->GetStream(Reads[i].Stream);
            uses[i].Size = stream.ByteSize;
            status = rhi::ImportGraphBuffer(Device, Graph, stream.Buffer, uses[i].Resource);
        }
        rhi::GraphVersion initial;
        rhi::GraphUse& write = uses[WORLD_PREPARATION_READS];
        if (status == Status::Ready)
        {
            status = rhi::ImportGraphBuffer(Device, Graph, Candidate.mPublication->Buffer, initial);
        }
        if (status == Status::Ready)
        {
            status = rhi::NextGraphVersion(Device, Graph, initial, write.Resource);
        }
        if (status == Status::Ready)
        {
            const rhi::ComputeDispatch dispatch{Pipeline, Bindings, {groups, 1, 1}};
            rhi::GraphPassDescription pass;
            pass.Name = "Prepare World Data";
            pass.Uses = uses.GetData();
            pass.UseCount = uses.GetSize();
            pass.Dispatch = &dispatch;
            status = rhi::AddGraphPass(Device, Graph, pass);
        }
        if (status == Status::Ready)
        {
            status = rhi::AddGraphRoot(Device, Graph, write.Resource, rhi::GraphRoot::Export);
        }
        if (status == Status::Ready && HasReadback == true)
        {
            status = rhi::AddGraphRoot(Device, Graph, write.Resource, rhi::GraphRoot::Readback);
        }
        if (status == Status::Ready)
        {
            rhi::GraphReport report;
            status = rhi::CompileOrderedGraph(Device, Graph, report);
        }
        return status;
    }

    [[nodiscard]] Status Advance(rhi::SurfaceHandle surface) noexcept
    {
        const usize count = Candidate.GetActiveCount();
        if (Stage == Phase::Storage)
        {
            Status status = Candidate.GetStatus();
            if (status != Status::Ready || count == 0)
            {
                return status;
            }
            status = Bind();
            if (status != Status::Ready)
            {
                return status;
            }
        }
        const uint32 groups = static_cast<uint32>((count - 1) / GroupWidth + 1);
        if (Stage == Phase::Bindings)
        {
            Status status = rhi::GetStatus(Device, Bindings);
            if (status != Status::Ready)
            {
                return status;
            }
            status = Compile(groups);
            if (status != Status::Ready)
            {
                static_cast<void>(rhi::DiscardOrderedGraph(Device, Graph));
                return status;
            }
            Stage = Phase::Submit;
        }
        if (Stage == Phase::Submit)
        {
            const Status status = rhi::ExecuteOrderedGraph(Device, surface, Graph, Completion);
            if (status != Status::Ready)
            {
                return status;
            }
            ++Counters.Dispatches;
            Counters.Workgroups += groups;
            Stage = Phase::Completion;
            return Status::Pending;
        }
        return rhi::GetStatus(Device, Completion);
    }

    [[nodiscard]] Status Finish(rhi::SurfaceHandle surface) noexcept
    {
        const Status status = Advance(surface);
        if (status == Status::Pending || status == Status::NotReady)
        {
            return status;
        }
        if (status == Status::Ready)
        {
            Revision = Frozen->GetRevision();
            for (usize i = 0; i < Reads.GetSize(); ++i)
            {
                const data::WorldDataBufferView stream = Frozen->GetStream(Reads[i].Stream);
                Published[i] = {stream.Version, stream.Buffer};
            }
            Drawable = Move(Candidate);
        }
        ReleaseCandidate();
        return status;
    }
};

WorldPreparation::WorldPreparation() noexcept = default;
WorldPreparation::~WorldPreparation() noexcept = default;

Status WorldPreparation::Initialize(rhi::DeviceHandle device, const WorldPreparationDescription& description) noexcept
{
    if (mState.Get() != nullptr)
    {
        return Status::InvalidState;
    }
    Status status = Validate(device, description);
    if (status != Status::Ready)
    {
        return status;
    }
    core::UniquePtr<State> state;
    state.Reset(new (std::nothrow) State);
    if (state.Get() == nullptr)
    {
        return Status::OutOfMemory;
    }
    state->Device = device;
    state->Reads = description.Reads;
    state->Output = description.Output;
    state->Capacity = description.Capacity;
    state->GroupWidth = description.Shader.WorkgroupSize[0];
    state->HasReadback = description.HasReadback;
    status = rhi::CreateRasterShader(device, description.Shader, state->Shader);
    if (IsAccepted(status) == true)
    {
        status = rhi::CreateBindingLayout(device, description.Shader.Bindings, state->Layout);
    }
    if (IsAccepted(status) == false)
    {
        return status;
    }
    mState = Move(state);
    return Status::Ready;
}

Status WorldPreparation::Prepare(rhi::SurfaceHandle surface, const Snapshot& snapshot) noexcept
{
    if (mState.Get() == nullptr)
    {
        return Status::InvalidState;
    }
    State& state = *mState;
    if (snapshot.Get() == nullptr || snapshot->GetRevision() == 0 || snapshot->GetRevision() < state.Revision ||
        state.Output.Stream < snapshot->GetStreamCount() ||
        (state.Frozen.Get() != nullptr && snapshot->GetRevision() < state.Frozen->GetRevision()))
    {
        return Status::InvalidDescription;
    }
    Streams streams{};
    Versions versions{};
    for (usize i = 0; i < state.Reads.GetSize(); ++i)
    {
        const WorldPreparationPort& read = state.Reads[i];
        streams[i] = snapshot->GetStream(read.Stream);
        const data::WorldDataBufferView& stream = streams[i];
        if (stream.Version == 0 || stream.Activation == 0 || stream.Activation != streams[0].Activation ||
            (state.Activation != 0 && stream.Activation != state.Activation) || stream.LayoutKey != read.Key ||
            stream.Capacity != state.Capacity || stream.Stride != read.Stride)
        {
            return Status::InvalidDescription;
        }
        versions[i] = {stream.Version, stream.Buffer};
    }
    if (state.Frozen.Get() != nullptr)
    {
        const Status status = state.Finish(surface);
        if (status != Status::Ready)
        {
            return status;
        }
    }
    for (usize i = 0; i < versions.GetSize(); ++i)
    {
        const StreamVersion& previous = state.Published[i];
        if (versions[i].Version < previous.Version ||
            (versions[i].Version == previous.Version && versions[i].Buffer != previous.Buffer))
        {
            return Status::InvalidDescription;
        }
    }
    if (versions == state.Published)
    {
        state.Revision = snapshot->GetRevision();
        return Status::Ready;
    }
    if (snapshot->GetRevision() == state.Revision || HaveSameOwners(streams[0], streams[1]) == false)
    {
        return Status::InvalidDescription;
    }
    const Status ready = state.PreparePipeline();
    if (ready != Status::Ready)
    {
        return ready;
    }
    const Status created = state.Start(snapshot, streams[0].ActiveCount);
    if (IsAccepted(created) == true)
    {
        state.Activation = streams[0].Activation;
    }
    return created == Status::Ready ? state.Finish(surface) : created;
}

RenderGraphExternalInput WorldPreparation::GetPublication() const noexcept
{
    return mState.Get() == nullptr ? RenderGraphExternalInput{} : mState->Drawable;
}

uint64 WorldPreparation::GetWorldRevision() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->Revision;
}

Status WorldPreparation::RequestReadback(rhi::ReadbackTicket& outTicket) noexcept
{
    if (mState.Get() == nullptr || mState->HasReadback == false || mState->Drawable.GetActiveCount() == 0)
    {
        return Status::InvalidState;
    }
    const usize bytes = mState->Drawable.GetActiveCount() * mState->Output.Stride;
    const Status status = rhi::RequestBufferReadback(mState->Device,
                                                     mState->Drawable.mPublication->Buffer,
                                                     sizeof(format::ExternalInputHeader),
                                                     bytes,
                                                     outTicket);
    if (status == Status::Pending)
    {
        mState->Counters.ReadbackBytes += bytes;
    }
    return status;
}

WorldPreparationCounters WorldPreparation::GetCounters() const noexcept
{
    return mState.Get() == nullptr ? WorldPreparationCounters{} : mState->Counters;
}
} // namespace ludus::graphics::renderer
