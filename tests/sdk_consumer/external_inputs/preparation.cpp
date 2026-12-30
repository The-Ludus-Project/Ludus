#include "preparation.hpp"

#include "orient_edges.h"
#include "orient_edges_slots.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/logging/log_format.hpp>
#include <ludus/foundation/math/transform.hpp>
#include <ludus/foundation/threading/thread.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/world_preparation.hpp>
#include <ludus/graphics/rhi/measurement.h>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include <bit>

namespace preparation
{
namespace
{
using namespace ludus::foundation;
using namespace ludus::runtime::render_script_staging;
namespace data = ludus::runtime::world_data;
namespace renderer = ludus::graphics::renderer;
namespace rhi = ludus::graphics::rhi;
namespace slots = ludus::shaders::orient_edges::slots;
using ludus::runtime::variables::Progress;
using rhi::RasterStatus;
using Member = ludus::content::identity_records::WorldQueryMember;

constexpr logging::LogCategory LOG_PREPARATION{"WorldPreparation"};
constexpr usize VECTOR_LANES = 3;
constexpr usize EDGE_FIELDS = 3;
constexpr usize POSE_FIELDS = 4;
constexpr usize FIELD_BYTES = sizeof(uint32) * MAX_VECTOR_LANES;
constexpr usize POSE_BYTES = POSE_FIELDS * FIELD_BYTES;
constexpr usize EDGE_BYTES = EDGE_FIELDS * FIELD_BYTES;
constexpr usize EDGE_VALUES = EDGE_FIELDS * VECTOR_LANES;
constexpr usize SMALL = 32;
constexpr usize LARGE = 4096;
constexpr usize FRAMES = 32;
constexpr uint64 FIRST = 1;

renderer::WorldPreparationDescription Describe(const WorldRecordLayout& layout) noexcept
{
    renderer::WorldPreparationDescription plan;
    plan.Reads[0] = {0, slots::GEOMETRY, {layout.Key.Target, {{1}}}, EDGE_BYTES};
    plan.Reads[1] = {1, slots::POSES, {layout.Key.Target, {{2}}}, POSE_BYTES};
    plan.Output = {2, slots::ORIENTED, layout.Key, layout.Stride};
    plan.Capacity = layout.Capacity;
    plan.IsPersistent = true;
    plan.Shader = ludus::shaders::orient_edges::Compute();
    return plan;
}

bool CheckDeclarations(rhi::DeviceHandle device, const renderer::WorldPreparationDescription& plan) noexcept
{
    renderer::WorldPreparation preparation;
    renderer::WorldPreparationDescription bad = plan;
    bad.IsPersistent = false;
    if (preparation.Initialize(device, bad) != RasterStatus::InvalidDescription)
    {
        return false;
    }
    bad = plan;
    bad.Output.Stream = bad.Reads[0].Stream;
    if (preparation.Initialize(device, bad) != RasterStatus::InvalidDescription)
    {
        return false;
    }
    bad = plan;
    bad.Capacity = ~usize{0};
    if (preparation.Initialize(device, bad) != RasterStatus::CapacityExceeded)
    {
        return false;
    }
    bad = plan;
    bad.Scope = ludus::runtime::variables::Scope::Frame;
    if (preparation.Initialize(device, bad) != RasterStatus::InvalidDescription)
    {
        return false;
    }
    bad = plan;
    bad.When = ludus::runtime::variables::Trigger::BeforeRender;
    if (preparation.Initialize(device, bad) != RasterStatus::InvalidDescription)
    {
        return false;
    }
    // A second writable binding cannot masquerade as a snapshot read.
    bad = plan;
    constexpr usize PORTS = renderer::WORLD_PREPARATION_READS + 1;
    StaticArray<rhi::RasterBinding, PORTS> bindings{};
    for (usize i = 0; i < PORTS; ++i)
    {
        bindings[i] = plan.Shader.Bindings[i];
        if (bindings[i].Binding == slots::POSES)
        {
            bindings[i].Kind = rhi::RasterBindingKind::StorageReadWrite;
        }
    }
    bad.Shader.Bindings = bindings;
    return preparation.Initialize(device, bad) == RasterStatus::InvalidDescription;
}

bool Publish(data::WorldDataPublisher& inoutPublisher,
             uint64 revision,
             BorrowedView<const data::WorldDataRecords> records) noexcept
{
    Progress progress = inoutPublisher.Submit({ .Revision = revision, .Records = records });
    const uint64 start = time::NowTicks();
    while (progress == Progress::Pending && time::NowTicks() - start < TIMEOUT)
    {
        progress = inoutPublisher.Advance();
        threading::YieldThread();
    }
    if (progress != Progress::Ready || inoutPublisher.GetRepresentedRevision() != revision)
    {
        LUDUS_LOG_ERROR(LOG_PREPARATION,
                        "Publication {} stopped at wait {} cause {}",
                        revision,
                        static_cast<uint32>(inoutPublisher.GetStatus().Wait),
                        static_cast<uint32>(inoutPublisher.GetStatus().Cause));
        return false;
    }
    return true;
}

bool Prepare(renderer::WorldPreparation& inoutPreparation,
             rhi::SurfaceHandle surface,
             const data::WorldDataPublisher& publisher) noexcept
{
    const uint64 start = time::NowTicks();
    const uint64 previous = inoutPreparation.GetPublication().GetRevision();
    RasterStatus status = inoutPreparation.Prepare(surface, publisher.GetSnapshot());
    while ((status == RasterStatus::Pending || status == RasterStatus::NotReady) && time::NowTicks() - start < TIMEOUT)
    {
        if (inoutPreparation.GetPublication().GetRevision() != previous)
        {
            return false;
        }
        threading::YieldThread();
        status = inoutPreparation.Prepare(surface, publisher.GetSnapshot());
    }
    if (status != RasterStatus::Ready || inoutPreparation.GetWorldRevision() != publisher.GetSnapshot()->GetRevision())
    {
        LUDUS_LOG_ERROR(LOG_PREPARATION, "Preparation returned {}", static_cast<uint32>(status));
        return false;
    }
    return true;
}

bool Compare(rhi::DeviceHandle device,
             renderer::WorldPreparation& inoutPreparation,
             const Array<uint8>& expected) noexcept
{
    Array<uint8> bytes;
    rhi::ReadbackTicket ticket;
    if (bytes.TryResize(expected.GetSize()) == false ||
        inoutPreparation.RequestReadback(ticket) != RasterStatus::Pending)
    {
        return false;
    }
    const uint64 start = time::NowTicks();
    RasterStatus status = RasterStatus::Pending;
    while (status == RasterStatus::Pending && time::NowTicks() - start < TIMEOUT)
    {
        threading::YieldThread();
        status = rhi::CopyReadback(device, ticket, bytes.GetData(), bytes.GetSize());
    }
    return rhi::Release(device, ticket) == RasterStatus::Ready && status == RasterStatus::Ready && bytes == expected;
}

void WriteField(Array<uint8>& inoutBytes, usize field, math::Vector3 value) noexcept
{
    const StaticArray<float32, MAX_VECTOR_LANES> lanes{{value.X, value.Y, value.Z, 0}};
    for (usize i = 0; i < lanes.GetSize(); ++i)
    {
        LUDUS_REQUIRE(TryWriteLittleEndian(
                          std::bit_cast<uint32>(lanes[i]),
                          {inoutBytes.GetData() + field * FIELD_BYTES + i * sizeof(uint32), sizeof(uint32)}) == true);
    }
}

math::Vector3 GetOriginMesh(usize row) noexcept
{
    return {static_cast<float32>(row), 1, 2};
}
constexpr math::Vector3 TANGENT_MESH{1, 0, 0};
constexpr math::Vector3 COVERED_MESH{0, 1, 0};

/// Same motion and row order for all three paths. One more knife turns and translates on each presentation.
struct Collection final
{
    Array<Member> Members;
    Array<math::Affine3> Poses;
    Array<uint8> Geometry;
    Array<uint8> Transforms;
    Array<HostValue> Values;
    Array<uint8> Edges;
    WorldRecordPlan Plan;
    data::WorldDataRange Dirty;

