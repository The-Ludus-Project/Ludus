#include "internal/cpu_geometry.hpp"

#include <ludus/content/render_graph_format/scene_data.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/cpu_graph.hpp>

#include <new>

namespace ludus::graphics::renderer
{
using namespace foundation;
using namespace render_graph_cpu;
namespace format = content::render_graph_format;
namespace
{
struct Slot final
{
    CpuResource Resource{};
    CpuTextureDescription Texture{};
    uint32 Initial = CPU_NO_VERSION;
    uint32 Committed = CPU_NO_VERSION;
    uint32 Pending = CPU_NO_VERSION;
    uint32 Latest = CPU_NO_VERSION;
    bool IsPersistent = false;
    bool IsExported = false;
    bool IsWritten = false;

    [[nodiscard]] CpuGraphStatus
    Create(CpuResourceStore& inoutStore, const CpuGraphResource& description, usize budget) noexcept
    {
        IsPersistent = description.BufferBytes != 0;
        IsExported = description.IsExported == true || IsPersistent == true;
        Texture = description.Texture;
        if (description.Initial.IsValid() == false || description.BufferBytes > budget)
        {
            return CpuGraphStatus::InvalidArgument;
        }
        CpuGraphStatus status = IsPersistent == true ? inoutStore.CreateBuffer(description.BufferBytes, Resource)
                                                     : inoutStore.CreateTexture(Texture, Resource);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
        Array<uint8> zeros;
        BorrowedView<const uint8> initial = description.Initial;
        if (IsPersistent == true && initial.IsEmpty() == true)
        {
            if (zeros.TryResize(description.BufferBytes) == false)
            {
                return CpuGraphStatus::OutOfMemory;
            }
            initial = {zeros.GetData(), zeros.GetSize()};
        }
        if (initial.IsEmpty() == false)
        {
            CpuResourceVersion version;
            status = inoutStore.Write(Resource, initial, version);
            Initial = version.Version;
        }
        return status;
    }

    [[nodiscard]] uint32 Write() noexcept
    {
        IsWritten = true;
        Pending = ++Latest;
        return Pending;
    }
};

struct Operation final
{
    CpuGraphOperation Description;
    Array<CpuGraphBinding> Inputs;
    Array<CpuRayBinding> Bindings;
    CpuRayPass Ray;
    CpuRasterPass Raster;
    CpuColorAttachment Color;
    Array<CpuRasterDraw> Draws;
    CpuColorResolve Resolve;

    [[nodiscard]] CpuGraphStatus EncodeRaster(Array<Slot>& inoutSlots, CpuPass& outPass) noexcept
    {
        Slot& depth = inoutSlots[Description.Depth];
        Raster.Depth.Resource = depth.Resource;
        Raster.Depth.ReadVersion = Description.ShouldLoadDepth == true ? depth.Pending : CPU_NO_VERSION;
        if (Description.ShouldLoadDepth == true && depth.Pending == CPU_NO_VERSION)
        {
            return CpuGraphStatus::InvalidVersion;
        }
        Raster.Depth.WriteVersion = depth.Write();
        if (Description.Color != CPU_NO_INDEX)
        {
            Slot& color = inoutSlots[Description.Color];
            Color.Resource = color.Resource;
            Color.ReadVersion = Description.ShouldLoadColor == true ? color.Pending : CPU_NO_VERSION;
            if (Description.ShouldLoadColor == true && color.Pending == CPU_NO_VERSION)
            {
                return CpuGraphStatus::InvalidVersion;
            }
            Color.WriteVersion = color.Write();
            Raster.ColorOrNull = &Color;
        }
        outPass = { .RasterOrNull = &Raster };
        return CpuGraphStatus::Success;
    }

    [[nodiscard]] CpuGraphStatus EncodeRay(Array<Slot>& inoutSlots, bool shouldReset, CpuPass& outPass) noexcept
    {
        for (usize index = 0; index < Inputs.GetSize(); ++index)
        {
            const CpuGraphBinding& input = Inputs[index];
            Slot& slot = inoutSlots[input.Resource];
            if (slot.Pending == CPU_NO_VERSION)
            {
                return CpuGraphStatus::InvalidVersion;
            }
            Bindings[index] = {input.NameOrNull,
                               {
                                   .Resource = slot.Resource,
                                   .ReadVersion = slot.Pending,
                                   .WriteVersion = input.IsWritable == true ? slot.Write() : CPU_NO_VERSION,
                               }};
        }
        return Ray.Encode({Bindings.GetData(), Bindings.GetSize()}, outPass, shouldReset);
    }
};
} // namespace

struct CpuRenderGraph::State final
{
    CpuResourceStore Store;
    CpuGraphExecutor Executor;
    // Passes with the same Scene connections share a frozen projection, including its visibility table.
    static constexpr usize SCENE_SELECTION_COUNT = format::SCENE_DATA_ALL + 1;
    StaticArray<CpuRayScene, SCENE_SELECTION_COUNT> Scenes;
    internal::CpuGeometry Geometry;
    Array<Slot> Slots;
    Array<core::UniquePtr<Operation>> Operations;
    Array<CpuPass> Passes;
    Array<CpuResourceVersion> Exports;
    uint64 Frames = 0;
    StaticArray<bool, SCENE_SELECTION_COUNT> HasVisibility{};

