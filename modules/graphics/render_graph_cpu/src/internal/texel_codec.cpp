#include "texel_codec.hpp"

#include <ludus/foundation/base/byte_order.hpp>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/half_float.hpp>

#include <cstring>

namespace ludus::graphics::render_graph_cpu::internal
{
using namespace content::render_graph_format;
using foundation::BorrowedView;
using foundation::float32;
using foundation::uint16;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;

namespace
{
constexpr uint32 ALPHA_CHANNEL = 3;
constexpr float32 UNORM8_MAXIMUM = 255.0F;
constexpr float32 ROUNDING_OFFSET = 0.5F;

[[nodiscard]] uint8 EncodeUnorm8(float32 value) noexcept
{
    // The negated comparison also sends NaN to zero.
    if ((value > 0.0F) == false)
    {
        return 0;
    }
    return value >= 1.0F ? static_cast<uint8>(UNORM8_MAXIMUM)
                         : static_cast<uint8>(value * UNORM8_MAXIMUM + ROUNDING_OFFSET);
}

template <typename ValueType>
[[nodiscard]] ValueType LoadValue(const uint8* source, uint32 channel) noexcept
{
    ValueType value = 0;
    [[maybe_unused]] const bool isRead = foundation::TryReadLittleEndian(
        BorrowedView<const uint8>(source + channel * sizeof(ValueType), sizeof(ValueType)),
        value);
    LUDUS_ASSERT(isRead == true);
    return value;
}

template <typename ValueType>
void StoreValue(ValueType value, uint8* destination, uint32 channel) noexcept
{
    [[maybe_unused]] const bool isWritten = foundation::TryWriteLittleEndian(
        value,
        BorrowedView<uint8>(destination + channel * sizeof(ValueType), sizeof(ValueType)));
    LUDUS_ASSERT(isWritten == true);
}
} // namespace

float32 GetFloat(uint32 bits) noexcept
{
    float32 value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

uint32 GetBits(float32 value) noexcept
{
    uint32 bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

CpuComponentType GetComponentType(CpuTextureFormat format) noexcept
{
    switch (format)
    {
        case CpuTextureFormat::Unknown:
            return CpuComponentType::None;
        case CpuTextureFormat::R32Uint:
        case CpuTextureFormat::Rgba32Uint:
            return CpuComponentType::Uint32;
        case CpuTextureFormat::Rgba8Unorm:
        case CpuTextureFormat::Rgba16Float:
        case CpuTextureFormat::Rgba32Float:
        case CpuTextureFormat::R32Float:
        case CpuTextureFormat::Depth32Float:
            return CpuComponentType::Float32;
    }
    return CpuComponentType::None;
}

uint32 GetChannelCount(CpuTextureFormat format) noexcept
{
    switch (format)
    {
        case CpuTextureFormat::Unknown:
            return 0;
        case CpuTextureFormat::R32Float:
        case CpuTextureFormat::R32Uint:
        case CpuTextureFormat::Depth32Float:
            return 1;
        case CpuTextureFormat::Rgba8Unorm:
        case CpuTextureFormat::Rgba16Float:
        case CpuTextureFormat::Rgba32Float:
        case CpuTextureFormat::Rgba32Uint:
            return MAX_CPU_TEXEL_COMPONENTS;
    }
    return 0;
}

TexelWords DecodeTexel(CpuTextureFormat format, const uint8* source) noexcept
{
    TexelWords texel{};
    texel[ALPHA_CHANNEL] = GetComponentType(format) == CpuComponentType::Uint32 ? 1U : GetBits(1.0F);
    const uint32 channelCount = GetChannelCount(format);
    for (uint32 channel = 0; channel < channelCount; ++channel)
    {
        if (format == CpuTextureFormat::Rgba8Unorm)
        {
            texel[channel] = GetBits(static_cast<float32>(source[channel]) / UNORM8_MAXIMUM);
        }
        else if (format == CpuTextureFormat::Rgba16Float)
        {
            texel[channel] = GetBits(foundation::math::DecodeHalfFloat(LoadValue<uint16>(source, channel)));
        }
        else
        {
            texel[channel] = LoadValue<uint32>(source, channel);
        }
    }
    return texel;
}

void EncodeTexel(CpuTextureFormat format, const TexelWords& texel, uint8* destination) noexcept
{
    const uint32 channelCount = GetChannelCount(format);
    for (uint32 channel = 0; channel < channelCount; ++channel)
    {
        if (format == CpuTextureFormat::Rgba8Unorm)
        {
            destination[channel] = EncodeUnorm8(GetFloat(texel[channel]));
        }
        else if (format == CpuTextureFormat::Rgba16Float)
        {
            StoreValue(foundation::math::EncodeHalfFloat(GetFloat(texel[channel])), destination, channel);
        }
        else
        {
            StoreValue(texel[channel], destination, channel);
        }
    }
}
} // namespace ludus::graphics::render_graph_cpu::internal