    bool Initialize(const WorldRecordLayout& layout) noexcept
    {
        constexpr StaticArray<WorldRecordInput, EDGE_FIELDS> FIELDS{{
            {"OriginWorld", HostType::Float32, VECTOR_LANES},
            {"DirectionWorld", HostType::Float32, VECTOR_LANES},
            {"CoveredDirectionWorld", HostType::Float32, VECTOR_LANES},
        }};
        const usize count = layout.Capacity;
        if (layout.Stride != EDGE_BYTES || Plan.Compile(layout, FIELDS).Code != Status::Ready ||
            Members.TryResize(count) == false || Poses.TryResize(count) == false ||
            Geometry.TryResize(count * EDGE_BYTES) == false || Transforms.TryResize(count * POSE_BYTES) == false ||
            Values.TryResize(count * EDGE_VALUES) == false || Edges.TryResize(count * EDGE_BYTES) == false)
        {
            return false;
        }
        constexpr usize DIGITS = 4;
        constexpr usize BASE = 10;
        for (usize row = 0; row < count; ++row)
        {
            StaticArray<char, DIGITS> key{};
            usize remaining = row;
            for (usize i = DIGITS; i > 0; --i)
            {
                key[i - 1] = static_cast<char>('0' + remaining % BASE);
                remaining /= BASE;
            }
            if (Members[row].Key.Set({key.GetData(), key.GetSize()}) == false)
            {
                return false;
            }
        }
        Dirty = {0, count};
        return true;
    }