    [[nodiscard]] CpuGraphStatus Add(const RenderGraphSceneDescription& scene,
                                     const ViewDescription& camera,
                                     const CpuGraphOperation& description,
                                     usize budget) noexcept
    {
        if (description.Bindings.IsValid() == false ||
            description.Bindings.GetSize() > content::render_graph_format::MAX_CPU_BINDINGS ||
            (description.Color != CPU_NO_INDEX &&
             (description.Color >= Slots.GetSize() || Slots[description.Color].IsPersistent == true)))
        {
            return CpuGraphStatus::InvalidArgument;
        }
        Operation* allocationOrNull = new (std::nothrow) Operation;
        core::UniquePtr<Operation> candidate{allocationOrNull};
        if (candidate.Get() == nullptr || Operations.TryAdd(Move(candidate)) == false)
        {
            return CpuGraphStatus::OutOfMemory;
        }
        Operation& operation = *Operations[Operations.GetSize() - 1];
        operation.Description = description;
        operation.Description.Bindings = {};
        if (description.ComputeOrNull == nullptr)
        {
            if (description.VertexOrNull == nullptr || description.FragmentOrNull == nullptr ||
                description.Depth >= Slots.GetSize() || Slots[description.Depth].IsPersistent == true ||
                description.Bindings.IsEmpty() == false)
            {
                return CpuGraphStatus::InvalidArgument;
            }
            if (Geometry.Items.IsEmpty() == true)
            {
                const CpuGraphStatus status = Geometry.Prepare(Store, scene, camera, budget);
                if (status != CpuGraphStatus::Success)
                {
                    return status;
                }
            }
            const CpuGraphStatus status = Geometry.MakeDraws(scene, description, operation.Draws);
            const CpuTextureDescription& depth = Slots[description.Depth].Texture;
            operation.Raster.Viewport = { .Width = depth.Width, .Height = depth.Height };
            operation.Raster.Draws = {operation.Draws.GetData(), operation.Draws.GetSize()};
            return status;
        }
        if (description.VertexOrNull != nullptr || description.FragmentOrNull != nullptr ||
            description.Depth != CPU_NO_INDEX ||
            (description.Color == CPU_NO_INDEX) != (description.Launch.WorkItemCount != 0))
        {
            return CpuGraphStatus::InvalidArgument;
        }
        CpuRayScene& selected = Scenes[description.SceneData];
        if (selected.IsPublished() == false)
        {
            RenderGraphSceneDescription projection = scene;
            projection.SceneData = description.SceneData;
            const rhi::RasterStatus prepared =
                selected.Prepare(projection, budget, HasVisibility[description.SceneData]);
            if (prepared != rhi::RasterStatus::Ready)
            {
                return prepared == rhi::RasterStatus::CapacityExceeded ? CpuGraphStatus::BudgetExceeded
                                                                       : CpuGraphStatus::InvalidArgument;
            }
            const CpuGraphStatus status = selected.Publish(Store);
            if (status != CpuGraphStatus::Success)
            {
                return status;
            }
        }
        CpuRayPassDescription launch = description.Launch;
        if (description.Color != CPU_NO_INDEX)
        {
            const CpuTextureDescription& texture = Slots[description.Color].Texture;
            launch.Camera = camera;
            launch.Width = texture.Width;
            launch.Height = texture.Height;
        }
        for (const CpuGraphBinding& binding : description.Bindings)
        {
            if (binding.Resource >= Slots.GetSize() || binding.NameOrNull == nullptr ||
                (binding.IsWritable == true && Slots[binding.Resource].IsPersistent == false))
            {
                return CpuGraphStatus::InvalidBinding;
            }
            if (operation.Inputs.TryAdd(binding) == false)
            {
                return CpuGraphStatus::OutOfMemory;
            }
        }
        if (operation.Bindings.TryResize(operation.Inputs.GetSize()) == false)
        {
            return CpuGraphStatus::OutOfMemory;
        }
        return operation.Ray.Initialize(Store, selected, *description.ComputeOrNull, launch);
    }

