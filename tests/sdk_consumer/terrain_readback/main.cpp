#if !defined(__EMSCRIPTEN__)
#    include "../terrain_drainage_fixtures.h"

#    include <cstdio>
#    include <cstring>
#endif

bool ExerciseInstalledTerrainReadback() noexcept;

#if !defined(__EMSCRIPTEN__)
namespace
{
namespace corpus = ludus::content::terrain::testing;
using ludus::foundation::float64;
using ludus::foundation::uint32;
using ludus::foundation::usize;

[[nodiscard]] bool PrintFixture(const char* name) noexcept
{
    constexpr const char* NAMES[]{
        "basin",
        "dammed-basin",
        "saddle-separated",
        "saddle-redirected",
        "saddle-across-code-boundary",
        "saddle-same-outlet-tie",
    };
    for (const corpus::DrainageReadbackFixture fixture : corpus::DRAINAGE_READBACK_FIXTURES)
    {
        if (std::strcmp(name, NAMES[static_cast<usize>(fixture)]) != 0)
        {
            continue;
        }
        corpus::TerrainReadbackField field;
        if (corpus::TryBuildDrainageReadbackField(fixture, field) == false)
        {
            return false;
        }
        std::printf("{\"spacingMetres\":%.17g,\"cellsPerPage\":%u,\"quantumMetres\":%.17g,\"rows\":[\n",
                    static_cast<float64>(field.Grid.SpacingXMetres),
                    corpus::DRAINAGE_PAGE_CELLS,
                    static_cast<float64>(corpus::DRAINAGE_QUANTUM_METRES));
        for (uint32 row = 0; row < field.Grid.Rows; ++row)
        {
            std::printf("%s[", row == 0 ? "" : ",\n");
            for (uint32 column = 0; column < field.Grid.Columns; ++column)
            {
                const usize index = (static_cast<usize>(row) * field.Grid.Columns) + column;
                std::printf("%s%.17g", column == 0 ? "" : ",", static_cast<float64>(field.ElevationsMetres[index]));
            }
            std::printf("]");
        }
        std::printf("\n]}\n");
        return std::fflush(stdout) == 0 && std::ferror(stdout) == 0;
    }
    return false;
}
} // namespace
#endif

int main([[maybe_unused]] int argumentCount, [[maybe_unused]] char** arguments)
{
#if !defined(__EMSCRIPTEN__)
    if (argumentCount != 1)
    {
        if (argumentCount == 3 && std::strcmp(arguments[1], "--export-fixture") == 0 &&
            PrintFixture(arguments[2]) == true)
        {
            return 0;
        }
        std::fputs("Usage: ludus_sdk_terrain_consumer [--export-fixture basin|dammed-basin|saddle-separated|"
                   "saddle-redirected|saddle-across-code-boundary|saddle-same-outlet-tie]\n",
                   stderr);
        return 1;
    }
#endif
    return ExerciseInstalledTerrainReadback() == true ? 0 : 1;
}
