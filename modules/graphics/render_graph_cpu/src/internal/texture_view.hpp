#pragma once

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/render_graph_format/cpu_artifact.h>

#include <ludus/graphics/render_graph_cpu/texture.hpp>

#include "shader_abi.hpp"
#include "texel_codec.hpp"

namespace ludus::graphics::render_graph_cpu::internal
{
/// Texture events that the calling thread recorded while it ran shader code.
struct TextureEvents final
{
    foundation::uint32 OutsideTexelCount = 0;
    foundation::uint32 UnsupportedOperationCount = 0;
};

/// Return and clear the calling thread's texture events.
[[nodiscard]] TextureEvents TakeTextureEvents() noexcept;

/// Read-only texture over one encoded version. Workers share one view; every call is const with respect to it.
class SampledTextureView final : public ShaderTexture
{
public:
    /// Bind encoded levels that outlive the dispatch.
    void Bind(const CpuTextureDescription& description, const foundation::uint8* data) noexcept;

    ShaderTextureDimensions GetDimensions(int level) noexcept override;
    void
    Load(const foundation::int32* location, void* destination, foundation::usize destinationBytes) noexcept override;
    void Sample(ShaderSampler sampler,
                const foundation::float32* location,
                void* destination,
                foundation::usize destinationBytes) noexcept override;
    void SampleLevel(ShaderSampler sampler,
                     const foundation::float32* location,
                     foundation::float32 level,
                     void* destination,
                     foundation::usize destinationBytes) noexcept override;

private:
    using FloatTexel =
        foundation::StaticArray<foundation::float32, content::render_graph_format::MAX_CPU_TEXEL_COMPONENTS>;

    [[nodiscard]] TexelWords
    decode(foundation::uint32 x, foundation::uint32 y, foundation::uint32 level) const noexcept;
    [[nodiscard]] FloatTexel sampleOneLevel(const CpuSamplerDescription& sampler,
                                            const foundation::float32* location,
                                            foundation::uint32 level) const noexcept;

    CpuTextureDescription mDescription;
    foundation::StaticArray<foundation::usize, MAX_CPU_TEXTURE_LEVELS> mLevelOffsets{};
    const foundation::uint8* mDataOrNull = nullptr;
};

/// Read/write texture over working storage that holds the shader's own texel type.
class StorageTextureView final : public ShaderStorageTexture
{
public:
    /// Bind level-zero working texels of componentCount 32-bit words that outlive the dispatch.
    void Bind(const CpuTextureDescription& description,
              foundation::uint32 componentCount,
              foundation::uint8* texels) noexcept;

    ShaderTextureDimensions GetDimensions(int level) noexcept override;
    void
    Load(const foundation::int32* location, void* destination, foundation::usize destinationBytes) noexcept override;
    void Sample(ShaderSampler sampler,
                const foundation::float32* location,
                void* destination,
                foundation::usize destinationBytes) noexcept override;
    void SampleLevel(ShaderSampler sampler,
                     const foundation::float32* location,
                     foundation::float32 level,
                     void* destination,
                     foundation::usize destinationBytes) noexcept override;
    void* GetTexel(const foundation::uint32* location) noexcept override;

private:
    foundation::uint32 mWidth = 0;
    foundation::uint32 mHeight = 0;
    foundation::uint32 mTexelBytes = 0;
    foundation::uint8* mTexelsOrNull = nullptr;
};

/// Decode level zero of an encoded texture into working texels.
void DecodeStorageTexels(const CpuTextureDescription& description,
                         foundation::uint32 componentCount,
                         const foundation::uint8* encoded,
                         foundation::uint8* texels) noexcept;
/// Encode working texels into level zero. Other levels keep their bytes.
void EncodeStorageTexels(const CpuTextureDescription& description,
                         foundation::uint32 componentCount,
                         const foundation::uint8* texels,
                         foundation::uint8* encoded) noexcept;
} // namespace ludus::graphics::render_graph_cpu::internal