    void MoveKnife(usize row) noexcept
    {
        Poses[row] = {{{0, 1, 0}, {-1, 0, 0}, {0, 0, 1}}, {2, 1, static_cast<float32>(row)}};
        Dirty = {row, 1};
    }

    bool Pack(const WorldRecordLayout& layout, bool isFull) noexcept
    {
        const data::WorldDataRange rows = isFull == true ? data::WorldDataRange{0, layout.Capacity} : Dirty;
        for (usize i = 0; i < rows.Count; ++i)
        {
            const usize row = rows.First + i;
            const math::Affine3& pose = Poses[row];
            const StaticArray<math::Vector3, EDGE_FIELDS> fields{{
                math::TransformPoint(pose, GetOriginMesh(row)),
                math::TransformVector(pose, TANGENT_MESH),
                math::TransformVector(pose, COVERED_MESH),
            }};
            for (usize field = 0; field < fields.GetSize(); ++field)
            {
                const usize first = i * EDGE_VALUES + field * VECTOR_LANES;
                Values[first] = {HostType::Float32, static_cast<float64>(fields[field].X)};
                Values[first + 1] = {HostType::Float32, static_cast<float64>(fields[field].Y)};
                Values[first + 2] = {HostType::Float32, static_cast<float64>(fields[field].Z)};
            }
        }
        return Plan.Pack(layout.Key,
                         rows.Count,
                         {Values.GetData(), rows.Count * EDGE_VALUES},
                         {Edges.GetData() + rows.First * EDGE_BYTES, rows.Count * EDGE_BYTES})
                   .Code == Status::Ready;
    }

    data::WorldDataRecords DescribeRows(const renderer::WorldPreparationPort& port,
                                        const Array<uint8>& bytes,
                                        uint64 revision,
                                        uint64 version) const noexcept
    {
        data::WorldDataRecords records;
        records.Version = version;
        records.Activation = 1;
        records.FirstRevision = version;
        records.LastRevision = revision;
        records.LayoutKey = port.Key;
        records.Stride = port.Stride;
        records.Capacity = Members.GetSize();
        records.Bytes = {bytes.GetData(), bytes.GetSize()};
        records.Members = {Members.GetData(), Members.GetSize()};
        records.ChangedRows = {&Dirty, 1};
        return records;
    }

