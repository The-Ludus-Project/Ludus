// Live DDGI probes (src/dynamic_diffuse.cpp) against RT1 and a static probe bake while a door moves between held
// poses. Issue 2386; results and limits: docs/development/render-graph-authoring.md, "Measured limits of the live
// probe field".
#include "../src/internal/dynamic_diffuse.h"
#include "compute_buffer_probe.h"
#include "dynamic_diffuse_lookup.h"
#include "dynamic_diffuse_lookup_slots.h"
#include "two_room_fixture.h"

#include <ludus/foundation/base/config.h>
#include <ludus/foundation/base/pointer.hpp>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/sort.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/rhi/gpu_scope.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/ray.h>

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <string>
#include <string_view>

namespace
{
using namespace ludus::foundation;
namespace rr = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace rt = ludus::renderer_tests;
namespace slots = ludus::shaders::dynamic_diffuse_lookup::slots;
using rt::DoorPose;
using Status = rhi::RasterStatus;
using Receivers = StaticArray<rt::RoomReceiver, rt::RECEIVER_COUNT>;
using Field = core::UniquePtr<rr::internal::DynamicDiffuse>;
using rr::internal::ProbeRefresh;

constexpr uint64 ROOM_SOURCE_ID = 2;

struct ProbeDevice final
{
    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
};

/// Start a headless device. Returns false where the host has no adapter.
bool StartDevice(bool shouldPreferRayQueries, ProbeDevice& outDevice, bool shouldEnableGpuTiming = false)
{
    rhi::Shutdown();
    rhi::DeviceDescription description;
    description.Required.PortableRaster = true;
    description.Required.Compute = true;
    description.Preferred.RayQueries = shouldPreferRayQueries;
    description.EnableGpuTiming = shouldEnableGpuTiming;
    const rhi::DeviceStatus started =
        rhi::CreateDevice({},
                          { .Width = rt::HEADLESS_EXTENT_PIXELS, .Height = rt::HEADLESS_EXTENT_PIXELS },
                          description,
                          outDevice.Device,
                          outDevice.Surface);
#if defined(LUDUS_TEST_METAL)
    if (started != rhi::DeviceStatus::Ready && rhi::GetStartup().Error == rhi::StartupError::AdapterUnavailable)
    {
        return false;
    }
#endif
    REQUIRE(started == rhi::DeviceStatus::Ready);
    return true;
}

bool HasInlineRayQueries(rhi::DeviceHandle device)
{
    rhi::RayCapabilities capabilities;
    return rhi::GetRayCapabilities(device, capabilities) == Status::Ready && capabilities.InlineQueries == true;
}

/// One scene revision: the rooms at a door pose, and how its field refreshes.
struct Revision final
{
    DoorPose Pose = DoorPose::Open;
    ProbeRefresh Refresh = ProbeRefresh::WholeField;
    /// Offset of both rooms. It moves the probe grid, but not the light.
    math::Vector3 RoomOffsetWorld{};
};

Status PrepareField(rhi::DeviceHandle device,
                    const Revision& revision,
                    const rr::internal::DynamicDiffuse* previousOrNull,
                    rr::internal::DynamicDiffuse& outField)
{
    rt::TwoRoomGeometry geometry;
    rt::BuildTwoRooms(revision.Pose, geometry);
    rr::RenderGraphMesh mesh;
    mesh.Geometry = {geometry.PositionsWorld.GetData(),
                     geometry.PositionsWorld.GetSize(),
                     geometry.Indices.GetData(),
                     geometry.Indices.GetSize()};
    const uint32 materialBinding = 0;
    mesh.MaterialBindings = {&materialBinding, 1};
    rr::RenderGraphItem item;
    item.SourceId = ROOM_SOURCE_ID;
    item.MeshToWorld.Translation = revision.RoomOffsetWorld;
    rr::SceneShaderMaterial material;
    material.BaseColor = {rt::SURFACE_ALBEDO, rt::SURFACE_ALBEDO, rt::SURFACE_ALBEDO};
    const rr::DirectLight light = rt::MakeTwoRoomLight();
    rr::RenderGraphSceneDescription scene{ .Meshes = {&mesh, 1}, .Items = {&item, 1} };
    scene.Inputs.Materials = {&material, 1};
    scene.Inputs.Lights = {&light, 1};
    scene.HasMaterialInterface = true;
    return outField.Prepare(device, scene, revision.Refresh, previousOrNull);
}

/// Prepare a revision's field and wait until only its refresh remains. The caller decides whether to commit it.
Field MakeCandidate(const ProbeDevice& device,
                    const Revision& revision,
                    const rr::internal::DynamicDiffuse* previousOrNull = nullptr)
{
    rr::internal::DynamicDiffuse* allocation = new rr::internal::DynamicDiffuse;
    Field candidate{allocation};
    REQUIRE(rt::IsAccepted(PrepareField(device.Device, revision, previousOrNull, *candidate)) == true);
    REQUIRE(rt::WaitForGpu(
                [&] {
                    REQUIRE(rhi::PollLifetime(device.Device) == Status::Ready);
                    return candidate->Poll();
                },
                Status::Pending) == Status::Ready);
    return candidate;
}

/// Replace the committed field with a ready revision, as the render graph does between frames.
void CommitRevision(const ProbeDevice& device, const Revision& revision, Field& inoutCommitted)
{
    Field candidate = MakeCandidate(device, revision, inoutCommitted.Get());
    REQUIRE(candidate->TakeField(*inoutCommitted) == Status::Ready);
    inoutCommitted = core::Move(candidate);
}

/// Encode one frame of the committed field, as the render graph does before it composites the field.
void DrawField(const ProbeDevice& device, rr::internal::DynamicDiffuse& inoutField)
{
    REQUIRE(inoutField.PrepareFrame() == Status::Ready);
    const rhi::FrameTarget target{rt::HEADLESS_EXTENT_PIXELS, rt::HEADLESS_EXTENT_PIXELS, 0, 0, 0, 1};
    REQUIRE(rhi::SetFrameTarget(device.Device, device.Surface, target) == rhi::DeviceStatus::Ready);
    REQUIRE(rhi::BeginFrame(device.Device, device.Surface) == rhi::DeviceStatus::Ready);
    REQUIRE(inoutField.Encode(device.Surface) == Status::Ready);
    rhi::SubmissionToken completion;
    REQUIRE(rhi::EndFrame(device.Device, completion) == Status::Ready);
    rt::WaitUntilReady(device.Device, completion);
}

void ReadBuffer(rhi::DeviceHandle device, rhi::BufferHandle buffer, uint8* outBytes, usize byteCount)
{
    // The device's default readback ring.
    constexpr usize TRANSFER_BYTES = usize{256} * 1024;
    for (usize offset = 0; offset < byteCount; offset += TRANSFER_BYTES)
    {
        const usize count = math::Min(TRANSFER_BYTES, byteCount - offset);
        rhi::ReadbackTicket ticket;
        REQUIRE(rt::IsAccepted(rhi::RequestBufferReadback(device, buffer, offset, count, ticket)) == true);
        rt::WaitUntilReady(device, ticket);
        REQUIRE(rhi::CopyReadback(device, ticket, outBytes + offset, count) == Status::Ready);
        REQUIRE(rhi::Release(device, ticket) == Status::Ready);
    }
}

Array<uint8> ReadFieldBytes(rhi::DeviceHandle device, const rr::internal::DynamicDiffuse& field)
{
    Array<uint8> bytes;
    REQUIRE(bytes.TryResize(field.GetField().Size) == true);
    ReadBuffer(device, field.GetField().Buffer, bytes.GetData(), bytes.GetSize());
    return bytes;
}

bool AreBytesEqual(const Array<uint8>& left, const Array<uint8>& right)
{
    return left.GetSize() == right.GetSize() && std::memcmp(left.GetData(), right.GetData(), left.GetSize()) == 0;
}

/// Layout of one receiver in dynamic_diffuse_lookup.lusl.
struct LookupRecord final
{
    math::Vector4 PositionWorld;
    math::Vector4 NormalWorld;
    math::Vector4 Weighted;
    math::Vector4 Unweighted;
};
using LookupRecords = StaticArray<LookupRecord, rt::RECEIVER_COUNT>;

/// Radiance that the two lookups return from the same probes.
struct FieldLookup final
{
    rt::ReceiverRadiances Weighted{};
    rt::ReceiverRadiances Unweighted{};
};

/// Evaluates the renderer's lookup shader at the receivers.
class FieldReader final
{
public:
    explicit FieldReader(const ProbeDevice& device) : mDevice(device)
    {
        const rhi::RasterShaderDescription shader = ludus::shaders::dynamic_diffuse_lookup::Compute();
        rhi::RasterShaderHandle shaderHandle;
        REQUIRE(rt::IsAccepted(rhi::CreateRasterShader(device.Device, shader, shaderHandle)) == true);
        REQUIRE(rt::IsAccepted(rhi::CreateBindingLayout(device.Device, shader.Bindings, mLayout)) == true);
        rt::WaitUntilReady(device.Device, shaderHandle);
        rt::WaitUntilReady(device.Device, mLayout);
        REQUIRE(rt::IsAccepted(rhi::CreateComputePipeline(device.Device,
                                                          { .Shader = shaderHandle, .Layout = mLayout },
                                                          mPipeline)) == true);
        rt::WaitUntilReady(device.Device, mPipeline);
    }
    FieldLookup Read(const rr::internal::DynamicDiffuse& field, const Receivers& receivers) const
    {
        const rhi::DeviceHandle device = mDevice.Device;
        LookupRecords records{};
        for (usize i = 0; i < records.GetSize(); ++i)
        {
            const math::Vector3 positionWorld = receivers[i].PositionWorld;
            const math::Vector3 normalWorld = receivers[i].NormalWorld;
            records[i].PositionWorld = {positionWorld.X, positionWorld.Y, positionWorld.Z, 0};
            records[i].NormalWorld = {normalWorld.X, normalWorld.Y, normalWorld.Z, 0};
        }
        constexpr usize RECORD_BYTES = sizeof(LookupRecords);
        rhi::BufferHandle buffer;
        REQUIRE(rt::IsAccepted(rhi::CreateBuffer(device,
                                                 { .Role = rhi::BufferRole::Storage, .Size = RECORD_BYTES },
                                                 {reinterpret_cast<const uint8*>(records.GetData()), RECORD_BYTES},
                                                 buffer)) == true);
        rt::WaitUntilReady(device, buffer);
        rhi::RasterBindingResource probes = field.GetField();
        probes.Binding = slots::GI_DYNAMIC_PROBES;
        const StaticArray<rhi::RasterBindingResource, 2> resources{{probes,
                                                                    rhi::RasterBindingResource
                                                                    {
                                                                        .Binding = slots::RECEIVERS,
                                                                        .Buffer = buffer,
                                                                        .Size = RECORD_BYTES,
                                                                    }}};
        rhi::BindingSetHandle bindings;
        REQUIRE(rt::IsAccepted(
                    rhi::CreateBindingSet(device, mLayout, {resources.GetData(), resources.GetSize()}, bindings)) ==
                true);
        rt::WaitUntilReady(device, bindings);
        rhi::OrderedGraph graph;
        rhi::GraphVersion source;
        rhi::GraphVersion input;
        rhi::GraphVersion output;
        REQUIRE(rhi::CreateOrderedGraph(device, graph) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(device, graph, probes.Buffer, source) == Status::Ready);
        REQUIRE(rhi::ImportGraphBuffer(device, graph, buffer, input) == Status::Ready);
        REQUIRE(rhi::NextGraphVersion(device, graph, input, output) == Status::Ready);
        const StaticArray<rhi::GraphUse, 2> uses{
            {rhi::GraphUse{source, rhi::GraphAccessMode::StorageRead, 0, probes.Size, rhi::RasterVisibility::Compute},
             rhi::GraphUse{output,
                           rhi::GraphAccessMode::StorageReadWrite,
                           0,
                           RECORD_BYTES,
                           rhi::RasterVisibility::Compute}}};
        const rhi::ComputeDispatch dispatch
        {
            .Pipeline = mPipeline,
            .Bindings = bindings,
            .Groups = {static_cast<uint32>(rt::RECEIVER_COUNT), 1, 1},
        };
        rhi::GraphPassDescription pass;
        pass.Name = "DDGI receiver lookup";
        pass.Uses = uses.GetData();
        pass.UseCount = uses.GetSize();
        pass.SideEffect = true;
        pass.Dispatch = &dispatch;
        REQUIRE(rhi::AddGraphPass(device, graph, pass) == Status::Ready);
        rhi::GraphReport report;
        REQUIRE(rhi::CompileOrderedGraph(device, graph, report) == Status::Ready);
        const rhi::FrameTarget target{rt::HEADLESS_EXTENT_PIXELS, rt::HEADLESS_EXTENT_PIXELS, 0, 0, 0, 1};
        REQUIRE(rhi::SetFrameTarget(device, mDevice.Surface, target) == rhi::DeviceStatus::Ready);
        rhi::SubmissionToken completion;
        REQUIRE(rt::WaitForGpu([&] { return rhi::ExecuteOrderedGraph(device, mDevice.Surface, graph, completion); },
                               Status::NotReady) == Status::Ready);
        rt::WaitUntilReady(device, completion);
        ReadBuffer(device, buffer, reinterpret_cast<uint8*>(records.GetData()), RECORD_BYTES);
        REQUIRE(rhi::Destroy(device, bindings) == Status::Ready);
        REQUIRE(rhi::Destroy(device, buffer) == Status::Ready);
        FieldLookup lookup;
        for (usize i = 0; i < records.GetSize(); ++i)
        {
            lookup.Weighted[i] = static_cast<float64>(records[i].Weighted.X);
            lookup.Unweighted[i] = static_cast<float64>(records[i].Unweighted.X);
        }
        return lookup;
    }

private:
    ProbeDevice mDevice;
    rhi::BindingLayoutHandle mLayout;
    rhi::ComputePipelineHandle mPipeline;
};

/// Mean and maximum radiance over the receivers of one room.
struct RoomSummary final
{
    float64 Mean = 0;
    float64 Maximum = 0;
};

RoomSummary SummarizeRoom(const Receivers& receivers, const rt::ReceiverRadiances& radiances, bool isDarkRoom)
{
    RoomSummary summary;
    usize count = 0;
    for (usize i = 0; i < receivers.GetSize(); ++i)
    {
        if (receivers[i].IsInDarkRoom == isDarkRoom)
        {
            summary.Mean += radiances[i];
            summary.Maximum = math::Max(summary.Maximum, radiances[i]);
            ++count;
        }
    }
    summary.Mean /= static_cast<float64>(count);
    return summary;
}

/// One displayed frame after the door moved, against RT1 of the new pose. Radiances are in nits.
struct TransitionStep final
{
    RoomSummary Lit;
    RoomSummary Dark;
    /// Mean absolute difference from RT1 over the receivers of each room.
    float64 LitError = 0;
    float64 DarkError = 0;
};
using TransitionSteps = Array<TransitionStep>;

/// Settle the field at `start`, commit `target` and read the receivers after every frame of its refresh.
TransitionSteps MeasureTransition(const ProbeDevice& device,
                                  const FieldReader& reader,
                                  const Receivers& receivers,
                                  const rt::RoomReference& reference,
                                  DoorPose start,
                                  DoorPose target,
                                  ProbeRefresh refresh)
{
    Field field = MakeCandidate(device, { .Pose = start });
    DrawField(device, *field);
    CommitRevision(device, { .Pose = target, .Refresh = refresh }, field);
    TransitionSteps steps;
    while (field->IsRefreshing() == true)
    {
        DrawField(device, *field);
        const FieldLookup live = reader.Read(*field, receivers);
        rt::ReceiverRadiances errors{};
        for (usize i = 0; i < receivers.GetSize(); ++i)
        {
            errors[i] = math::Abs(live.Weighted[i] - reference.Gpu[i]);
        }
        TransitionStep step;
        step.Lit = SummarizeRoom(receivers, live.Weighted, false);
        step.Dark = SummarizeRoom(receivers, live.Weighted, true);
        step.LitError = SummarizeRoom(receivers, errors, false).Mean;
        step.DarkError = SummarizeRoom(receivers, errors, true).Mean;
        REQUIRE(steps.TryAdd(step) == true);
    }
    return steps;
}

std::string FormatSteps(const TransitionSteps& steps)
{
    std::string table = "\nframe | lit mean | lit error | dark mean | dark error | dark max\n";
    for (usize i = 0; i < steps.GetSize(); ++i)
    {
        const TransitionStep& step = steps[i];
        table += std::to_string(i + 1) + " | " + std::to_string(step.Lit.Mean) + " | " + std::to_string(step.LitError) +
                 " | " + std::to_string(step.Dark.Mean) + " | " + std::to_string(step.DarkError) + " | " +
                 std::to_string(step.Dark.Maximum) + "\n";
    }
    return table;
}

/// Logical buffer bytes that the device holds, without resources still waiting for the GPU.
uint64 ReadResourceBytes(rhi::DeviceHandle device)
{
    rhi::StorageUsage usage;
    REQUIRE(rt::WaitForGpu(
                [&] {
                    REQUIRE(rhi::PollLifetime(device) == Status::Ready);
                    REQUIRE(rhi::GetStorageUsage(device, usage) == Status::Ready);
                    return usage.DetachedRecords == 0 ? Status::Ready : Status::Pending;
                },
                Status::Pending) == Status::Ready);
    return usage.ResourceBytes;
}

/// Bytes that preparing `revision` adds while `committed` stays drawable.
uint64 MeasureCandidateBytes(const ProbeDevice& device, const Revision& revision, const Field& committed)
{
    const uint64 before = ReadResourceBytes(device.Device);
    const Field candidate = MakeCandidate(device, revision, committed.Get());
    return ReadResourceBytes(device.Device) - before;
}

constexpr usize TIMING_SAMPLE_COUNT = 80;
using TimingSamples = StaticArray<float64, TIMING_SAMPLE_COUNT>;

void ReportTimings(std::string_view phase, TimingSamples& inoutSamples)
{
    constexpr usize TAIL_PERCENT = 95;
    constexpr usize WHOLE_PERCENT = 100;
    constexpr usize TAIL_INDEX = (TAIL_PERCENT * TIMING_SAMPLE_COUNT + WHOLE_PERCENT - 1) / WHOLE_PERCENT - 1;
    Sort(inoutSamples.GetData(), inoutSamples.GetSize(), [](float64 left, float64 right) noexcept {
        return left < right;
    });
    constexpr float64 NANOSECONDS = static_cast<float64>(time::NANOSECONDS_PER_MILLISECOND);
    WARN(phase << ": " << TIMING_SAMPLE_COUNT << " refresh frames, p50 "
               << inoutSamples[TIMING_SAMPLE_COUNT / 2] / NANOSECONDS << " ms, p95 "
               << inoutSamples[TAIL_INDEX] / NANOSECONDS << " ms");
}

std::string FormatReceivers(const Receivers& receivers,
                            const rt::RoomReference& reference,
                            const FieldLookup& live,
                            const rt::ReceiverRadiances& baked)
{
    std::string table = "\nx y z | CPU RT1 | GPU RT1 | live | live unweighted | open-door bake\n";
    for (usize i = 0; i < receivers.GetSize(); ++i)
    {
        const math::Vector3 positionWorld = receivers[i].PositionWorld;
        table += std::to_string(positionWorld.X) + " " + std::to_string(positionWorld.Y) + " " +
                 std::to_string(positionWorld.Z) + " | " + std::to_string(reference.Cpu[i]) + " | " +
                 std::to_string(reference.Gpu[i]) + " | " + std::to_string(live.Weighted[i]) + " | " +
                 std::to_string(live.Unweighted[i]) + " | " + std::to_string(baked[i]) + "\n";
    }
    return table;
}
} // namespace

