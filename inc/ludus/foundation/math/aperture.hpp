#pragma once
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/vector.hpp>

// Thanks to Matt Pharr, Wenzel Jakob and Greg Humphreys, "Physically Based Rendering", 4th edition, sections 5.2.3,
// "The Thin Lens Model and Depth of Field", and A.5.1, "Sampling a Unit Disk",
// https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models, for the lens samples of a circular aperture. The
// regular polygon applies the same area-preserving square root to the triangle between the centre and one blade edge.
// aperture.slang is the shader port.

namespace ludus::foundation::math
{
/// Map two uniform samples to a uniformly distributed point of a unit camera aperture.
/// @param bladeCount Fewer than three blades is the unit disk. Otherwise the aperture is the regular polygon inscribed
/// in the unit circle with its first vertex on +X and the others counterclockwise.
/// @param sample Two samples in [0, 1). Other inputs give an unspecified point.
/// @return A point whose density is one over the aperture's area, never outside the unit circle by more than rounding.
/// @note No allocation or thread affinity. aperture.slang evaluates the same operations; GPU sines and cosines may
/// round differently.
[[nodiscard]] Vector2 SampleUnitAperture(uint32 bladeCount, const Vector2& sample) noexcept;
} // namespace ludus::foundation::math
