#include "internal/external_input.h"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/graphics/renderer/external_input.hpp>
#include <ludus/graphics/rhi/compute.h>

#include <cstring>

namespace ludus::graphics::renderer
{
using namespace foundation;
namespace format = content::render_graph_format;
using Status = rhi::RasterStatus;
namespace
{
constexpr usize HALF_REVISION_BITS = 32;
constexpr usize HEADER_WORDS = sizeof(format::ExternalInputHeader) / sizeof(uint32);

/// Header fields in their serialized order, written little-endian for every backend.
void WriteHeader(const format::ExternalInputHeader& header, BorrowedView<uint8> outBytes) noexcept
{
    const StaticArray<uint32, HEADER_WORDS> words{
        {header.ActiveCount, header.Capacity, header.RevisionLow, header.RevisionHigh}};
    for (usize i = 0; i < HEADER_WORDS; ++i)
    {
        const bool isWritten = core::TryWriteLittleEndian(
            words[i],
            BorrowedView<uint8>{outBytes.GetDataOrNull() + i * sizeof(uint32), sizeof(uint32)});
        LUDUS_REQUIRE(isWritten == true);
    }
}

/// The host description and an imported stream share these bounds regardless of where the bytes live.
template <typename Input>
[[nodiscard]] Status ValidateLayout(const Input& input) noexcept
{
    const usize stride = input.Stride;
    if (static_cast<usize>(input.Target) >= format::SHADER_TARGET_COUNT || input.Revision == 0 || stride == 0 ||
        stride % sizeof(uint32) != 0 || stride > format::MAX_EXTERNAL_INPUT_STRIDE || input.Capacity == 0)
    {
        return Status::InvalidDescription;
    }
    // Dividing first keeps every later product within MAX_RAY_BUFFER_BYTES, so none can overflow.
    constexpr usize MAX_RECORD_BYTES = format::MAX_RAY_BUFFER_BYTES - sizeof(format::ExternalInputHeader);
    return input.Capacity > MAX_RECORD_BYTES / stride || input.ActiveCount > input.Capacity ? Status::CapacityExceeded
                                                                                            : Status::Ready;
}
} // namespace

Status RenderGraphExternalInput::Publish(rhi::DeviceHandle device,
                                         const RenderGraphExternalInputDescription& description) noexcept
{
    return create(device, description, DataSource::Host);
}

Status RenderGraphExternalInput::create(rhi::DeviceHandle device,
                                        const RenderGraphExternalInputDescription& description,
                                        DataSource source) noexcept
{
    const usize stride = description.Stride;
    if (description.LayoutDigest.IsValid() == false || description.LayoutDigest.GetSize() != format::IDENTITY_BYTES ||
        description.Records.IsValid() == false)
    {
        return Status::InvalidDescription;
    }
    const Status layout = ValidateLayout(description);
    if (layout != Status::Ready)
    {
        return layout;
    }
    if (description.Records.GetSize() > description.Capacity * stride)
    {
        return Status::CapacityExceeded;
    }
    const bool isGpuOutput = source == DataSource::Gpu;
    const usize recordBytes = isGpuOutput == true ? description.ActiveCount * stride : description.Records.GetSize();
    if (recordBytes % stride != 0 || recordBytes < description.ActiveCount * stride)
    {
        return Status::InvalidDescription;
    }
    rhi::ComputeCapabilities capabilities;
    const Status admitted = rhi::GetComputeCapabilities(device, capabilities);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    const usize bytes = (sizeof(format::ExternalInputHeader) + recordBytes + format::RAY_BUFFER_WORD_BYTES - 1) /
                        format::RAY_BUFFER_WORD_BYTES * format::RAY_BUFFER_WORD_BYTES;
    if (bytes > capabilities.MaxStorageRange)
    {
        return Status::CapacityExceeded;
    }
    Array<uint8> contents;
    if (contents.TryResize(bytes) == false)
    {
        return Status::OutOfMemory;
    }
    // Revision zero on the wire distinguishes a missing provider from a published empty selection.
    const bool isPlaceholder = source == DataSource::Placeholder;
    const uint64 revision = isPlaceholder == true ? 0 : description.Revision;
    WriteHeader(
        {
            .ActiveCount = static_cast<uint32>(description.ActiveCount),
            .Capacity = static_cast<uint32>(description.Capacity),
            .RevisionLow = static_cast<uint32>(revision),
            .RevisionHigh = static_cast<uint32>(revision >> HALF_REVISION_BITS),
        },
        {contents.GetData(), sizeof(format::ExternalInputHeader)});
    if (isGpuOutput == false && recordBytes != 0)
    {
        std::memcpy(contents.GetData() + sizeof(format::ExternalInputHeader),
                    description.Records.GetDataOrNull(),
                    recordBytes);
    }
    SharedPtr<internal::ExternalInputPublication> candidate;
    if (TryMakeShared(GetSystemAllocationDomain(), candidate) != OwnershipStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    const Status created = rhi::CreateBuffer(device,
                                             { .Role = rhi::BufferRole::Storage, .Size = bytes },
                                             {contents.GetData(), contents.GetSize()},
                                             candidate->Buffer);
    if (created != Status::Ready && created != Status::Pending)
    {
        return created;
    }
    candidate->Device = device;
    candidate->ByteSize = bytes;
    candidate->Target = description.Target;
    for (usize i = 0; i < format::IDENTITY_BYTES; ++i)
    {
        candidate->LayoutDigest[i] = description.LayoutDigest[i];
    }
    candidate->Stride = stride;
    candidate->Capacity = description.Capacity;
    candidate->ActiveCount = description.ActiveCount;
    candidate->Revision = description.Revision;
    candidate->IsPlaceholder = isPlaceholder;
    mPublication = Move(candidate);
    return created;
}
Status RenderGraphExternalInput::Import(const SharedPtr<const RenderGraphExternalInputSnapshot>& snapshot,
                                        usize stream) noexcept
{
    if (snapshot.Get() == nullptr)
    {
        return Status::InvalidDescription;
    }
    const RenderGraphExternalInputView view = snapshot->GetExternalInput(stream);
    const Status layout = ValidateLayout(view);
    if (layout != Status::Ready)
    {
        return layout;
    }
    if (view.Activation == 0 || view.ByteSize % format::RAY_BUFFER_WORD_BYTES != 0 ||
        view.ByteSize < sizeof(format::ExternalInputHeader) + view.ActiveCount * view.Stride)
    {
        return Status::InvalidDescription;
    }
    rhi::ComputeCapabilities capabilities;
    const Status admitted = rhi::GetComputeCapabilities(view.Device, capabilities);
    if (admitted != Status::Ready)
    {
        return admitted;
    }
    if (view.ByteSize > capabilities.MaxStorageRange || view.ByteSize > format::MAX_RAY_BUFFER_BYTES)
    {
        return Status::CapacityExceeded;
    }
    const Status ready = rhi::GetStatus(view.Device, view.Buffer);
    if (ready != Status::Ready)
    {
        return ready == Status::Pending ? Status::NotReady : ready;
    }
    if (mPublication.Get() != nullptr && mPublication->Snapshot.Get() == snapshot.Get() &&
        mPublication->Buffer == view.Buffer)
    {
        return Status::Ready;
    }
    SharedPtr<internal::ExternalInputPublication> candidate;
    if (TryMakeShared(GetSystemAllocationDomain(), candidate, view, snapshot) != OwnershipStatus::Ok)
    {
        return Status::OutOfMemory;
    }
    mPublication = Move(candidate);
    return Status::Ready;
}
Status RenderGraphExternalInput::GetStatus() const noexcept
{
    return mPublication.Get() == nullptr ? Status::NotReady
                                         : rhi::GetStatus(mPublication->Device, mPublication->Buffer);
}
bool RenderGraphExternalInput::IsPublished() const noexcept
{
    return mPublication.Get() != nullptr;
}
usize RenderGraphExternalInput::GetActiveCount() const noexcept
{
    return mPublication.Get() == nullptr ? 0 : mPublication->ActiveCount;
}
usize RenderGraphExternalInput::GetCapacity() const noexcept
{
    return mPublication.Get() == nullptr ? 0 : mPublication->Capacity;
}
uint64 RenderGraphExternalInput::GetRevision() const noexcept
{
    return mPublication.Get() == nullptr ? 0 : mPublication->Revision;
}
uint64 RenderGraphExternalInput::GetActivation() const noexcept
{
    return mPublication.Get() == nullptr ? 0 : mPublication->Activation;
}
void RenderGraphExternalInput::Reset() noexcept
{
    mPublication.Reset();
}
} // namespace ludus::graphics::renderer
