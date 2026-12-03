#pragma once

#include "internal/world_surface_bake.h"

namespace ludus::editor::testing
{
struct PositiveZProbeSample final
{
    foundation::float32 Irradiance = 0;
    bool HasCoverage = false;
};

// CPU evaluation of red irradiance and visibility for a receiver facing +Z.
[[nodiscard]] PositiveZProbeSample EvaluatePositiveZProbeSample(const WorldProbeAtlas& atlas,
                                                                const graphics::renderer::GiProbeGrid& grid,
                                                                foundation::math::Vector3 positionWorld);
} // namespace ludus::editor::testing
