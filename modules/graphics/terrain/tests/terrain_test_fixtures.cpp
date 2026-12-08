#include "terrain_test_fixtures.h"

namespace ludus::graphics::terrain::testing
{
using namespace foundation;
namespace content_terrain = content::terrain;

bool TryCookField(const content_terrain::TerrainRevisionLayout& layout,
                  BorrowedView<const float32> fieldMetres,
                  CookedFixture& outFixture) noexcept
{
    CookedFixture fixture;
    fixture.Grid =
    {
        .Columns = layout.PagesX * layout.CellsPerPage + 1,
        .Rows = layout.PagesZ * layout.CellsPerPage + 1,
        .SpacingXMetres = layout.SpacingMetres,
        .SpacingZMetres = layout.SpacingMetres,
    };
    if (fieldMetres.GetSize() != usize{fixture.Grid.Columns} * fixture.Grid.Rows ||
        fixture.FieldMetres.TryAddRange(fieldMetres) == false ||
        content_terrain::TryCookTerrainRevision(layout, fixture.Grid, fieldMetres, fixture.Revision) !=
            content_terrain::TerrainCookStatus::Success ||
        content_terrain::TryReadTerrainManifest(fixture.Revision.GetManifestBytes(), fixture.Manifest) !=
            content_terrain::TerrainCookStatus::Success)
    {
        return false;
    }
    outFixture = Move(fixture);
    return true;
}

bool TryCookLagazuoi(uint32 cellsPerPage,
                     content_terrain::TerrainTileAddress firstPage,
                     CookedFixture& outFixture) noexcept
{
    constexpr uint32 CELLS = LAGAZUOI_SAMPLES_PER_AXIS - 1;
    if (cellsPerPage == 0 || CELLS % cellsPerPage != 0)
    {
        return false;
    }
    Array<float32> field;
    if (field.TryResize(LAGAZUOI_SAMPLE_COUNT) == false)
    {
        return false;
    }
    for (usize index = 0; index < LAGAZUOI_SAMPLE_COUNT; ++index)
    {
        field[index] = static_cast<float32>(LAGAZUOI_BASE_METRES + static_cast<float64>(LAGAZUOI_CODES[index]) *
                                                                       LAGAZUOI_SPAN_METRES / LAGAZUOI_CODE_MAXIMUM);
    }
    content_terrain::TerrainRevisionLayout layout;
    layout.Revision = 1;
    layout.RecipeVersion = 1;
    layout.FirstPage = firstPage;
    layout.PagesX = CELLS / cellsPerPage;
    layout.PagesZ = CELLS / cellsPerPage;
    layout.CellsPerPage = cellsPerPage;
    layout.SpacingMetres = LAGAZUOI_SPACING_METRES;
    layout.Codec =
    {
        .Encoding = content_terrain::TerrainHeightEncoding::Unsigned16,
        .OriginMetres = static_cast<float32>(LAGAZUOI_BASE_METRES),
        .QuantumMetres = LAGAZUOI_QUANTUM_METRES,
    };
    content_terrain::TerrainFieldGrid grid
    {
        .Columns = LAGAZUOI_SAMPLES_PER_AXIS,
        .Rows = LAGAZUOI_SAMPLES_PER_AXIS,
        .SpacingXMetres = LAGAZUOI_SPACING_METRES,
        .SpacingZMetres = LAGAZUOI_SPACING_METRES,
    };
    if (content_terrain::TryComputeTerrainFieldDigest(grid, field.AsView(), layout.SourceDigest) !=
        content_terrain::TerrainCookStatus::Success)
    {
        return false;
    }
    return TryCookField(layout, field.AsView(), outFixture);
}

bool TryReadFixturePage(const CookedFixture& fixture, usize index, content_terrain::TerrainPage& outPage) noexcept
{
    const BorrowedView<const content_terrain::TerrainPageRecord> records = fixture.Manifest.GetPageRecords();
    const BorrowedView<const uint8> pack = fixture.Revision.GetPagePackBytes();
    if (index >= records.GetSize())
    {
        return false;
    }
    const content_terrain::TerrainPageRecord& record = records[index];
    const BorrowedView<const uint8> bytes{pack.GetDataOrNull() + record.ByteOffset, record.ByteSize};
    return content_terrain::TryReadTerrainPage(fixture.Manifest, index, bytes, outPage) ==
           content_terrain::TerrainCookStatus::Success;
}
} // namespace ludus::graphics::terrain::testing