TEST_CASE("Live DDGI follows a moving door that a static bake cannot", "[renderer][gpu][reference-compute][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(true, device) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    if (HasInlineRayQueries(device.Device) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The live probe field needs inline ray queries");
    }
    const Receivers receivers = rt::MakeRoomReceivers();
    rt::RoomReferenceTracer tracer;
    tracer.Initialize(device.Device, device.Surface);
    const FieldReader reader(device);
    rt::TwoRoomGeometry openRooms;
    rt::BuildTwoRooms(DoorPose::Open, openRooms);
    rt::RoomBake bake;
    rt::BakeTwoRooms(openRooms, bake);
    rt::ReceiverRadiances baked{};
    for (usize i = 0; i < receivers.GetSize(); ++i)
    {
        baked[i] = rt::ReadRoomBake(bake, receivers[i]);
    }
    // The bounds leave room around llvmpipe's results, which the documentation tabulates. Radiances are in nits.
    constexpr float32 MAXIMUM_PARITY_ERROR = 5e-5F;
    constexpr float64 LIT_MEAN_TOLERANCE = .1;
    constexpr float64 LIT_RECEIVER_TOLERANCE = .35;
    // Retained share of the bounce that reaches the dark room through the doorway.
    constexpr float64 MINIMUM_RETAINED_BOUNCE = .5;
    constexpr float64 MAXIMUM_RETAINED_BOUNCE = 1.25;
    // Light behind the sealed wall, relative to the lit room's mean.
    constexpr float64 MAXIMUM_SPILL = .01;
    // What the scene must show without the visibility weights, and in a bake of the open door, to test them at all.
    constexpr float64 MINIMUM_CONTROL_SPILL = .1;
    for (const DoorPose pose : {DoorPose::Open, DoorPose::HalfClosed, DoorPose::Closed})
    {
        rt::TwoRoomGeometry rooms;
        rt::BuildTwoRooms(pose, rooms);
        rt::RoomReference reference;
        tracer.Capture(rooms, receivers, reference);
        const Field field = MakeCandidate(device, { .Pose = pose });
        DrawField(device, *field);
        const FieldLookup live = reader.Read(*field, receivers);
        INFO(FormatReceivers(receivers, reference, live, baked));
        CAPTURE(static_cast<int32>(pose), reference.MaximumParityError);
        CHECK(reference.MaximumParityError <= MAXIMUM_PARITY_ERROR);

        const RoomSummary litReference = SummarizeRoom(receivers, reference.Gpu, false);
        const RoomSummary litLive = SummarizeRoom(receivers, live.Weighted, false);
        CAPTURE(litReference.Mean, litLive.Mean);
        CHECK(math::Abs(litLive.Mean - litReference.Mean) <= LIT_MEAN_TOLERANCE * litReference.Mean);
        for (usize i = 0; i < receivers.GetSize(); ++i)
        {
            if (receivers[i].IsInDarkRoom == false)
            {
                CAPTURE(i, live.Weighted[i], reference.Gpu[i]);
                CHECK(math::Abs(live.Weighted[i] - reference.Gpu[i]) <= LIT_RECEIVER_TOLERANCE * reference.Gpu[i]);
            }
        }

        const RoomSummary darkReference = SummarizeRoom(receivers, reference.Gpu, true);
        const RoomSummary darkLive = SummarizeRoom(receivers, live.Weighted, true);
        const RoomSummary darkUnweighted = SummarizeRoom(receivers, live.Unweighted, true);
        const RoomSummary darkBake = SummarizeRoom(receivers, baked, true);
        CAPTURE(darkReference.Mean, darkLive.Mean, darkUnweighted.Mean, darkBake.Mean);
        CAPTURE(darkLive.Maximum, darkUnweighted.Maximum, darkBake.Maximum);
        if (pose != DoorPose::Closed)
        {
            CHECK(darkLive.Mean >= MINIMUM_RETAINED_BOUNCE * darkReference.Mean);
            CHECK(darkLive.Mean <= MAXIMUM_RETAINED_BOUNCE * darkReference.Mean);
            continue;
        }
        CHECK(SummarizeRoom(receivers, reference.Cpu, true).Maximum == 0);
        CHECK(darkReference.Maximum == 0);
        CHECK(darkLive.Maximum <= MAXIMUM_SPILL * litReference.Mean);
        CHECK(darkUnweighted.Maximum >= MINIMUM_CONTROL_SPILL * litReference.Mean);
        CHECK(darkBake.Maximum >= MINIMUM_CONTROL_SPILL * litReference.Mean);
    }
}

