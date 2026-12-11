#pragma once

#include "shaders/play_layout.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

namespace ludus::graphics::rhi::mobile
{
using foundation::float32;
using foundation::uint32;
using foundation::usize;

inline constexpr usize PLAY_VERTEX_CAPACITY = LUDUS_MOBILE_PLAY_VERTEX_COUNT;
inline constexpr usize PLAY_TEXEL_COUNT = LUDUS_MOBILE_PLAY_TEXEL_COUNT;
inline constexpr usize PLAY_DRAW_CAPACITY = 40;

struct PlayVertex final
{
    float32 X = 0;
    float32 Y = 0;
    float32 U = 0;
    float32 V = 0;
};

// Matches the vec4/float4 and uvec4/uint4 shader layout. The tiny nearest
// texture is uniform data, so no image upload or descriptor lifetime is needed.
struct PlayDrawConstants final
{
    foundation::core::StaticArray<PlayVertex, PLAY_VERTEX_CAPACITY> Vertices{};
    foundation::core::StaticArray<uint32, PLAY_TEXEL_COUNT> Texels{};
};
static_assert(sizeof(PlayVertex) == PLAY_TEXEL_COUNT * sizeof(float32));
static_assert(sizeof(PlayDrawConstants) ==
              PLAY_VERTEX_CAPACITY * sizeof(PlayVertex) + PLAY_TEXEL_COUNT * sizeof(uint32));

struct PlayDraw final
{
    PlayDrawConstants Constants{};
    uint32 VertexCount = 0;
};

struct PlayFrame final
{
    foundation::core::StaticArray<PlayDraw, PLAY_DRAW_CAPACITY> Draws{};
    usize DrawCount = 0;
    foundation::uint64 Revision = 0;
};
} // namespace ludus::graphics::rhi::mobile
