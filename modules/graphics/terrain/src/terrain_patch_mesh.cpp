#include <ludus/graphics/terrain/terrain_patch_mesh.h>

#include <ludus/foundation/base/checked_integer.hpp>
#include <ludus/foundation/math/scalar.hpp>

// T2 patch preparation (docs/modules/graphics/terrain.md#prepare-patches). Shared-edge positions
// come from one global lattice address and one binary64 expression, as
// docs/architecture/terrain.md#shared-edges-and-corners requires; heights decode through the
// cooked page's own codec, so a patch and a CPU query agree on every vertex.
namespace ludus::graphics::terrain
{
using namespace foundation;
namespace content_terrain = content::terrain;
namespace
{
constexpr usize INDICES_PER_CELL = 6;
/// Index of the fourth palette channel; TerrainVertex::Weights holds exactly four channels.
constexpr usize LAST_CHANNEL = content_terrain::TERRAIN_PATCH_MATERIAL_CHANNELS - 1;
static_assert(content_terrain::TERRAIN_PATCH_MATERIAL_CHANNELS == sizeof(math::Vector4) / sizeof(float32),
              "TerrainVertex::Weights holds one float per palette channel");

[[nodiscard]] bool IsRevisionValid(const content_terrain::TerrainRevisionLayout& revision) noexcept
{
    return revision.CellsPerPage != 0 && revision.PagesX != 0 && revision.PagesZ != 0 &&
           math::IsFinite(revision.SpacingMetres) == true && revision.SpacingMetres > 0;
}

/// Nonnegative remainder of value modulo a positive period.
[[nodiscard]] int64 GetFloorRemainder(int64 value, int64 period) noexcept
{
    const int64 remainder = value % period;
    return remainder < 0 ? remainder + period : remainder;
}

/// Metres from the anchor to a global lattice coordinate, subtracting addresses before scaling.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): sample then anchor, as in sample - anchor.
[[nodiscard]] bool TryGetAnchorMetres(int64 sample, int64 anchor, float64 spacingMetres, float64& outMetres) noexcept
{
    int64 offset = 0;
    if (TrySubtract(sample, anchor, offset) == false)
    {
        return false;
    }
    const float64 metres = static_cast<float64>(offset) * spacingMetres;
    if (math::Abs(metres) > MAX_TERRAIN_ANCHOR_OFFSET_METRES)
    {
        return false;
    }
    outMetres = metres;
    return true;
}

[[nodiscard]] bool TryReadHeight(const content_terrain::TerrainPage& page,
                                 uint32 column,
                                 uint32 row,
                                 int32 columnStep,
                                 int32 rowStep,
                                 float64& outHeightMetres) noexcept
{
    return content_terrain::TryGetTerrainPageHeight(page,
                                                    static_cast<int32>(column) + columnStep,
                                                    static_cast<int32>(row) + rowStep,
                                                    outHeightMetres) == content_terrain::TerrainCookStatus::Success;
}
} // namespace

TerrainRenderStatus TryGetTerrainPatchGrid(const content_terrain::TerrainRevisionLayout& revision,
                                           const TerrainPatchMeshLayout& mesh,
                                           TerrainPatchGrid& outGrid) noexcept
{
    if (IsRevisionValid(revision) == false || mesh.CellsPerPatch == 0 ||
        mesh.CellsPerPatch > MAX_TERRAIN_RENDER_PATCH_CELLS || revision.CellsPerPage % mesh.CellsPerPatch != 0 ||
        mesh.MaterialPhaseSamples == 0 || mesh.MaterialPhaseSamples % mesh.CellsPerPatch != 0 ||
        static_cast<float64>(mesh.MaterialPhaseSamples) * static_cast<float64>(revision.SpacingMetres) >
            MAX_TERRAIN_MATERIAL_PHASE_METRES)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    const uint32 perPage = revision.CellsPerPage / mesh.CellsPerPatch;
    uint32 patchesX = 0;
    uint32 patchesZ = 0;
    if (TryMultiply(revision.PagesX, perPage, patchesX) == false ||
        TryMultiply(revision.PagesZ, perPage, patchesZ) == false)
    {
        return TerrainRenderStatus::CapacityExceeded;
    }
    const usize samples = static_cast<usize>(mesh.CellsPerPatch) + 1;
    const usize cells = mesh.CellsPerPatch;
    outGrid =
    {
        .PatchesPerPageAxis = perPage,
        .PatchesX = patchesX,
        .PatchesZ = patchesZ,
        .VerticesPerPatch = samples * samples,
        .IndicesPerPatch = cells * cells * INDICES_PER_CELL,
    };
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TryBuildTerrainPatchIndices(uint32 cellsPerPatch, BorrowedView<uint16> outIndices) noexcept
{
    if (cellsPerPatch == 0 || cellsPerPatch > MAX_TERRAIN_RENDER_PATCH_CELLS)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    const usize cells = cellsPerPatch;
    if (outIndices.IsValid() == false || outIndices.GetSize() != cells * cells * INDICES_PER_CELL)
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    const uint32 samplesPerSide = cellsPerPatch + 1;
    usize index = 0;
    for (uint32 row = 0; row < cellsPerPatch; ++row)
    {
        for (uint32 column = 0; column < cellsPerPatch; ++column)
        {
            const uint32 minimum = row * samplesPerSide + column;
            const uint32 positiveX = minimum + 1;
            const uint32 positiveZ = minimum + samplesPerSide;
            const uint32 maximum = positiveZ + 1;
            const StaticArray<uint32, INDICES_PER_CELL> cell{minimum, maximum, positiveX, minimum, positiveZ, maximum};
            for (const uint32 vertex : cell)
            {
                outIndices[index] = static_cast<uint16>(vertex);
                ++index;
            }
        }
    }
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus
TryPrepareTerrainPatchVertices(const content_terrain::TerrainRevisionLayout& revision,
                               const content_terrain::TerrainPage& page,
                               uint32 patchColumn,
                               uint32 patchRow,
                               const TerrainPatchMeshLayout& mesh,
                               const TerrainRenderAnchor& anchor,
                               BorrowedView<const content_terrain::TerrainMaterialWeights> sampleWeights,
                               BorrowedView<TerrainVertex> outVertices) noexcept
{
    TerrainPatchGrid grid;
    const TerrainRenderStatus gridStatus = TryGetTerrainPatchGrid(revision, mesh, grid);
    if (gridStatus != TerrainRenderStatus::Success)
    {
        return gridStatus;
    }
    if (patchColumn >= grid.PatchesPerPageAxis || patchRow >= grid.PatchesPerPageAxis ||
        math::IsFinite(anchor.HeightMetres) == false)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    if (outVertices.IsValid() == false || outVertices.GetSize() != grid.VerticesPerPatch ||
        (sampleWeights.IsEmpty() == false &&
         (sampleWeights.IsValid() == false || sampleWeights.GetSize() != grid.VerticesPerPatch)))
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    if (page.IsEmpty() == true)
    {
        return TerrainRenderStatus::InvalidStorage;
    }
    const content_terrain::TerrainTileDescription tile = page.GetTile().GetDescription();
    const content_terrain::TerrainTileAddress address = page.GetRecord().Address;
    int64 pageColumn = 0;
    int64 pageRow = 0;
    if (tile.CellsPerSide != revision.CellsPerPage || tile.SpacingMetres != revision.SpacingMetres ||
        TrySubtract(address.X, revision.FirstPage.X, pageColumn) == false ||
        TrySubtract(address.Z, revision.FirstPage.Z, pageRow) == false || pageColumn < 0 || pageRow < 0 ||
        pageColumn >= revision.PagesX || pageRow >= revision.PagesZ)
    {
        return TerrainRenderStatus::MalformedPage;
    }
    content_terrain::TerrainSampleAddress pageOrigin;
    if (content_terrain::TryGetTerrainTileOrigin(address, revision.CellsPerPage, pageOrigin) !=
        content_terrain::TerrainTileStatus::Success)
    {
        return TerrainRenderStatus::CoordinateOutOfRange;
    }
    const uint32 firstColumn = patchColumn * mesh.CellsPerPatch;
    const uint32 firstRow = patchRow * mesh.CellsPerPatch;
    // Domain-boundary samples use one-sided differences, as the decoded Editor normals do; interior page
    // borders read the halo, which repeats the owning page's codes.
    const bool isWestPage = pageColumn == 0;
    const bool isEastPage = pageColumn + 1 == revision.PagesX;
    const bool isNorthPage = pageRow == 0;
    const bool isSouthPage = pageRow + 1 == revision.PagesZ;
    const int64 phase = mesh.MaterialPhaseSamples;
    const int64 patchOriginX = pageOrigin.X + firstColumn;
    const int64 patchOriginZ = pageOrigin.Z + firstRow;
    const int64 phaseX = GetFloorRemainder(patchOriginX, phase);
    const int64 phaseZ = GetFloorRemainder(patchOriginZ, phase);
    const float64 spacing = static_cast<float64>(revision.SpacingMetres);
    const uint32 samplesPerSide = mesh.CellsPerPatch + 1;

    // Validate every weight before writing, so failure preserves the output.
    for (usize i = 0; i < sampleWeights.GetSize(); ++i)
    {
        uint32 sum = 0;
        for (const uint8 channel : sampleWeights[i].Channels)
        {
            sum += channel;
        }
        if (sum != content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE)
        {
            return TerrainRenderStatus::PaletteMismatch;
        }
    }
    // The patch's corner offsets bound every vertex offset.
    float64 cornerMetres = 0;
    if (TryGetAnchorMetres(patchOriginX, anchor.Sample.X, spacing, cornerMetres) == false ||
        TryGetAnchorMetres(patchOriginZ, anchor.Sample.Z, spacing, cornerMetres) == false ||
        TryGetAnchorMetres(patchOriginX + mesh.CellsPerPatch, anchor.Sample.X, spacing, cornerMetres) == false ||
        TryGetAnchorMetres(patchOriginZ + mesh.CellsPerPatch, anchor.Sample.Z, spacing, cornerMetres) == false)
    {
        return TerrainRenderStatus::CoordinateOutOfRange;
    }
    for (uint32 localRow = 0; localRow < samplesPerSide; ++localRow)
    {
        for (uint32 localColumn = 0; localColumn < samplesPerSide; ++localColumn)
        {
            const uint32 column = firstColumn + localColumn;
            const uint32 row = firstRow + localRow;
            float64 height = 0;
            float64 west = 0;
            float64 east = 0;
            float64 north = 0;
            float64 south = 0;
            const bool isWestEdge = isWestPage == true && column == 0;
            const bool isEastEdge = isEastPage == true && column == revision.CellsPerPage;
            const bool isNorthEdge = isNorthPage == true && row == 0;
            const bool isSouthEdge = isSouthPage == true && row == revision.CellsPerPage;
            if (TryReadHeight(page, column, row, 0, 0, height) == false ||
                TryReadHeight(page, column, row, isWestEdge == true ? 0 : -1, 0, west) == false ||
                TryReadHeight(page, column, row, isEastEdge == true ? 0 : 1, 0, east) == false ||
                TryReadHeight(page, column, row, 0, isNorthEdge == true ? 0 : -1, north) == false ||
                TryReadHeight(page, column, row, 0, isSouthEdge == true ? 0 : 1, south) == false)
            {
                return TerrainRenderStatus::MalformedPage;
            }
            const float64 heightAnchor = height - anchor.HeightMetres;
            if (math::Abs(heightAnchor) > MAX_TERRAIN_ANCHOR_OFFSET_METRES)
            {
                return TerrainRenderStatus::CoordinateOutOfRange;
            }
        }
    }

    const usize count = outVertices.GetSize();
    for (usize vertex = 0; vertex < count; ++vertex)
    {
        const uint32 localColumn = static_cast<uint32>(vertex % samplesPerSide);
        const uint32 localRow = static_cast<uint32>(vertex / samplesPerSide);
        const uint32 column = firstColumn + localColumn;
        const uint32 row = firstRow + localRow;
        const bool isWestEdge = isWestPage == true && column == 0;
        const bool isEastEdge = isEastPage == true && column == revision.CellsPerPage;
        const bool isNorthEdge = isNorthPage == true && row == 0;
        const bool isSouthEdge = isSouthPage == true && row == revision.CellsPerPage;
        const int32 westStep = isWestEdge == true ? 0 : -1;
        const int32 eastStep = isEastEdge == true ? 0 : 1;
        const int32 northStep = isNorthEdge == true ? 0 : -1;
        const int32 southStep = isSouthEdge == true ? 0 : 1;
        float64 height = 0;
        float64 west = 0;
        float64 east = 0;
        float64 north = 0;
        float64 south = 0;
        // Every read succeeded in the validation pass above.
        static_cast<void>(TryReadHeight(page, column, row, 0, 0, height));
        static_cast<void>(TryReadHeight(page, column, row, westStep, 0, west));
        static_cast<void>(TryReadHeight(page, column, row, eastStep, 0, east));
        static_cast<void>(TryReadHeight(page, column, row, 0, northStep, north));
        static_cast<void>(TryReadHeight(page, column, row, 0, southStep, south));
        float64 x = 0;
        float64 z = 0;
        static_cast<void>(TryGetAnchorMetres(patchOriginX + localColumn, anchor.Sample.X, spacing, x));
        static_cast<void>(TryGetAnchorMetres(patchOriginZ + localRow, anchor.Sample.Z, spacing, z));
        const math::Vector3d tangentX{static_cast<float64>(eastStep - westStep) * spacing, east - west, 0};
        const math::Vector3d tangentZ{0, south - north, static_cast<float64>(southStep - northStep) * spacing};
        const math::Vector3d normal = math::Cross(tangentZ, tangentX);
        const float64 length = math::Length(normal);
        TerrainVertex result;
        result.PositionAnchor = {static_cast<float32>(x),
                                 static_cast<float32>(height - anchor.HeightMetres),
                                 static_cast<float32>(z)};
        result.NormalWorld = {static_cast<float32>(normal.X / length),
                              static_cast<float32>(normal.Y / length),
                              static_cast<float32>(normal.Z / length)};
        result.MaterialMetres = {static_cast<float32>(static_cast<float64>(phaseX + localColumn) * spacing),
                                 static_cast<float32>(static_cast<float64>(phaseZ + localRow) * spacing)};
        if (sampleWeights.IsEmpty() == false)
        {
            const content_terrain::TerrainMaterialWeights& weights = sampleWeights[vertex];
            constexpr float32 ONE = static_cast<float32>(content_terrain::TERRAIN_MATERIAL_WEIGHT_ONE);
            result.Weights = {static_cast<float32>(weights.Channels[0]) / ONE,
                              static_cast<float32>(weights.Channels[1]) / ONE,
                              static_cast<float32>(weights.Channels[2]) / ONE,
                              static_cast<float32>(weights.Channels[LAST_CHANNEL]) / ONE};
        }
        outVertices[vertex] = result;
    }
    return TerrainRenderStatus::Success;
}

TerrainRenderStatus TryGetTerrainAnchorPosition(const content_terrain::TerrainRevisionLayout& revision,
                                                const TerrainRenderAnchor& anchor,
                                                const math::Vector3d& positionWorld,
                                                math::Vector3& outPositionAnchor) noexcept
{
    if (IsRevisionValid(revision) == false || math::IsFinite(positionWorld) == false ||
        math::IsFinite(anchor.HeightMetres) == false)
    {
        return TerrainRenderStatus::InvalidArgument;
    }
    // The anchor's world position is exact in binary64 for the admitted lattice; one subtraction then keeps the
    // precision of the offset rather than of the absolute coordinate.
    const float64 spacing = static_cast<float64>(revision.SpacingMetres);
    const float64 x = positionWorld.X - static_cast<float64>(anchor.Sample.X) * spacing;
    const float64 z = positionWorld.Z - static_cast<float64>(anchor.Sample.Z) * spacing;
    const float64 y = positionWorld.Y - anchor.HeightMetres;
    if (math::Abs(x) > MAX_TERRAIN_ANCHOR_OFFSET_METRES || math::Abs(y) > MAX_TERRAIN_ANCHOR_OFFSET_METRES ||
        math::Abs(z) > MAX_TERRAIN_ANCHOR_OFFSET_METRES)
    {
        return TerrainRenderStatus::CoordinateOutOfRange;
    }
    outPositionAnchor = {static_cast<float32>(x), static_cast<float32>(y), static_cast<float32>(z)};
    return TerrainRenderStatus::Success;
}
} // namespace ludus::graphics::terrain
