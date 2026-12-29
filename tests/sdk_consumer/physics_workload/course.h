#pragma once

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/physics/collision/triangle_mesh.h>

namespace ludus::workload
{
using foundation::Array;
using foundation::float32;
using foundation::uint32;
using foundation::math::Vector3;
using physics::collision::TriangleMeshSource;
enum class Course
{
    Sparse,
    Dense,
    Corridor,
    Grouped,
    Broad
};
constexpr bool IsAngled(Course course) noexcept
{
    return course == Course::Corridor || course == Course::Grouped;
}

struct Geometry final
{
    Array<Vector3> Positions;
    Array<uint32> Indices;

    bool AddQuad(float32 start, float32 end, float32 low, float32 high, float32 offset, float32 slope) noexcept
    {
        const uint32 base = static_cast<uint32>(Positions.GetSize());
        return Positions.TryAdd({start, slope * start + offset, low}) == true &&
               Positions.TryAdd({end, slope * end + offset, low}) == true &&
               Positions.TryAdd({end, slope * end + offset, high}) == true &&
               Positions.TryAdd({start, slope * start + offset, high}) == true && Indices.TryAdd(base) == true &&
               Indices.TryAdd(base + 1) == true && Indices.TryAdd(base + 2) == true && Indices.TryAdd(base) == true &&
               Indices.TryAdd(base + 2) == true && Indices.TryAdd(base + 3) == true;
    }

    // Dense static environment and long tilted strips, inspired by Held, Klosowski and Mitchell,
    // "Real-Time Collision Detection for Motion Simulation within Complex Environments",
    // SIGGRAPH '96 Visual Proceedings, p. 151, https://doi.org/10.1145/253607.253888.
    bool Build(Course course) noexcept
    {
        const uint32 columns = course == Course::Dense ? 64 : 1;
        const uint32 rows = course == Course::Sparse ? 1 : (course == Course::Dense ? 16 : 128);
        const float32 slope = IsAngled(course) == true ? 1.0F : 0.0F;
        for (uint32 column = 0; column < columns; ++column)
        {
            const float32 start = -8 + 16 * static_cast<float32>(column) / static_cast<float32>(columns);
            for (uint32 strip = 0; strip < 2 * rows; ++strip)
            {
                // Hold the surface fixed and vary whether neighboring records alternate between walls.
                const uint32 row = course == Course::Grouped ? strip % rows : strip / 2;
                const uint32 side = course == Course::Grouped ? strip / rows : strip % 2;
                const float32 low = 0.3125F + 4 * static_cast<float32>(row) / static_cast<float32>(rows);
                const float32 high = low + 4 / static_cast<float32>(rows);

                const float32 offset = side == 0 ? 0.0F : 2.0F;
                const float32 end = start + 16 / static_cast<float32>(columns);
                if (AddQuad(start, end, low, high, offset, slope) == false ||
                    AddQuad(start, end, -high, -low, offset, slope) == false)
                {
                    return false;
                }
            }
        }
        return AddQuad(8, 32, 1, 1.125F, 0, slope);
    }

    TriangleMeshSource GetSource() const noexcept
    {
        return {{Positions.GetData(), Positions.GetSize()}, {Indices.GetData(), Indices.GetSize()}};
    }
};

} // namespace ludus::workload
