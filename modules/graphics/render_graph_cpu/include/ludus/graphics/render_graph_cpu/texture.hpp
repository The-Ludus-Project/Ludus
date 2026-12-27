#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/status.hpp>

namespace ludus::graphics::render_graph_cpu
{
/// @brief Largest width or height of a host texture in texels.
inline constexpr foundation::uint32 MAX_CPU_TEXTURE_EXTENT = 16384;
/// @brief Levels of a complete mip chain at MAX_CPU_TEXTURE_EXTENT.
inline constexpr foundation::uint32 MAX_CPU_TEXTURE_LEVELS = 15;

/// @brief Immutable shape and encoding of one two-dimensional host texture.
struct CpuTextureDescription final
{
    /// Encoded texel representation; Unknown is invalid.
    content::render_graph_format::CpuTextureFormat Format = content::render_graph_format::CpuTextureFormat::Rgba8Unorm;
    foundation::uint32 Width = 0;      ///< Level-zero width, 1 to MAX_CPU_TEXTURE_EXTENT texels.
    foundation::uint32 Height = 0;     ///< Level-zero height, 1 to MAX_CPU_TEXTURE_EXTENT texels.
    foundation::uint32 LevelCount = 1; ///< Stored mip levels, at most the complete chain of the extent.
};

/// @brief Texel selection inside one level.
enum class CpuSamplerFilter : foundation::uint8
{
    Nearest, ///< The texel that contains the coordinate.
    Linear,  ///< Bilinear interpolation of decoded texels.
};

/// @brief Coordinate handling outside [0, 1).
enum class CpuSamplerAddress : foundation::uint8
{
    Clamp,  ///< Use the edge texel.
    Repeat, ///< Repeat at integer coordinates.
};

/// @brief Mip level selection.
enum class CpuSamplerMipFilter : foundation::uint8
{
    None,    ///< Always level zero.
    Nearest, ///< The level nearest to the requested one.
    Linear,  ///< Interpolate the two neighboring levels.
};

/// @brief Sampler state, matching the portable raster sampler of GraphicsRhi without depending on it.
/// Weights use binary32 arithmetic; a GPU may quantize them, so filtered results need a numerical tolerance.
struct CpuSamplerDescription final
{
    CpuSamplerFilter Filter = CpuSamplerFilter::Nearest;            ///< Filtering inside one level.
    CpuSamplerMipFilter MipFilter = CpuSamplerMipFilter::None;      ///< Filtering between levels.
    CpuSamplerAddress HorizontalAddress = CpuSamplerAddress::Clamp; ///< Handling of the first coordinate.
    CpuSamplerAddress VerticalAddress = CpuSamplerAddress::Clamp;   ///< Handling of the second coordinate.
    foundation::float32 MinimumLevel = 0;                           ///< Finite lower clamp of the requested level.
    /// Finite upper clamp, at least MinimumLevel; stored levels clamp it further.
    foundation::float32 MaximumLevel = static_cast<foundation::float32>(MAX_CPU_TEXTURE_LEVELS);
};

/// @brief Return the encoded bytes of one texel, or zero for an unknown format.
/// @param format Encoded texture representation.
[[nodiscard]] foundation::uint32 GetCpuTexelBytes(content::render_graph_format::CpuTextureFormat format) noexcept;

/// @brief Compute the encoded bytes of all levels: tightly packed rows, level zero first.
/// @param description Texture shape and format to validate.
/// @param outByteExtent Total bytes; unchanged on failure.
/// @return Success, or InvalidArgument for an unknown format, zero or oversized extent, or level count beyond the
/// complete chain.
[[nodiscard]] CpuGraphStatus TryGetCpuTextureByteExtent(const CpuTextureDescription& description,
                                                        foundation::usize& outByteExtent) noexcept;
} // namespace ludus::graphics::render_graph_cpu