    bool UploadInputs(const renderer::WorldPreparationDescription& plan,
                      uint64 revision,
                      data::WorldDataPublisher& inoutPublisher) noexcept
    {
        for (usize row = Dirty.First; row < Dirty.First + Dirty.Count; ++row)
        {
            if (revision == FIRST)
            {
                WriteField(Geometry, row * EDGE_FIELDS, GetOriginMesh(row));
                WriteField(Geometry, row * EDGE_FIELDS + 1, TANGENT_MESH);
                WriteField(Geometry, row * EDGE_FIELDS + 2, COVERED_MESH);
            }
            const math::Affine3& pose = Poses[row];
            for (usize axis = 0; axis < VECTOR_LANES; ++axis)
            {
                WriteField(Transforms, row * POSE_FIELDS + axis, pose.Columns[axis]);
            }
            WriteField(Transforms, row * POSE_FIELDS + VECTOR_LANES, pose.Translation);
        }
        StaticArray<data::WorldDataRecords, renderer::WORLD_PREPARATION_READS> records{{
            DescribeRows(plan.Reads[0], Geometry, revision, FIRST),
            DescribeRows(plan.Reads[1], Transforms, revision, revision),
        }};
        return Publish(inoutPublisher, revision, records);
    }
};

bool CheckLifecycle(rhi::DeviceHandle device,
                    rhi::SurfaceHandle surface,
                    const WorldRecordLayout& layout,
                    Sample& outCapture,
                    Sample& outReplacement) noexcept
{
    const renderer::WorldPreparationDescription plan = Describe(layout);
    Collection collection;
    renderer::WorldPreparation producer;
    data::WorldDataPublisher publisher;
    rhi::ReadbackTicket ticket;
    if (CheckDeclarations(device, plan) == false || collection.Initialize(layout) == false ||
        publisher.Initialize(device, { .StreamCount = plan.Reads.GetSize(), .IsSceneInputRequired = {} }) !=
            RasterStatus::Ready ||
        producer.Initialize(device, plan) != RasterStatus::Ready ||
        collection.UploadInputs(plan, FIRST, publisher) == false || Prepare(producer, surface, publisher) == false ||
        producer.RequestReadback(ticket) != RasterStatus::InvalidState || producer.GetCounters().ReadbackBytes != 0 ||
        collection.Pack(layout, true) == false)
    {
        return false;
    }
    outCapture.Publication = producer.GetPublication();
    outCapture.Expected = collection.Edges;
    const SharedPtr<const data::WorldDataSnapshot> frozen = publisher.GetSnapshot();
    constexpr uint32 EXTENT = 16;
    if (rhi::SetFrameTarget(device, surface, { .Width = EXTENT, .Height = EXTENT }) != rhi::DeviceStatus::Ready ||
        Prepare(producer, surface, publisher) == false || Prepare(producer, surface, publisher) == false ||
        producer.GetCounters().Dispatches != 1)
    {
        return false;
    }
    collection.MoveKnife(1);
    constexpr uint64 SECOND = FIRST + 1;
    if (collection.UploadInputs(plan, SECOND, publisher) == false ||
        rhi::SetFrameTarget(device, surface, { .Width = 0, .Height = 0 }) != rhi::DeviceStatus::Ready ||
        producer.Prepare(surface, publisher.GetSnapshot()) != RasterStatus::NotReady ||
        producer.GetPublication().GetRevision() != FIRST || producer.GetCounters().Dispatches != 1 ||
        rhi::SetFrameTarget(device, surface, { .Width = EXTENT, .Height = EXTENT }) != rhi::DeviceStatus::Ready ||
        producer.Prepare({}, publisher.GetSnapshot()) != RasterStatus::InvalidHandle ||
        producer.GetPublication().GetRevision() != FIRST || Prepare(producer, surface, publisher) == false ||
        producer.GetCounters().Dispatches != 2 ||
        producer.Prepare(surface, frozen) != RasterStatus::InvalidDescription ||
        producer.GetPublication().GetRevision() != SECOND || collection.Pack(layout, true) == false)
    {
        return false;
    }
    outReplacement.Publication = producer.GetPublication();
    outReplacement.Expected = Move(collection.Edges);
    StaticArray<data::WorldDataRecords, renderer::WORLD_PREPARATION_READS> empty{};
    for (usize i = 0; i < empty.GetSize(); ++i)
    {
        empty[i] = collection.DescribeRows(plan.Reads[i], {}, SECOND + 1, SECOND + 1);
        empty[i].Members = {};
        empty[i].ChangedRows = {};
        empty[i].IsRemapped = true;
    }
    if (Publish(publisher, SECOND + 1, empty) == false || Prepare(producer, surface, publisher) == false ||
        producer.GetPublication().GetActiveCount() != 0 || producer.GetCounters().Dispatches != 2)
    {
        return false;
    }

    // Equal counts alone cannot justify applying the last pose to a different knife.
    constexpr uint64 REMAPPED = SECOND + 2;
    collection.Dirty = {0, layout.Capacity};
    Array<Member> other = collection.Members;
    if (other[layout.Capacity - 1].Key.Set("other") == false)
    {
        return false;
    }
    StaticArray<data::WorldDataRecords, renderer::WORLD_PREPARATION_READS> mismatched{{
        collection.DescribeRows(plan.Reads[0], collection.Geometry, REMAPPED, REMAPPED),
        collection.DescribeRows(plan.Reads[1], collection.Transforms, REMAPPED, REMAPPED),
    }};
    mismatched[0].IsRemapped = true;
    mismatched[1].IsRemapped = true;
    mismatched[1].Members = {other.GetData(), other.GetSize()};
    return Publish(publisher, REMAPPED, mismatched) == true &&
           producer.Prepare(surface, publisher.GetSnapshot()) == RasterStatus::InvalidDescription &&
           producer.GetPublication().GetRevision() == SECOND + 1 && producer.GetCounters().Dispatches == 2;
}

/// Advance the World while a preparation owns its frozen reads. Keep two older outputs past completion.
bool CheckPressure(rhi::DeviceHandle device, rhi::SurfaceHandle surface, const WorldRecordLayout& layout) noexcept
{
    const renderer::WorldPreparationDescription plan = Describe(layout);
    Collection collection;
    renderer::WorldPreparation producer;
    data::WorldDataPublisher publisher;
    if (collection.Initialize(layout) == false ||
        publisher.Initialize(device, { .StreamCount = plan.Reads.GetSize(), .IsSceneInputRequired = {} }) !=
            RasterStatus::Ready ||
        producer.Initialize(device, plan) != RasterStatus::Ready ||
        collection.UploadInputs(plan, FIRST, publisher) == false || Prepare(producer, surface, publisher) == false)
    {
        return false;
    }
    renderer::RenderGraphExternalInput capture = producer.GetPublication();
    collection.MoveKnife(1);
    constexpr uint64 SECOND = FIRST + 1;
    constexpr uint64 THIRD = SECOND + 1;
    constexpr uint64 FOURTH = THIRD + 1;
    if (collection.UploadInputs(plan, SECOND, publisher) == false ||
        producer.Prepare(surface, publisher.GetSnapshot()) != RasterStatus::Pending ||
        producer.GetPublication().GetRevision() != FIRST)
    {
        return false;
    }
    collection.MoveKnife(2);
    if (collection.UploadInputs(plan, THIRD, publisher) == false)
    {
        return false;
    }
    // Poll until the frozen second revision publishes and the new dispatch takes its place.
    const uint64 start = time::NowTicks();
    while (producer.GetWorldRevision() == FIRST && time::NowTicks() - start < TIMEOUT)
    {
        if (producer.Prepare(surface, publisher.GetSnapshot()) != RasterStatus::Pending)
        {
            return false;
        }
        threading::YieldThread();
    }
    const renderer::RenderGraphExternalInput second = producer.GetPublication();
    if (second.GetRevision() != SECOND || Prepare(producer, surface, publisher) == false ||
        producer.GetWorldRevision() != THIRD)
    {
        return false;
    }
    collection.MoveKnife(0);
    if (collection.UploadInputs(plan, FOURTH, publisher) == false ||
        producer.Prepare(surface, publisher.GetSnapshot()) != RasterStatus::CapacityExceeded ||
        producer.GetWorldRevision() != THIRD || producer.GetCounters().Dispatches != THIRD)
    {
        return false;
    }
    capture.Reset();
    return Prepare(producer, surface, publisher) == true && producer.GetCounters().Dispatches == FOURTH &&
           second.GetStatus() == RasterStatus::Ready;
}

struct CpuPath final
{
    data::WorldDataPublisher Publisher;
    Collection Rows;
    uint64 Elapsed = 0;