TEST_CASE("A superseded DDGI refresh leaves the committed field and one refresh replaces it",
          "[renderer][gpu][reference-compute][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(true, device) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    if (HasInlineRayQueries(device.Device) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The live probe field needs inline ray queries");
    }
    Field committed = MakeCandidate(device, { .Pose = DoorPose::Open });
    DrawField(device, *committed);
    const Array<uint8> openField = ReadFieldBytes(device.Device, *committed);

    // The door closes while the open field is on screen. The candidate is ready but not committed.
    Field candidate = MakeCandidate(device, { .Pose = DoorPose::Closed });
    DrawField(device, *committed);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *committed), openField) == true);
    Array<uint8> untraced;
    REQUIRE(untraced.TryResize(openField.GetSize(), 0) == true);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *candidate), untraced) == true);

    // A later revision supersedes it, and a third revision supersedes that one while its GPU objects are pending.
    candidate.Reset();
    rr::internal::DynamicDiffuse* allocation = new rr::internal::DynamicDiffuse;
    Field pending{allocation};
    REQUIRE(rt::IsAccepted(PrepareField(device.Device, { .Pose = DoorPose::HalfClosed }, nullptr, *pending)) == true);
    pending.Reset();
    DrawField(device, *committed);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *committed), openField) == true);

    // Committing the newest revision replaces the whole field on its first frame. Later frames trace nothing.
    committed = MakeCandidate(device, { .Pose = DoorPose::Closed });
    DrawField(device, *committed);
    const Array<uint8> closedField = ReadFieldBytes(device.Device, *committed);
    CHECK(AreBytesEqual(closedField, openField) == false);
    DrawField(device, *committed);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *committed), closedField) == true);
    const Field fresh = MakeCandidate(device, { .Pose = DoorPose::Closed });
    DrawField(device, *fresh);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *fresh), closedField) == true);
}

