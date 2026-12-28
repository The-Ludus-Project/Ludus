#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/math/vector.hpp>

namespace ludus::renderer_tests::brush
{
using namespace foundation;

inline constexpr float32 WIDE_ALPHA = 0.7F;
inline constexpr float32 NARROW_ALPHA = 0.25F;
inline constexpr float32 ROUGHNESS = 0.5F;
inline constexpr float32 LEFT = 0.5F;
inline constexpr float32 RIGHT = 0.9F;
inline constexpr float32 HALF_HEIGHT = 0.2F;
inline constexpr float64 VIEW_STEP = 20;
inline constexpr float64 BRUSH_STEP = 30;
inline constexpr usize VIEW_COUNT = 3;
inline constexpr StaticArray<float64, VIEW_COUNT> VIEWS{{0, 45, 75}};
struct Brush
{
    float64 Degrees;
    bool IsMirrored = false;
    bool IsEqual = false;
};
inline constexpr usize AXIS_COUNT = 4;
inline constexpr usize BRUSH_COUNT = AXIS_COUNT + 1;
// The signed bitangent reverses the diagonal. The last column is the equal-width control.
inline constexpr StaticArray<Brush, BRUSH_COUNT> BRUSHES{{{0}, {45}, {90}, {45, true}, {45, false, true}}};
using Sweep = StaticArray<float64, BRUSH_COUNT>;

[[nodiscard]] float64 IntegrateRectangle(float64 viewDegrees, Brush brush, usize side);
[[nodiscard]] float64 MeasureAxis(const Sweep& values);

inline constexpr usize VIEW_ROWS = 5;
inline constexpr usize BRUSH_COLUMNS = 4;
struct Cell
{
    math::Vector4 Shape;
    math::Vector4 OffsetAndNorm;
};
using Table = StaticArray<Cell, VIEW_ROWS * BRUSH_COLUMNS>;
[[nodiscard]] Table FitTable();
[[nodiscard]] float64
ComputeDirectionalResidual(const Table& table, Brush sample, float64 viewDegrees, bool shouldUseFit);
[[nodiscard]] float64 Predict(const Table& table, Brush brush, float64 viewDegrees, bool shouldUseFit);
} // namespace ludus::renderer_tests::brush
