#pragma once

#include "main_shaders/wave_fft_capture_layout.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/graphics/renderer/render_graph_capture.hpp>

namespace ludus::test::wave_fft
{
using namespace foundation;
namespace renderer = graphics::renderer;

inline constexpr uint32 EXTENT = LUDUS_FFT_CAPTURE_EXTENT;
inline constexpr usize CAPTURE_PIXEL_COUNT = usize{EXTENT} * EXTENT;
inline constexpr float32 SCREEN_SHIFT_WORLD = LUDUS_FFT_CAPTURE_SHIFT_WORLD;
inline constexpr float64 FIELD_ENCODING_SCALE = LUDUS_FFT_CAPTURE_COMPONENT_SCALE;
inline constexpr usize VERTEX_COUNT = 4;
inline constexpr usize INDEX_COUNT = 6;
inline constexpr uint32 UPPER_RIGHT_INDEX = VERTEX_COUNT - 1;
inline constexpr float32 LEFT_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_LEFT_WORLD);
inline constexpr float32 BOTTOM_WORLD = static_cast<float32>(LUDUS_FFT_CAPTURE_BOTTOM_WORLD);
inline constexpr float32 DEPTH_WORLD = LUDUS_FFT_CAPTURE_DEPTH_WORLD;
inline constexpr float32 OUTER_EDGE_WORLD = LUDUS_FFT_CAPTURE_OUTER_EDGE_WORLD;
inline constexpr StaticArray<math::Vector3, VERTEX_COUNT> POSITIONS_WORLD{{
    {LEFT_WORLD, BOTTOM_WORLD, DEPTH_WORLD},
    {OUTER_EDGE_WORLD, BOTTOM_WORLD, DEPTH_WORLD},
    {LEFT_WORLD, OUTER_EDGE_WORLD, DEPTH_WORLD},
    {OUTER_EDGE_WORLD, OUTER_EDGE_WORLD, DEPTH_WORLD},
}};
inline constexpr StaticArray<uint32, INDEX_COUNT> INDICES{{0, 1, 2, 1, UPPER_RIGHT_INDEX, 2}};

// Binary64 direct DFT result, independently checked by the renderer oracle fixture.
inline constexpr math::Vector3d APERTURE_FIELD_POWER{0.7836845495330502, -0.10882390501069511, 0.6260041154785965};
inline constexpr math::Vector3d OPEN_FIELD_POWER{1, 0, 1};
// The capture reads the float32 Accumulate buffer before the display target.
inline constexpr float64 CAPTURE_TOLERANCE = 8e-5;

LUDUS_INLINE renderer::ViewDescription MakeView()
{
    renderer::ViewDescription view;
    view.OrthographicCamera = true;
    return view;
}

LUDUS_INLINE math::Vector3d DecodeFieldPower(const renderer::RenderGraphCapturePixel& pixel)
{
    return {static_cast<float64>(pixel.Mean.X) / FIELD_ENCODING_SCALE - 1,
            static_cast<float64>(pixel.Mean.Y) / FIELD_ENCODING_SCALE - 1,
            static_cast<float64>(pixel.Mean.Z)};
}

inline bool IsCaptureMatched(BorrowedView<const renderer::RenderGraphCapturePixel> pixels, math::Vector3d expected)
{
    if (pixels.GetSize() != CAPTURE_PIXEL_COUNT)
    {
        return false;
    }
    for (const renderer::RenderGraphCapturePixel& pixel : pixels)
    {
        const math::Vector3d actual = DecodeFieldPower(pixel);
        if (pixel.Samples != 1 || math::IsFinite(actual) == false ||
            math::Abs(actual.X - expected.X) > CAPTURE_TOLERANCE ||
            math::Abs(actual.Y - expected.Y) > CAPTURE_TOLERANCE ||
            math::Abs(actual.Z - expected.Z) > CAPTURE_TOLERANCE)
        {
            return false;
        }
    }
    return true;
}
} // namespace ludus::test::wave_fft
