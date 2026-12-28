#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::graphics::renderer
{
struct ViewDescription;
namespace internal
{
// Bounds the physical pixel displacement of a metre inside the supplied world box.
// A box reaching the eye plane has no finite bound and must retain full detail.
[[nodiscard]] bool TryGetPixelScale(foundation::math::Vector3d minimumWorld,
                                    foundation::math::Vector3d maximumWorld,
                                    const ViewDescription& view,
                                    foundation::float64& outPixelsPerMetre) noexcept;
} // namespace internal
} // namespace ludus::graphics::renderer
