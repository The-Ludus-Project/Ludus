#include "texture_view.hpp"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <cstring>

namespace ludus::graphics::render_graph_cpu::internal
{
using namespace content::render_graph_format;
using foundation::float32;
using foundation::float64;
using foundation::int32;
using foundation::uint32;
using foundation::uint8;
using foundation::usize;
namespace math = foundation::math;

namespace
{
constexpr uint32 WORD_BYTES = sizeof(uint32);
constexpr float64 TEXEL_CENTER = 0.5;

#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(push)
// C4324 describes the deliberate padding that aligns the discarded store target for shader vectors.
#    pragma warning(disable : 4324)
#endif
struct ThreadState final
{
    TextureEvents Events;
    /// Discards stores outside a storage texture. Loads through it read zeros.
    alignas(CPU_BINDING_ALIGNMENT) uint32 Outside[MAX_CPU_TEXEL_COMPONENTS] = {};
};
#if defined(LUDUS_COMPILER_MSVC)
#    pragma warning(pop)
#endif

constinit thread_local ThreadState gThreadState{};

[[nodiscard]] uint32 GetLevelExtent(uint32 extent, uint32 level) noexcept
{
    const uint32 reduced = extent >> level;
    return reduced == 0 ? 1U : reduced;
}

void CopyTexel(const TexelWords& texel, void* destination, usize destinationBytes) noexcept
{
    // The executor binds only texel types of one to four 32-bit components.
    LUDUS_ASSERT(destinationBytes <= sizeof(texel));
    std::memcpy(destination, texel.GetData(), destinationBytes);
}

void RecordUnsupported(void* destination, usize destinationBytes) noexcept
{
    ++gThreadState.Events.UnsupportedOperationCount;
    std::memset(destination, 0, destinationBytes);
}

/// Map an unbounded texel position to a stored texel.
[[nodiscard]] uint32 ResolveTexel(float64 position, CpuSamplerAddress address, uint32 extent) noexcept
{
    const float64 size = static_cast<float64>(extent);
    float64 resolved = position;
    if (address == CpuSamplerAddress::Repeat)
    {
        resolved = position - math::Floor(position / size) * size;
    }
    // Rounding of a huge position can still leave the range, so clamp both modes.
    return static_cast<uint32>(math::Clamp(resolved, 0.0, size - 1.0));
}

/// Treat a nonfinite coordinate as zero, so a conversion to an integer is always defined.
[[nodiscard]] float64 GetFiniteCoordinate(float32 value) noexcept
{
    return math::IsFinite(value) == true ? static_cast<float64>(value) : 0.0;
}
} // namespace

TextureEvents TakeTextureEvents() noexcept
{
    const TextureEvents events = gThreadState.Events;
    gThreadState.Events = {};
    return events;
}

void SampledTextureView::Bind(const CpuTextureDescription& description, const uint8* data) noexcept
{
    mDescription = description;
    mDataOrNull = data;
    const usize texelBytes = GetCpuTexelBytes(description.Format);
    usize offset = 0;
    for (uint32 level = 0; level < description.LevelCount; ++level)
    {
        mLevelOffsets[level] = offset;
        offset +=
            usize{GetLevelExtent(description.Width, level)} * GetLevelExtent(description.Height, level) * texelBytes;
    }
}

ShaderTextureDimensions SampledTextureView::GetDimensions(int level) noexcept
{
    ShaderTextureDimensions dimensions;
    dimensions.LevelCount = mDescription.LevelCount;
    // The prelude passes -1 for level zero.
    const uint32 selected = level < 0 ? 0U : static_cast<uint32>(level);
    if (selected < mDescription.LevelCount)
    {
        dimensions.Width = GetLevelExtent(mDescription.Width, selected);
        dimensions.Height = GetLevelExtent(mDescription.Height, selected);
    }
    return dimensions;
}

TexelWords SampledTextureView::decode(uint32 x, uint32 y, uint32 level) const noexcept
{
    const usize index = usize{y} * GetLevelExtent(mDescription.Width, level) + x;
    return DecodeTexel(mDescription.Format,
                       mDataOrNull + mLevelOffsets[level] + index * GetCpuTexelBytes(mDescription.Format));
}

void SampledTextureView::Load(const int32* location, void* destination, usize destinationBytes) noexcept
{
    // Two texel coordinates, then the mip level.
    const uint32 x = static_cast<uint32>(location[0]);
    const uint32 y = static_cast<uint32>(location[1]);
    const uint32 level = static_cast<uint32>(location[2]);
    if (level >= mDescription.LevelCount || x >= GetLevelExtent(mDescription.Width, level) ||
        y >= GetLevelExtent(mDescription.Height, level))
    {
        ++gThreadState.Events.OutsideTexelCount;
        std::memset(destination, 0, destinationBytes);
        return;
    }
    CopyTexel(decode(x, y, level), destination, destinationBytes);
}

void SampledTextureView::Sample(ShaderSampler /*sampler*/,
                                const float32* /*location*/,
                                void* destination,
                                usize destinationBytes) noexcept
{
    // Compute lanes have no derivatives, so there is no implicit level to select.
    RecordUnsupported(destination, destinationBytes);
}

SampledTextureView::FloatTexel SampledTextureView::sampleOneLevel(const CpuSamplerDescription& sampler,
                                                                  const float32* location,
                                                                  uint32 level) const noexcept
{
    const uint32 width = GetLevelExtent(mDescription.Width, level);
    const uint32 height = GetLevelExtent(mDescription.Height, level);
    const float64 x = GetFiniteCoordinate(location[0]) * width;
    const float64 y = GetFiniteCoordinate(location[1]) * height;
    FloatTexel result{};
    if (sampler.Filter == CpuSamplerFilter::Nearest)
    {
        const TexelWords texel = decode(ResolveTexel(math::Floor(x), sampler.HorizontalAddress, width),
                                        ResolveTexel(math::Floor(y), sampler.VerticalAddress, height),
                                        level);
        for (uint32 channel = 0; channel < MAX_CPU_TEXEL_COMPONENTS; ++channel)
        {
            result[channel] = GetFloat(texel[channel]);
        }
        return result;
    }
    const float64 left = math::Floor(x - TEXEL_CENTER);
    const float64 top = math::Floor(y - TEXEL_CENTER);
    const float32 horizontalWeight = static_cast<float32>(x - TEXEL_CENTER - left);
    const float32 verticalWeight = static_cast<float32>(y - TEXEL_CENTER - top);
    for (uint32 row = 0; row < 2; ++row)
    {
        const uint32 texelY = ResolveTexel(top + row, sampler.VerticalAddress, height);
        const float32 rowWeight = row == 0 ? 1.0F - verticalWeight : verticalWeight;
        for (uint32 column = 0; column < 2; ++column)
        {
            const uint32 texelX = ResolveTexel(left + column, sampler.HorizontalAddress, width);
            const float32 weight = rowWeight * (column == 0 ? 1.0F - horizontalWeight : horizontalWeight);
            // A zero weight must not spread an infinity or NaN from an unused neighbor.
            if (weight != 0.0F)
            {
                const TexelWords texel = decode(texelX, texelY, level);
                for (uint32 channel = 0; channel < MAX_CPU_TEXEL_COMPONENTS; ++channel)
                {
                    result[channel] += weight * GetFloat(texel[channel]);
                }
            }
        }
    }
    return result;
}

void SampledTextureView::SampleLevel(ShaderSampler sampler,
                                     const float32* location,
                                     float32 level,
                                     void* destination,
                                     usize destinationBytes) noexcept
{
    if (sampler.StateOrNull == nullptr || GetComponentType(mDescription.Format) != CpuComponentType::Float32)
    {
        RecordUnsupported(destination, destinationBytes);
        return;
    }
    const CpuSamplerDescription& state = *static_cast<const CpuSamplerDescription*>(sampler.StateOrNull);
    const float32 maximumLevel = static_cast<float32>(mDescription.LevelCount - 1U);
    float32 selectedLevel = math::IsNaN(level) == true ? 0.0F : level;
    selectedLevel = math::Clamp(selectedLevel, state.MinimumLevel, state.MaximumLevel);
    selectedLevel =
        state.MipFilter == CpuSamplerMipFilter::None ? 0.0F : math::Clamp(selectedLevel, 0.0F, maximumLevel);
    FloatTexel result{};
    if (state.MipFilter == CpuSamplerMipFilter::Linear)
    {
        const uint32 lower = static_cast<uint32>(selectedLevel);
        const float32 weight = selectedLevel - static_cast<float32>(lower);
        result = sampleOneLevel(state, location, lower);
        if (weight > 0.0F)
        {
            const FloatTexel upper = sampleOneLevel(state, location, lower + 1U);
            for (uint32 channel = 0; channel < MAX_CPU_TEXEL_COMPONENTS; ++channel)
            {
                result[channel] = (1.0F - weight) * result[channel] + weight * upper[channel];
            }
        }
    }
    else
    {
        result =
            sampleOneLevel(state, location, static_cast<uint32>(selectedLevel + static_cast<float32>(TEXEL_CENTER)));
    }
    TexelWords texel{};
    for (uint32 channel = 0; channel < MAX_CPU_TEXEL_COMPONENTS; ++channel)
    {
        texel[channel] = GetBits(result[channel]);
    }
    CopyTexel(texel, destination, destinationBytes);
}

void StorageTextureView::Bind(const CpuTextureDescription& description, uint32 componentCount, uint8* texels) noexcept
{
    mWidth = description.Width;
    mHeight = description.Height;
    mTexelBytes = componentCount * WORD_BYTES;
    mTexelsOrNull = texels;
}

ShaderTextureDimensions StorageTextureView::GetDimensions(int level) noexcept
{
    ShaderTextureDimensions dimensions;
    dimensions.LevelCount = 1;
    if (level <= 0)
    {
        dimensions.Width = mWidth;
        dimensions.Height = mHeight;
    }
    return dimensions;
}

void StorageTextureView::Load(const int32* location, void* destination, usize destinationBytes) noexcept
{
    // A read/write texture load passes two coordinates and no mip level.
    const uint32 texel[] = {static_cast<uint32>(location[0]), static_cast<uint32>(location[1])};
    LUDUS_ASSERT(destinationBytes <= mTexelBytes);
    std::memcpy(destination, GetTexel(texel), destinationBytes);
}

void StorageTextureView::Sample(ShaderSampler /*sampler*/,
                                const float32* /*location*/,
                                void* destination,
                                usize destinationBytes) noexcept
{
    RecordUnsupported(destination, destinationBytes);
}

void StorageTextureView::SampleLevel(ShaderSampler /*sampler*/,
                                     const float32* /*location*/,
                                     float32 /*level*/,
                                     void* destination,
                                     usize destinationBytes) noexcept
{
    RecordUnsupported(destination, destinationBytes);
}

void* StorageTextureView::GetTexel(const uint32* location) noexcept
{
    if (location[0] >= mWidth || location[1] >= mHeight)
    {
        ++gThreadState.Events.OutsideTexelCount;
        std::memset(gThreadState.Outside, 0, sizeof(gThreadState.Outside));
        return gThreadState.Outside;
    }
    return mTexelsOrNull + (usize{location[1]} * mWidth + location[0]) * mTexelBytes;
}

void DecodeStorageTexels(const CpuTextureDescription& description,
                         uint32 componentCount,
                         const uint8* encoded,
                         uint8* texels) noexcept
{
    const usize texelCount = usize{description.Width} * description.Height;
    const usize encodedBytes = GetCpuTexelBytes(description.Format);
    const usize texelBytes = usize{componentCount} * WORD_BYTES;
    for (usize index = 0; index < texelCount; ++index)
    {
        const TexelWords texel = DecodeTexel(description.Format, encoded + index * encodedBytes);
        std::memcpy(texels + index * texelBytes, texel.GetData(), texelBytes);
    }
}

void EncodeStorageTexels(const CpuTextureDescription& description,
                         uint32 componentCount,
                         const uint8* texels,
                         uint8* encoded) noexcept
{
    const usize texelCount = usize{description.Width} * description.Height;
    const usize encodedBytes = GetCpuTexelBytes(description.Format);
    const usize texelBytes = usize{componentCount} * WORD_BYTES;
    for (usize index = 0; index < texelCount; ++index)
    {
        TexelWords texel{};
        std::memcpy(texel.GetData(), texels + index * texelBytes, texelBytes);
        EncodeTexel(description.Format, texel, encoded + index * encodedBytes);
    }
}
} // namespace ludus::graphics::render_graph_cpu::internal