TEST_CASE("Equal ray budgets clear a moved door's old light at different speeds",
          "[renderer][gpu][reference-compute][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(true, device) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    if (HasInlineRayQueries(device.Device) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The live probe field needs inline ray queries");
    }
    const Receivers receivers = rt::MakeRoomReceivers();
    rt::RoomReferenceTracer tracer;
    tracer.Initialize(device.Device, device.Surface);
    const FieldReader reader(device);
    // The bounds leave room around llvmpipe's results, which the documentation tabulates. All are relative to the lit
    // room's RT1 mean.
    constexpr float64 CLEARED_LIGHT = .01;
    constexpr float64 MAXIMUM_SETTLED_ERROR = .1;
    constexpr float64 MINIMUM_FEW_RAYS_NOISE = .2;
    constexpr float64 MAXIMUM_ROTATING_NOISE = .12;
    constexpr float64 MAXIMUM_FINAL_DIFFERENCE = 1e-4;
    for (const DoorPose target : {DoorPose::Closed, DoorPose::Open})
    {
        rt::TwoRoomGeometry rooms;
        rt::BuildTwoRooms(target, rooms);
        rt::RoomReference reference;
        tracer.Capture(rooms, receivers, reference);
        const DoorPose start = target == DoorPose::Open ? DoorPose::Closed : DoorPose::Open;
        const float64 litMean = SummarizeRoom(receivers, reference.Gpu, false).Mean;
        const TransitionSteps whole =
            MeasureTransition(device, reader, receivers, reference, start, target, ProbeRefresh::WholeField);
        const TransitionSteps fewRays =
            MeasureTransition(device, reader, receivers, reference, start, target, ProbeRefresh::FewRays);
        const TransitionSteps rotating =
            MeasureTransition(device, reader, receivers, reference, start, target, ProbeRefresh::RotatingSubset);
        INFO("Whole field" << FormatSteps(whole) << "Few rays" << FormatSteps(fewRays) << "Rotating subset"
                           << FormatSteps(rotating));
        REQUIRE(whole.GetSize() == 1);
        REQUIRE(fewRays.GetSize() == rr::internal::DynamicDiffuse::CYCLE_FRAMES);
        REQUIRE(rotating.GetSize() == fewRays.GetSize());

        // Both budgets trace the whole field's rays once, so they end where it does.
        for (const TransitionSteps* steps : {&fewRays, &rotating})
        {
            const TransitionStep& last = (*steps)[steps->GetSize() - 1];
            CHECK(last.LitError <= MAXIMUM_SETTLED_ERROR * litMean);
            CHECK(math::Abs(last.Dark.Mean - whole[0].Dark.Mean) <= MAXIMUM_FINAL_DIFFERENCE * litMean);
            CHECK(math::Abs(last.Lit.Mean - whole[0].Lit.Mean) <= MAXIMUM_FINAL_DIFFERENCE * litMean);
        }
        // A few rays per probe are noisy where nothing changed. Rotation keeps the settled probes there.
        CHECK(fewRays[0].LitError >= MINIMUM_FEW_RAYS_NOISE * litMean);
        for (const TransitionStep& step : rotating)
        {
            CHECK(step.LitError <= MAXIMUM_ROTATING_NOISE * litMean);
        }
        if (target == DoorPose::Closed)
        {
            // Replacing every probe removes the old light at once. Rotation still shows it after the first frame.
            CHECK(fewRays[0].Dark.Mean <= CLEARED_LIGHT * litMean);
            CHECK(rotating[0].Dark.Mean > CLEARED_LIGHT * litMean);
            CHECK(rotating[rotating.GetSize() - 1].Dark.Maximum <= CLEARED_LIGHT * litMean);
        }
    }
}

