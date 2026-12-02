#include <ludus/foundation/base/types.h>
#include <ludus/graphics/renderer/world_feature.hpp>

#include <cstdio>

int main()
{
    using namespace ludus::foundation;
    using namespace ludus::graphics::renderer;

    // Thanks to Gerard J. Holzmann, "Points of Truth", IEEE Software 32(4),
    // pp. 18–21 (https://spinroot.com/gerard/pdf/Points_of_Truth.pdf).
    // Read the same descriptions as Render Preview to derive the guide's table.
    for (usize index = 0; index < WORLD_FEATURE_COUNT; ++index)
    {
        const WorldFeatureDescription description = DescribeWorldFeature(static_cast<WorldFeature>(index));
        if (std::puts(description.Name) == EOF || std::puts(description.Function) == EOF ||
            std::puts(description.Callback) == EOF || std::puts(description.Omission) == EOF ||
            std::puts(description.Approximation) == EOF)
        {
            return 1;
        }
    }
    return std::fflush(stdout) == EOF ? 1 : 0;
}