    bool Initialize(rhi::DeviceHandle device, const WorldRecordLayout& layout, bool isFull) noexcept
    {
        return Rows.Initialize(layout) == true && Publisher.Initialize(device,
                                                                       {
                                                                           .StreamCount = 1,
                                                                           .MergeBytes = 0,
                                                                           .IsSceneInputRequired = {},
                                                                           .ShouldUploadInFull = isFull,
                                                                       }) == RasterStatus::Ready;
    }

    bool Present(const WorldRecordLayout& layout,
                 const renderer::WorldPreparationPort& output,
                 uint64 revision,
                 bool isFull) noexcept
    {
        const uint64 start = time::NowTicks();
        if (Rows.Pack(layout, isFull) == false)
        {
            return false;
        }
        const data::WorldDataRecords records = Rows.DescribeRows(output, Rows.Edges, revision, revision);
        if (Publish(Publisher, revision, {&records, 1}) == false)
        {
            return false;
        }
        Elapsed += time::NowTicks() - start;
        return true;
    }
};

void Report(const char* name,
            usize count,
            const data::WorldDataPublisher& publisher,
            uint64 elapsed,
            const renderer::WorldPreparationCounters& work = {}) noexcept
{
    const data::WorldDataPublicationCounters uploads = publisher.GetCounters();
    const uint64 outputBytes = work.InitializationBytes / FRAMES;
    LUDUS_LOG_INFO(LOG_PREPARATION,
                   "{} rows, {} frames, {}: {} ns, {} resident input bytes, {} output bytes/version, {} upload bytes, "
                   "{} initialization bytes, {} groups, {} verification bytes",
                   count,
                   FRAMES,
                   name,
                   elapsed,
                   publisher.GetResidentBytes(),
                   outputBytes,
                   uploads.UploadBytes,
                   work.InitializationBytes,
                   work.Workgroups,
                   work.ReadbackBytes);
}

/// Timed interval ends at publication. Read back every GPU result outside that interval.
bool Measure(rhi::DeviceHandle device, rhi::SurfaceHandle surface, WorldRecordLayout layout, usize count) noexcept
{
    layout.Capacity = count;
    renderer::WorldPreparationDescription plan = Describe(layout);
    plan.HasReadback = true;
    renderer::WorldPreparation producer;
    data::WorldDataPublisher publisher;
    Collection inputs;
    CpuPath full;
    CpuPath incremental;
    if (full.Initialize(device, layout, true) == false || incremental.Initialize(device, layout, false) == false ||
        inputs.Initialize(layout) == false ||
        publisher.Initialize(device,
                             {
                                 .StreamCount = plan.Reads.GetSize(),
                                 .MergeBytes = 0,
                                 .IsSceneInputRequired = {},
                             }) != RasterStatus::Ready ||
        producer.Initialize(device, plan) != RasterStatus::Ready)
    {
        return false;
    }
    uint64 elapsed = 0;
    float64 gpuNanoseconds = 0;
    usize samples = 0;
    for (usize frame = 0; frame < FRAMES; ++frame)
    {
        const uint64 revision = FIRST + frame;
        if (frame != 0)
        {
            inputs.MoveKnife(frame);
            incremental.Rows.MoveKnife(frame);
            full.Rows.MoveKnife(frame);
        }
        if (full.Present(layout, plan.Output, revision, true) == false ||
            incremental.Present(layout, plan.Output, revision, false) == false ||
            full.Rows.Edges != incremental.Rows.Edges)
        {
            return false;
        }
        const bool isArmed = rhi::ArmGpuTiming(device) == RasterStatus::Ready;
        const uint64 start = time::NowTicks();
        if (inputs.UploadInputs(plan, revision, publisher) == false || Prepare(producer, surface, publisher) == false)
        {
            return false;
        }
        elapsed += time::NowTicks() - start;
        rhi::GpuTiming timing;
        if (isArmed == true && rhi::GetGpuTiming(device, timing) == RasterStatus::Ready &&
            timing.State == rhi::GpuTimingState::Available)
        {
            gpuNanoseconds += timing.DurationNanoseconds;
            ++samples;
        }
        if (Compare(device, producer, full.Rows.Edges) == false)
        {
            LUDUS_LOG_ERROR(LOG_PREPARATION, "GPU comparison failed at {} rows, frame {}", count, frame);
            return false;
        }
    }
    const renderer::WorldPreparationCounters work = producer.GetCounters();
    Report("full CPU", count, full.Publisher, full.Elapsed);
    Report("incremental CPU", count, incremental.Publisher, incremental.Elapsed);
    Report("GPU", count, publisher, elapsed, work);
    LUDUS_LOG_INFO(LOG_PREPARATION, "{} rows, {} device timestamps totaling {} ns", count, samples, gpuNanoseconds);
    return work.Dispatches == FRAMES && work.ReadbackBytes == FRAMES * count * EDGE_BYTES &&
           incremental.Publisher.GetCounters().PatchUploads > 0 &&
           incremental.Publisher.GetCounters().UploadBytes < full.Publisher.GetCounters().UploadBytes &&
           publisher.GetCounters().ReusedStreams == FRAMES - 1;
}
} // namespace

bool Run(rhi::DeviceHandle device,
         rhi::SurfaceHandle surface,
         const WorldRecordLayout& layout,
         Sample& outCapture,
         Sample& outReplacement) noexcept
{
    return CheckLifecycle(device, surface, layout, outCapture, outReplacement) == true &&
           CheckPressure(device, surface, layout) == true && Measure(device, surface, layout, SMALL) == true &&
           Measure(device, surface, layout, LARGE) == true;
}
} // namespace preparation
