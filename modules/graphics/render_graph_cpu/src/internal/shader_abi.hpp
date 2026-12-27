#pragma once

// Binary interface that Slang's C++ target expects of textures and samplers.
//
// Thanks to the Slang contributors, "Slang CPU Target Support" (docs/cpu-target.md) and
// prelude/slang-cpp-types.h, release v2026.1.2, https://github.com/shader-slang/slang, Apache-2.0 WITH
// LLVM-exception. These declarations restate the prelude's TextureDimensions, SamplerState, ITexture and IRWTexture
// member order, because a compiled kernel calls them through its own copy of that virtual interface. Names follow
// Ludus conventions and every implementation is original. A change of the pinned Slang release must recheck this file
// and advance CPU_ADAPTER_VERSION.

#include <ludus/foundation/base/types.h>

namespace ludus::graphics::render_graph_cpu::internal
{
/// Slang's SLANG_TEXTURE_2D resource shape.
inline constexpr foundation::uint32 SHADER_TEXTURE_2D_SHAPE = 2;

struct ShaderTextureDimensions final
{
    foundation::uint32 Shape = SHADER_TEXTURE_2D_SHAPE;
    foundation::uint32 Width = 0;
    foundation::uint32 Height = 0;
    foundation::uint32 Depth = 0;
    foundation::uint32 LevelCount = 0;
    foundation::uint32 ArrayElementCount = 0;
};

/// Passed by value in shader calls. State is the pointer that the executor stored in the globals block.
struct ShaderSampler final
{
    const void* StateOrNull = nullptr;
};

// The kernel calls these members by virtual table position. Do not reorder, add or remove one.
class ShaderTexture
{
public:
    virtual ShaderTextureDimensions GetDimensions(int level) noexcept = 0;
    virtual void
    Load(const foundation::int32* location, void* destination, foundation::usize destinationBytes) noexcept = 0;
    virtual void Sample(ShaderSampler sampler,
                        const foundation::float32* location,
                        void* destination,
                        foundation::usize destinationBytes) noexcept = 0;
    virtual void SampleLevel(ShaderSampler sampler,
                             const foundation::float32* location,
                             foundation::float32 level,
                             void* destination,
                             foundation::usize destinationBytes) noexcept = 0;

protected:
    ShaderTexture() noexcept = default;
    ShaderTexture(const ShaderTexture&) noexcept = default;
    ShaderTexture& operator=(const ShaderTexture&) noexcept = default;
    // Nonvirtual: a virtual destructor would add table entries that the kernel does not have.
    ~ShaderTexture() noexcept = default;
};

class ShaderStorageTexture : public ShaderTexture
{
public:
    virtual void* GetTexel(const foundation::uint32* location) noexcept = 0;

protected:
    ShaderStorageTexture() noexcept = default;
    ShaderStorageTexture(const ShaderStorageTexture&) noexcept = default;
    ShaderStorageTexture& operator=(const ShaderStorageTexture&) noexcept = default;
    ~ShaderStorageTexture() noexcept = default;
};

/// Global slot of a structured or raw buffer.
struct ShaderBufferSlot final
{
    const void* DataOrNull = nullptr;
    foundation::usize Count = 0;
};
} // namespace ludus::graphics::render_graph_cpu::internal