    [[nodiscard]] CpuGraphStatus Encode(bool shouldReset) noexcept
    {
        Passes.Clear();
        Exports.Clear();
        for (Slot& slot : Slots)
        {
            slot.Latest = Store.GetLatestVersion(slot.Resource);
            slot.Pending = slot.IsPersistent == true && shouldReset == false && slot.Committed != CPU_NO_VERSION
                               ? slot.Committed
                               : slot.Initial;
            slot.IsWritten = false;
        }
        for (const core::UniquePtr<Operation>& owner : Operations)
        {
            Operation& operation = *owner;
            CpuPass pass;
            const bool isRay = operation.Description.ComputeOrNull != nullptr;
            const CpuGraphStatus status =
                isRay == true ? operation.EncodeRay(Slots, shouldReset, pass) : operation.EncodeRaster(Slots, pass);
            if (status != CpuGraphStatus::Success)
            {
                return status;
            }
            if (Passes.TryAdd(pass) == false)
            {
                return CpuGraphStatus::OutOfMemory;
            }
            if (isRay == true)
            {
                if (operation.Ray.GetOutputs().IsEmpty() == true)
                {
                    return CpuGraphStatus::InvalidBinding;
                }
                for (const CpuResourceVersion& version : operation.Ray.GetOutputs())
                {
                    if (Exports.TryAdd(version) == false)
                    {
                        return CpuGraphStatus::OutOfMemory;
                    }
                }
                if (operation.Description.Color != CPU_NO_INDEX)
                {
                    Slot& color = Slots[operation.Description.Color];
                    operation.Resolve = {operation.Ray.GetEncodedColors(), {color.Resource, color.Write()}};
                    if (Passes.TryAdd(CpuPass{ .ResolveOrNull = &operation.Resolve }) == false)
                    {
                        return CpuGraphStatus::OutOfMemory;
                    }
                }
            }
        }
        for (const Slot& slot : Slots)
        {
            if (slot.IsExported == true)
            {
                if (slot.Pending == CPU_NO_VERSION)
                {
                    return CpuGraphStatus::InvalidVersion;
                }
                if (slot.IsWritten == true && Exports.TryAdd({slot.Resource, slot.Pending}) == false)
                {
                    return CpuGraphStatus::OutOfMemory;
                }
            }
        }
        return CpuGraphStatus::Success;
    }

