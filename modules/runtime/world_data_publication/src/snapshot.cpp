#include <ludus/runtime/world_data_publication/snapshot.hpp>

#include <ludus/foundation/base/core.h>

#include "internal/stream.hpp"

namespace ludus::runtime::world_data
{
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
    };
}

const WorldSceneInputVersion& WorldDataSnapshot::GetSceneInput(WorldSceneInput input) const noexcept
{
    return mSceneInputs[static_cast<usize>(input)];
}

bool WorldDataSnapshot::FindRow(usize stream, std::string_view key, usize& outRow) const noexcept
{
    WorldDataRecords records;
    records.Members = GetStream(stream).Members;
    return records.FindRow(key, outRow);
}
} // namespace ludus::runtime::world_data
