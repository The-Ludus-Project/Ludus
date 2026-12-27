#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Decoded texel: four binary32 bit patterns or four unsigned integers, as the format's component type states.
using TexelWords = foundation::StaticArray<foundation::uint32, content::render_graph_format::MAX_CPU_TEXEL_COMPONENTS>;

[[nodiscard]] content::render_graph_format::CpuComponentType
GetComponentType(content::render_graph_format::CpuTextureFormat format) noexcept;
/// Channels that the encoded format stores.
[[nodiscard]] foundation::uint32 GetChannelCount(content::render_graph_format::CpuTextureFormat format) noexcept;
/// Decode one little-endian texel. Missing channels become zero, and a missing fourth channel becomes one.
[[nodiscard]] TexelWords DecodeTexel(content::render_graph_format::CpuTextureFormat format,
                                     const foundation::uint8* source) noexcept;
/// Encode one texel. Normalized channels clamp to [0, 1] and round to nearest; NaN becomes zero.
void EncodeTexel(content::render_graph_format::CpuTextureFormat format,
                 const TexelWords& texel,
                 foundation::uint8* destination) noexcept;

[[nodiscard]] foundation::float32 GetFloat(foundation::uint32 bits) noexcept;
[[nodiscard]] foundation::uint32 GetBits(foundation::float32 value) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