    void Commit(bool shouldReset) noexcept
    {
        // All ray outputs are exports of this one successful plan. No fallible work remains.
        for (const core::UniquePtr<Operation>& operation : Operations)
        {
            if (operation->Description.ComputeOrNull != nullptr)
            {
                LUDUS_REQUIRE(operation->Ray.Commit() == CpuGraphStatus::Success);
            }
        }
        for (Slot& slot : Slots)
        {
            if (slot.IsExported == true)
            {
                if (slot.Committed != CPU_NO_VERSION && slot.Committed != slot.Initial &&
                    slot.Committed != slot.Pending)
                {
                    LUDUS_REQUIRE(Store.Release({slot.Resource, slot.Committed}) == CpuGraphStatus::Success);
                }
                slot.Committed = slot.Pending;
            }
        }
        Frames = shouldReset == true ? 1 : Frames + 1;
    }
};

CpuRenderGraph::CpuRenderGraph() noexcept = default;
CpuRenderGraph::~CpuRenderGraph() noexcept = default;

CpuGraphStatus CpuRenderGraph::Prepare(const RenderGraphSceneDescription& scene,
                                       const ViewDescription& camera,
                                       BorrowedView<const CpuGraphResource> resources,
                                       BorrowedView<const CpuGraphOperation> operations,
                                       const CpuResourceStoreLimits& limits) noexcept
{
    if (resources.IsValid() == false || operations.IsValid() == false || operations.IsEmpty() == true ||
        resources.GetSize() > limits.MaxResources || operations.GetSize() > MAX_CPU_PASSES)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    State* allocationOrNull = new (std::nothrow) State;
    core::UniquePtr<State> candidate{allocationOrNull};
    if (candidate.Get() == nullptr)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    CpuGraphStatus status = candidate->Store.Initialize(limits);
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    status = candidate->Executor.Initialize({ .MaxPasses = MAX_CPU_PASSES });
    if (status != CpuGraphStatus::Success)
    {
        return status;
    }
    if (candidate->Slots.TryResize(resources.GetSize()) == false)
    {
        return CpuGraphStatus::OutOfMemory;
    }
    for (usize index = 0; index < resources.GetSize(); ++index)
    {
        status = candidate->Slots[index].Create(candidate->Store, resources[index], limits.MaxBytes);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    for (const CpuGraphOperation& operation : operations)
    {
        if (operation.ComputeOrNull == nullptr)
        {
            continue;
        }
        if ((operation.SceneData & ~format::SCENE_DATA_ALL) != 0 ||
            (operation.SceneData & format::SCENE_DATA_GEOMETRY) == 0 ||
            (operation.SceneData & scene.SceneData) != operation.SceneData)
        {
            return CpuGraphStatus::InvalidArgument;
        }
        uint32 parameter = 0;
        if (operation.ComputeOrNull->FindParameter("GraphVisibility", parameter) == true)
        {
            candidate->HasVisibility[operation.SceneData] = true;
        }
    }
    for (const CpuGraphOperation& operation : operations)
    {
        status = candidate->Add(scene, camera, operation, limits.MaxBytes);
        if (status != CpuGraphStatus::Success)
        {
            return status;
        }
    }
    status = candidate->Encode(false);
    if (status == CpuGraphStatus::Success)
    {
        CpuExecutionReport report;
        status =
            candidate->Executor.Validate(candidate->Store,
                                         {
                                             .Passes = {candidate->Passes.GetData(), candidate->Passes.GetSize()},
                                             .Exports = {candidate->Exports.GetData(), candidate->Exports.GetSize()},
                                         },
                                         report);
    }
    if (status == CpuGraphStatus::Success)
    {
        mState.Swap(candidate);
    }
    return status;
}

CpuGraphStatus CpuRenderGraph::Execute(const CpuGraphFrame& frame, CpuExecutionReport& outReport) noexcept
{
    outReport = {};
    if (mState.Get() == nullptr)
    {
        return CpuGraphStatus::NotInitialized;
    }
    State& state = *mState;
    CpuGraphStatus status = state.Encode(frame.ShouldReset);
    if (status == CpuGraphStatus::Success)
    {
        status = state.Executor.Execute(state.Store,
                                        {
                                            .Passes = {state.Passes.GetData(), state.Passes.GetSize()},
                                            .Exports = {state.Exports.GetData(), state.Exports.GetSize()},
                                            .JobSystemOrNull = frame.JobSystemOrNull,
                                            .Cancellation = frame.Cancellation,
                                            .Progress = frame.Progress,
                                        },
                                        outReport);
    }
    if (status == CpuGraphStatus::Success)
    {
        state.Commit(frame.ShouldReset);
    }
    return status;
}

CpuGraphStatus CpuRenderGraph::ReadOutput(uint32 resource, BorrowedView<uint8> outBytes) const noexcept
{
    if (mState.Get() == nullptr || mState->Frames == 0)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (resource >= mState->Slots.GetSize() || mState->Slots[resource].IsExported == false)
    {
        return CpuGraphStatus::InvalidResource;
    }
    const Slot& slot = mState->Slots[resource];
    return mState->Store.Read({slot.Resource, slot.Committed}, outBytes);
}

CpuGraphStatus CpuRenderGraph::ReadAccumulation(uint32 operation, BorrowedView<uint8> outBytes) const noexcept
{
    if (mState.Get() == nullptr || mState->Frames == 0)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (operation >= mState->Operations.GetSize() ||
        mState->Operations[operation]->Description.ComputeOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    return mState->Store.Read(mState->Operations[operation]->Ray.GetAccumulation(), outBytes);
}

CpuGraphStatus CpuRenderGraph::ReadFailures(uint32 operation, RenderGraphRayFailures& outFailures) const noexcept
{
    if (mState.Get() == nullptr || mState->Frames == 0)
    {
        return CpuGraphStatus::NotInitialized;
    }
    if (operation >= mState->Operations.GetSize() ||
        mState->Operations[operation]->Description.ComputeOrNull == nullptr)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    return mState->Operations[operation]->Ray.ReadFailures(outFailures);
}

uint64 CpuRenderGraph::GetFrameCount() const noexcept
{
    return mState.Get() == nullptr ? 0 : mState->Frames;
}

CpuResourceStoreSnapshot CpuRenderGraph::GetStorage() const noexcept
{
    return mState.Get() == nullptr ? CpuResourceStoreSnapshot{} : mState->Store.GetSnapshot();
}
} // namespace ludus::graphics::renderer
