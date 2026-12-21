#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/complex.hpp>
#include <ludus/graphics/renderer/wave_tracing.hpp>

namespace ludus::graphics::renderer::internal
{
// Preserve the installed WaveField aggregate and its C++ linkage. Only the boundary knows both representations.
[[nodiscard]] LUDUS_INLINE constexpr foundation::math::Complex64 ToComplex(WaveField field) noexcept
{
    return {field.Real, field.Imaginary};
}
[[nodiscard]] LUDUS_INLINE constexpr WaveField ToWaveField(foundation::math::Complex64 value) noexcept
{
    return {value.Real, value.Imaginary};
}
[[nodiscard]] LUDUS_INLINE constexpr WaveField AddFields(WaveField first, WaveField second) noexcept
{
    return ToWaveField(foundation::math::AddComplex(ToComplex(first), ToComplex(second)));
}
[[nodiscard]] LUDUS_INLINE constexpr WaveField SubtractFields(WaveField first, WaveField second) noexcept
{
    return ToWaveField(foundation::math::SubtractComplex(ToComplex(first), ToComplex(second)));
}
[[nodiscard]] LUDUS_INLINE constexpr WaveField MultiplyFields(WaveField first, WaveField second) noexcept
{
    return ToWaveField(foundation::math::MultiplyComplex(ToComplex(first), ToComplex(second)));
}
[[nodiscard]] LUDUS_INLINE constexpr WaveField ScaleField(WaveField field, foundation::float64 scale) noexcept
{
    return ToWaveField(foundation::math::ScaleComplex(ToComplex(field), scale));
}
[[nodiscard]] LUDUS_INLINE WaveField MakePhase(foundation::float64 phase) noexcept
{
    return ToWaveField(foundation::math::MakeComplexPolar(1.0, phase));
}
[[nodiscard]] LUDUS_INLINE constexpr foundation::float64 GetFieldPower(WaveField field) noexcept
{
    return foundation::math::ComputeComplexSquaredMagnitude(ToComplex(field));
}
} // namespace ludus::graphics::renderer::internal
