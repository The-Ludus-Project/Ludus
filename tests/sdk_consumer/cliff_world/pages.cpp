#include "terrain_test_fixtures.h"

#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/filesystem/persistence.hpp>
#include <ludus/foundation/parsing/json.hpp>
#include <ludus/graphics/terrain/terrain_patch_mesh.h>

#include <span>

namespace
{
using namespace ludus::foundation;
using namespace ludus::graphics::terrain;
using namespace ludus::graphics::terrain::testing;

bool ExportPages(filesystem::WriteDirectory& inoutDirectory, uint32 cells, std::string_view name) noexcept
{
    CookedFixture fixture;
    TerrainPatchGrid grid;
    const TerrainPatchMeshLayout mesh{ .CellsPerPatch = cells, .MaterialPhaseSamples = cells };
    if (TryCookLagazuoi(cells, {0, 0}, fixture) == false ||
        TryGetTerrainPatchGrid(fixture.Manifest.GetLayout(), mesh, grid) != TerrainRenderStatus::Success)
    {
        return false;
    }
    Array<TerrainVertex> vertices;
    Array<uint16> indices;
    Array<uint8> bytes;
    constexpr usize MAX_JSON_BYTES = 1024 * 1024;
    if (vertices.TryResize(grid.VerticesPerPatch) == false || indices.TryResize(grid.IndicesPerPatch) == false ||
        bytes.TryResize(MAX_JSON_BYTES) == false ||
        TryBuildTerrainPatchIndices(cells, indices.AsView()) != TerrainRenderStatus::Success)
    {
        return false;
    }
    parsing::JsonWriter writer({bytes.GetData(), bytes.GetSize()});
    writer.Raw(R"({"indices":[)");
    for (usize i = 0; i < indices.GetSize(); ++i)
    {
        if (i != 0)
        {
            writer.Raw(",");
        }
        writer.Integer(indices[i]);
    }
    writer.Raw(R"(],"pages":[)");
    // Centre on the south cliff and subtract the same World origin for both layouts.
    const TerrainRenderAnchor anchor{ .Sample = {33, 57}, .HeightMetres = 2392 };
    for (usize i = 0; i < fixture.Manifest.GetPageRecords().GetSize(); ++i)
    {
        ludus::content::terrain::TerrainPage page;
        if (TryReadFixturePage(fixture, i, page) == false ||
            TryPrepareTerrainPatchVertices(fixture.Manifest.GetLayout(),
                                           page,
                                           0,
                                           0,
                                           mesh,
                                           anchor,
                                           {},
                                           vertices.AsView()) != TerrainRenderStatus::Success)
        {
            return false;
        }
        if (i != 0)
        {
            writer.Raw(",");
        }
        writer.Raw("[");
        for (usize j = 0; j < vertices.GetSize(); ++j)
        {
            const TerrainVertex& vertex = vertices[j];
            if (j != 0)
            {
                writer.Raw(",");
            }
            writer.Raw("[");
            writer.Number(static_cast<float64>(vertex.PositionAnchor.X));
            writer.Raw(",");
            writer.Number(static_cast<float64>(vertex.PositionAnchor.Y));
            writer.Raw(",");
            writer.Number(static_cast<float64>(vertex.PositionAnchor.Z));
            writer.Raw(",");
            writer.Number(static_cast<float64>(vertex.NormalWorld.X));
            writer.Raw(",");
            writer.Number(static_cast<float64>(vertex.NormalWorld.Y));
            writer.Raw(",");
            writer.Number(static_cast<float64>(vertex.NormalWorld.Z));
            writer.Raw("]");
        }
        writer.Raw("]");
    }
    writer.Raw("]}");
    std::span<const uint8> output;
    const filesystem::WriteOptions options
    {
        .MaxBytes = MAX_JSON_BYTES,
        .Condition = filesystem::WriteCondition::Missing,
        .Expected = {},
    };
    return writer.Finish(output) == parsing::ParseStatus::Ok &&
           inoutDirectory.Publish(name, output, options).Published == true;
}
} // namespace

int main()
{
    filesystem::WriteDirectory directory;
    constexpr uint32 CELLS = LAGAZUOI_SAMPLES_PER_AXIS - 1;
    return directory.Open(".").Succeeded() == true && ExportPages(directory, CELLS / 2, "pages.json") == true &&
                   ExportPages(directory, CELLS, "continuous.json") == true
               ? 0
               : 1;
}
