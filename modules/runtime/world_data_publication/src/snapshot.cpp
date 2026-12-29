#include <ludus/runtime/world_data_publication/snapshot.hpp>

#include <ludus/foundation/base/core.h>

#include "internal/stream.hpp"

namespace ludus::runtime::world_data
{
namespace
{
/// Row owners of one stream, for the lookups that records provide.
[[nodiscard]] WorldDataRecords GetOwners(const WorldDataBufferView& view) noexcept
{
    WorldDataRecords records;
    records.Members = view.Members;
    records.IsExpanded = view.IsExpanded;
    records.Elements = view.Elements;
    return records;
}
} // namespace

uint64 WorldDataSnapshot::GetId() const noexcept
{
    return mId;
}

uint64 WorldDataSnapshot::GetRevision() const noexcept
{
    return mRevision;
}

usize WorldDataSnapshot::GetStreamCount() const noexcept
{
    return mStreamCount;
}

WorldDataBufferView WorldDataSnapshot::GetStream(usize stream) const noexcept
{
    if (stream >= mStreamCount)
    {
        return {};
    }
    const internal::StreamLease& lease = *mStreams[stream];
    return
    {
        .Buffer = lease.Pool->GetBuffer(lease.Entry),
        .ByteSize = lease.Pool->GetByteSize(lease.Entry),
        .ActiveCount = lease.Identity.ActiveCount,
        .Capacity = lease.Identity.Capacity,
        .Stride = lease.Identity.Stride,
        .LayoutKey = lease.Identity.LayoutKey,
        .Version = lease.Identity.Version,
        .Activation = lease.Identity.Activation,
        .Members = lease.Members->Members,
        .IsExpanded = lease.Members->IsExpanded,
        .Elements = lease.Members->Elements,
    };
}

graphics::renderer::RenderGraphExternalInputView WorldDataSnapshot::GetExternalInput(usize stream) const noexcept
{
    if (stream >= mStreamCount)
    {
        return {};
    }
    const WorldDataBufferView view = GetStream(stream);
    return
    {
        .Device = mDevice,
        .Buffer = view.Buffer,
        .ByteSize = view.ByteSize,
        .Target = view.LayoutKey.Target,
        .LayoutDigest = view.LayoutKey.Digest,
        .Stride = view.Stride,
        .Capacity = view.Capacity,
        .ActiveCount = view.ActiveCount,
        .Revision = view.Version,
        .Activation = view.Activation,
    };
}

const WorldSceneInputVersion& WorldDataSnapshot::GetSceneInput(WorldSceneInput input) const noexcept
{
    return mSceneInputs[static_cast<usize>(input)];
}

bool WorldDataSnapshot::FindRow(usize stream, std::string_view key, usize& outRow) const noexcept
{
    return GetOwners(GetStream(stream)).FindRow(key, outRow);
}

bool WorldDataSnapshot::FindRows(usize stream, std::string_view key, WorldDataRange& outRows) const noexcept
{
    return GetOwners(GetStream(stream)).FindRows(key, outRows);
}

bool WorldDataSnapshot::FindElement(usize stream, const WorldElementId& element, usize& outRow) const noexcept
{
    return GetOwners(GetStream(stream)).FindElement(element, outRow);
}
} // namespace ludus::runtime::world_data
