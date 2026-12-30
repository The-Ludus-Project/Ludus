#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <ludus/content/procedural/garment/collar.h>
#include <ludus/physics/garment/collar.h>

namespace ludus::world_demo::collar
{
using namespace physics::garment;
using namespace content::procedural;
inline constexpr uint32 REACH_TICKS = 120;
inline constexpr uint32 BENT_TICK = REACH_TICKS / 2;
inline constexpr usize RENDER_SIDE = 2 * content::garment_format::SIDE - 1;
inline constexpr usize BUTTON = RENDER_SIDE + RENDER_SIDE / 2;
inline constexpr usize TRIM = (RENDER_SIDE - 2) * RENDER_SIDE;
inline constexpr float64 TICK_SECONDS = 1.0 / REACH_TICKS;
using RenderPanel = foundation::StaticArray<CollarSample, RENDER_SIDE * RENDER_SIDE>;

inline constexpr float64 STRETCH_LIMIT = 0.04;

struct CollarFit final
{
    float64 Left = 0;
    float64 Right = 0;
    float64 Mean = 0;
    float64 SeamOpening = 0;
};

struct CollarMesh final
{
    RenderPanel Lining{};
    RenderPanel Shell{};
    CollarFit Fit;
};

[[nodiscard]] CollarPattern MakeStormCollar() noexcept;
[[nodiscard]] CollarStep EvaluateReach(uint32 tick, bool hasLocalLoad = false) noexcept;
[[nodiscard]] bool TryPublishMesh(const CollarPlayback& player, CollarMesh& outMesh) noexcept;
[[nodiscard]] bool TryPreviewReach(uint32 tick,
                                   CollarLevel level,
                                   CollarPlayback& inoutPlayer,
                                   CollarMesh& outMesh,
                                   bool hasLocalLoad = false) noexcept;
} // namespace ludus::world_demo::collar
