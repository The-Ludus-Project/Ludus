#pragma once

#include <ludus/foundation/base/types.h>

namespace ludus::depth_separation_fixture
{
using namespace foundation;

inline constexpr uint32 WIDTH = 1280;
inline constexpr uint32 HEIGHT = 720;
inline constexpr uint32 SAMPLE_X = WIDTH / 2;
inline constexpr uint32 SAMPLE_Y = HEIGHT / 2;
inline constexpr usize COLOR_BYTES = 4;
inline constexpr usize CAMERA_MATRIX_COLUMNS = 4;
inline constexpr usize CAMERA_COLUMN_FLOATS = 4;
inline constexpr usize CAMERA_VECTOR_FLOATS = 3;
inline constexpr usize CAMERA_FLOATS = CAMERA_MATRIX_COLUMNS * CAMERA_COLUMN_FLOATS + 2 * CAMERA_VECTOR_FLOATS;
inline constexpr float32 REAR_CENTRE_METRES = 120;
inline constexpr float32 FRONT_CENTRE_METRES = 119.999F;
inline constexpr uint8 MINIMUM_WINNER_CHANNEL = 32;
} // namespace ludus::depth_separation_fixture