TEST_CASE("A budgeted DDGI refresh ends at the whole-field result and survives supersession",
          "[renderer][gpu][reference-compute][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(true, device) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    if (HasInlineRayQueries(device.Device) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The live probe field needs inline ray queries");
    }
    const Field whole = MakeCandidate(device, { .Pose = DoorPose::Closed });
    DrawField(device, *whole);
    const Array<uint8> expected = ReadFieldBytes(device.Device, *whole);
    Field field = MakeCandidate(device, { .Pose = DoorPose::Open });
    DrawField(device, *field);

    // A revision arrives while the previous one is part of the way through its refresh.
    constexpr uint32 INTERRUPTED_FRAMES = 3;
    CommitRevision(device, { .Pose = DoorPose::HalfClosed, .Refresh = ProbeRefresh::RotatingSubset }, field);
    for (uint32 frame = 0; frame < INTERRUPTED_FRAMES; ++frame)
    {
        DrawField(device, *field);
    }
    REQUIRE(field->IsRefreshing() == true);
    const Array<uint8> interrupted = ReadFieldBytes(device.Device, *field);
    {
        // This revision is superseded before it is committed. It may not write the field it would continue in.
        const Revision superseded{ .Pose = DoorPose::Closed, .Refresh = ProbeRefresh::FewRays };
        const Field candidate = MakeCandidate(device, superseded, field.Get());
        CHECK(candidate->PrepareFrame() == Status::InvalidState);
    }
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *field), interrupted) == true);

    CommitRevision(device, { .Pose = DoorPose::Closed, .Refresh = ProbeRefresh::RotatingSubset }, field);
    for (uint32 frame = 0; frame < rr::internal::DynamicDiffuse::CYCLE_FRAMES; ++frame)
    {
        REQUIRE(field->IsRefreshing() == true);
        CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *field), expected) == false);
        DrawField(device, *field);
    }
    CHECK(field->IsRefreshing() == false);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *field), expected) == true);

    // A budgeted candidate needs no second field while the committed one stays drawable.
    const uint64 wholeBytes = MeasureCandidateBytes(device, { .Pose = DoorPose::Open }, field);
    const uint64 budgetBytes =
        MeasureCandidateBytes(device, { .Pose = DoorPose::Open, .Refresh = ProbeRefresh::RotatingSubset }, field);
    constexpr uint64 MAXIMUM_SCHEDULE_BYTES = 4096;
    CAPTURE(wholeBytes, budgetBytes, expected.GetSize());
    CHECK(budgetBytes + expected.GetSize() <= wholeBytes + MAXIMUM_SCHEDULE_BYTES);

    // Rooms somewhere else need another grid, so their field starts on its own and leaves this one alone.
    const Revision moved{ .Refresh = ProbeRefresh::RotatingSubset, .RoomOffsetWorld = {1, 0, 0} };
    Field elsewhere = MakeCandidate(device, moved, field.Get());
    REQUIRE(elsewhere->TakeField(*field) == Status::Ready);
    CHECK(elsewhere->GetField().Buffer != field->GetField().Buffer);
    DrawField(device, *elsewhere);
    CHECK(AreBytesEqual(ReadFieldBytes(device.Device, *field), expected) == true);
}

