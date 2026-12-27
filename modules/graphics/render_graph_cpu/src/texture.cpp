#include <ludus/graphics/render_graph_cpu/texture.hpp>

#include "internal/texel_codec.hpp"

namespace ludus::graphics::render_graph_cpu
{
using content::render_graph_format::CpuTextureFormat;
using foundation::uint32;
using foundation::uint64;
using foundation::usize;

namespace
{
[[nodiscard]] uint32 GetLargerExtent(const CpuTextureDescription& description) noexcept
{
    return description.Width > description.Height ? description.Width : description.Height;
}
} // namespace

uint32 GetCpuTexelBytes(CpuTextureFormat format) noexcept
{
    const uint32 channelCount = internal::GetChannelCount(format);
    switch (format)
    {
        case CpuTextureFormat::Rgba8Unorm:
            return channelCount;
        case CpuTextureFormat::Rgba16Float:
            return channelCount * sizeof(foundation::uint16);
        default:
            return channelCount * sizeof(uint32);
    }
}

CpuGraphStatus TryGetCpuTextureByteExtent(const CpuTextureDescription& description, usize& outByteExtent) noexcept
{
    const uint32 texelBytes = GetCpuTexelBytes(description.Format);
    if (texelBytes == 0 || description.Width == 0 || description.Height == 0 ||
        GetLargerExtent(description) > MAX_CPU_TEXTURE_EXTENT || description.LevelCount == 0 ||
        description.LevelCount > MAX_CPU_TEXTURE_LEVELS ||
        (GetLargerExtent(description) >> (description.LevelCount - 1U)) == 0)
    {
        return CpuGraphStatus::InvalidArgument;
    }
    // Two extents of at most 2^14 and 16-byte texels sum below 2^33 for a complete chain.
    uint64 byteExtent = 0;
    for (uint32 level = 0; level < description.LevelCount; ++level)
    {
        const uint32 width = description.Width >> level;
        const uint32 height = description.Height >> level;
        byteExtent += uint64{width == 0 ? 1U : width} * (height == 0 ? 1U : height) * texelBytes;
    }
    if (byteExtent > static_cast<usize>(-1))
    {
        return CpuGraphStatus::InvalidArgument;
    }
    outByteExtent = static_cast<usize>(byteExtent);
    return CpuGraphStatus::Success;
}
} // namespace ludus::graphics::render_graph_cpu
