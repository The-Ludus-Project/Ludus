#pragma once

// Drives the publisher on the RHI reference backend, where a test decides when each transfer and frame completes.
// RecordSequence keeps every version it produced, so buffers are compared with bytes the publisher never touched.

#include <ludus/foundation/base/borrowed_view.hpp>
#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/memory/shared_ptr.hpp>

#include <ludus/graphics/rhi/compute.h>
#include <ludus/graphics/rhi/lifetime.h>
#include <ludus/graphics/rhi/rhi.h>
#include <ludus/runtime/world_data/session.hpp>
#include <ludus/runtime/world_data_publication/publisher.hpp>

#include <initializer_list>

namespace ludus::runtime::world_data::tests
{
namespace rhi = ludus::graphics::rhi;
using foundation::Array;
using foundation::SharedPtr;
using foundation::StaticArray;
using rhi::RasterStatus;
using variables::Progress;
using SnapshotOwner = SharedPtr<const WorldDataSnapshot>;

inline constexpr usize ROW_STRIDE = 32;
inline constexpr usize ROW_CAPACITY = 256;
inline constexpr usize HEADER_BYTES = 16;

/// Reference device with a chosen transfer size.
class ReferenceDevice final
{
public:
    explicit ReferenceDevice(const rhi::StorageLimits& storage = {});
    ~ReferenceDevice() noexcept;
    ReferenceDevice(const ReferenceDevice&) = delete;
    ReferenceDevice& operator=(const ReferenceDevice&) = delete;

    /// Finish every upload that was submitted.
    static void CompleteTransfers() noexcept;
    /// Finish one upload with a status and leave the others pending.
    static void CompleteTransfer(usize slot, RasterStatus status) noexcept;
    [[nodiscard]] static usize GetPendingTransferCount() noexcept;
    /// Finish every submitted frame.
    static void CompleteFrames() noexcept;
    /// Finish transfers and frames.
    static void CompleteAll() noexcept;
    /// Report the device as lost, as a driver callback does.
    static void Lose() noexcept;

    rhi::DeviceHandle Device;
    rhi::SurfaceHandle Surface;
};

/// Copy a buffer back through a readback ticket.
[[nodiscard]] Array<uint8> ReadBuffer(rhi::DeviceHandle device, rhi::BufferHandle buffer, usize size);

/// Compute pass that reads one storage buffer, as a graph that binds World Data does.
class BufferReader final
{
public:
    explicit BufferReader(const ReferenceDevice& device);
    /// Submit a frame that reads the buffer. The device keeps it in use until CompleteFrames.
    void Submit(const WorldDataBufferView& view);
    /// Keep the buffer bound without submitting work.
    [[nodiscard]] rhi::BindingSetHandle Bind(const WorldDataBufferView& view);

private:
    const ReferenceDevice* mDevice;
    rhi::BufferHandle mOutput;
    rhi::RasterShaderHandle mShader;
    rhi::BindingLayoutHandle mLayout;
    rhi::ComputePipelineHandle mPipeline;
};

struct SequenceRow final
{
    uint32 Entity = 0;
    uint32 Value = 0;
};

/// Independent source of record versions. Every word of a row depends on its entity and value, so one stale word fails
/// a comparison.
class RecordSequence final
{
public:
    explicit RecordSequence(usize capacity = ROW_CAPACITY, uint64 activation = 1);
    /// Fill the current rows with a number of entities.
    void SetCount(usize count);
    /// Publish the current rows as the next version when they differ from the last one.
    void Publish();
    /// Move some rows, then publish.
    void Move(std::initializer_list<usize> rows);
    /// Records of the newest version for an interval of World revisions.
    [[nodiscard]] WorldDataRecords GetRecords(uint64 firstRevision, uint64 lastRevision) const;
    /// Require a buffer to hold exactly one version of the sequence.
    void RequireVersion(rhi::DeviceHandle device, const WorldDataBufferView& view) const;
    [[nodiscard]] uint64 GetVersion() const noexcept;

    /// Rows of the next version, ascending by entity.
    Array<SequenceRow> Rows;
    /// Starts at one for a new World activation.
    uint64 Activation = 1;

private:
    struct Version final
    {
        Array<uint8> Bytes;
        Array<content::identity_records::WorldQueryMember> Members;
        Array<WorldDataRange> ChangedRows;
        bool IsRemapped = false;
    };

    Array<Version> mVersions;
    usize mCapacity = 0;
    uint32 mNextValue = 1;
};

/// One stream and a scene whose inputs represent every revision.
struct PublicationLoop final
{
    explicit PublicationLoop(const ReferenceDevice& device, const WorldDataPublisherDescription& description = {});
    /// Commit a World revision and submit the newest version for it.
    Progress Submit();
    /// Submit, then poll until the newest submission is drawable. Everything completes between polls.
    void Publish();
    /// Poll once.
    Progress Advance();
    /// Require the drawable snapshot to hold one complete version of its own revision.
    void RequireDrawable(uint64 version) const;

    const ReferenceDevice* Device;
    WorldDataPublisher Publisher;
    RecordSequence Sequence;
    uint64 Revision = 0;
};

[[nodiscard]] WorldSceneInputVersion MakeSceneInput(uint64 version, uint64 firstRevision, uint64 lastRevision);
/// Description for tests that do not exercise scene inputs.
[[nodiscard]] WorldDataPublisherDescription MakeDescription();
} // namespace ludus::runtime::world_data::tests
