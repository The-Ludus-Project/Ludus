#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/analytic_surface.hpp>
#include <ludus/graphics/renderer/virtual_detector.hpp>

#include "wave_edge_diffraction.h"

// The detector's scene words, and the pieces of its CPU reference that tests drive directly.
namespace ludus::graphics::renderer::internal
{
/// Words that scene_detector.slang TryGetSceneDetector reads (virtual_detector_layout.h).
using VirtualDetectorWords = StaticArray<math::Vector4, LUDUS_DETECTOR_SCENE_WORDS>;
/// Encode a valid detector and its resolved source for the shader.
[[nodiscard]] VirtualDetectorWords PackVirtualDetector(const VirtualDetector& detector,
                                                       const VirtualDetectorSource& source) noexcept;
/// The thin, unbounded UTD edge of an analytic screen's edge, whose one face lies on the opaque side.
[[nodiscard]] UtdEdge MakeScreenEdge(const AnalyticEdge& edge) noexcept;
} // namespace ludus::graphics::renderer::internal
