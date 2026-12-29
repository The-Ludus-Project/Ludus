#pragma once

// Replays RT1 paths on the CPU over the scene that a render graph freezes, so graph suites can compare a template with
// the reference estimator at matched inputs. Test-only.

#include "../src/internal/reference_data.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer::testing
{
/// Trace one sample of one pixel to its end with the full-scan CPU oracle and return its raw linear radiance: emission,
/// direct and indirect light. An invalid scene, ray or contribution fails the test.
/// @param job Scene from BuildMaterialGraphRayScene.
[[nodiscard]] foundation::math::Vector3
TraceReferenceRadiance(const internal::ReferenceJob& job, foundation::uint32 pixel, foundation::uint32 sample);
} // namespace ludus::graphics::renderer::testing