TEST_CASE("DDGI without ray queries reports an empty field and stays drawable", "[renderer][gpu][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(false, device) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    // Leaving the preference unset does not disable queries: Metal reports them wherever the hardware has them.
    // The skip names no capability because none is missing. A tag would record a false coverage gap.
    if (HasInlineRayQueries(device.Device) == true)
    {
        SKIP("The fallback is unreachable because this adapter always supports the live probe field");
    }
    const Field field = MakeCandidate(device, { .Pose = DoorPose::Open });
    CHECK(field->GetField().Size == 0);
    DrawField(device, *field);
    CHECK(field->GetField().Size == 0);
}

TEST_CASE("Measure DDGI refresh frames under each schedule", "[.benchmark][ddgi]")
{
    const rt::RhiSession session;
    ProbeDevice device;
    if (StartDevice(true, device, true) == false)
    {
        SKIP("[capability-unavailable:compute-storage] No GPU adapter on this host");
    }
    if (HasInlineRayQueries(device.Device) == false)
    {
        SKIP("[capability-unavailable:inline-ray-queries] The live probe field needs inline ray queries");
    }
    Field field = MakeCandidate(device, {});
    DrawField(device, *field);
    const StaticArray<std::string_view, 3> names{{"Whole field", "Few rays", "Rotating subset"}};
    for (const ProbeRefresh refresh : {ProbeRefresh::WholeField, ProbeRefresh::FewRays, ProbeRefresh::RotatingSubset})
    {
        const std::string_view name = names[static_cast<usize>(refresh)];
        TimingSamples samples{};
        DoorPose pose = DoorPose::Open;
        for (float64& sample : samples)
        {
            if (field->IsRefreshing() == false)
            {
                pose = pose == DoorPose::Open ? DoorPose::Closed : DoorPose::Open;
                CommitRevision(device, { .Pose = pose, .Refresh = refresh }, field);
            }
            const Status armed = rhi::ArmGpuPassTimings(device.Device);
            if (armed == Status::Unsupported)
            {
                SKIP("[capability-unavailable:timestamp-queries] Per-pass GPU timing is unavailable");
            }
            REQUIRE(armed == Status::Ready);
            DrawField(device, *field);
            rhi::GpuPassTimings timings;
            REQUIRE(rt::WaitForGpu(
                        [&] {
                            REQUIRE(rhi::GetGpuPassTimings(device.Device, timings) == Status::Ready);
                            return timings.State == rhi::GpuTimingState::Pending ? Status::Pending : Status::Ready;
                        },
                        Status::Pending) == Status::Ready);
            REQUIRE(timings.State == rhi::GpuTimingState::Available);
            REQUIRE(timings.Count == 1);
            REQUIRE(timings.Passes[0].Timing.State == rhi::GpuTimingState::Available);
            sample = timings.Passes[0].Timing.DurationNanoseconds;
        }
        ReportTimings(name, samples);
        WARN(name << ": a candidate adds " << MeasureCandidateBytes(device, { .Pose = pose, .Refresh = refresh }, field)
                  << " logical bytes beside the committed field");
    }
}
