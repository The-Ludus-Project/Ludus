#pragma once

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/containers/static_array.hpp>
#include <ludus/graphics/renderer/reference.hpp>

#include <cstdio>
#include <string>

// Shared only by the two test drivers. Each builds its own renderer from the saved World.
namespace groom_study
{
using namespace ludus::foundation;
namespace renderer = ludus::graphics::renderer;
inline constexpr uint32 WIDTH = 32;
inline constexpr uint32 HEIGHT = 4;
inline constexpr uint32 DEPTH = 8;
inline constexpr uint32 SAMPLES = 64;
inline constexpr usize SEED_COUNT = 4;
inline constexpr StaticArray<uint64, SEED_COUNT> SEEDS{{7, 31, 73, 103}};

/// Write host binary32 RGB in top-left row order, one total, sky, single-ID and multi-ID triple per pixel.
[[nodiscard]] inline bool WritePixels(const std::string& prefix,
                                      renderer::ReferenceTraversal traversal,
                                      uint64 seed,
                                      BorrowedView<const renderer::ReferencePixel> pixels)
{
    const std::string path = prefix + (traversal == renderer::ReferenceTraversal::GpuCompute ? "-gpu-" : "-cpu-") +
                             std::to_string(seed) + ".raw";
    std::FILE* fileOrNull = std::fopen(path.c_str(), "wb");
    if (fileOrNull == nullptr)
    {
        return false;
    }
    bool isComplete = pixels.GetSize() == usize{WIDTH} * HEIGHT;
    for (const renderer::ReferencePixel& pixel : pixels)
    {
        isComplete = isComplete == true && pixel.Samples == SAMPLES;
        for (const math::Vector3 rgb : {pixel.Radiance, pixel.Emission, pixel.Direct, pixel.Indirect})
        {
            for (const float32 value : {rgb.X, rgb.Y, rgb.Z})
            {
                isComplete = isComplete == true && std::fwrite(&value, sizeof(value), 1, fileOrNull) == 1;
            }
        }
    }
    return std::fclose(fileOrNull) == 0 && isComplete == true;
}
} // namespace groom_study
