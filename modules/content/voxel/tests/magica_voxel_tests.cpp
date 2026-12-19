// MagicaVoxel import: axis mapping, palette trimming, chunk skipping and rejection with unchanged outputs.

#include "voxel_test_support.h"

#include <ludus/content/voxel/magica_voxel.h>
#include <ludus/content/voxel/voxel_cook.h>
#include <ludus/content/voxel/voxel_source.h>

#include <voxel_golden_corpus.h>

#include <catch2/catch_test_macros.hpp>

namespace
{
using namespace ludus::content::voxel;
using namespace ludus::content::voxel::testing;
using ludus::foundation::Array;
using ludus::foundation::uint8;

constexpr ludus::foundation::uint32 CELL_SIZE = 100000;
/// Offset of the MAIN chunk identifier: after "VOX " and the version.
constexpr usize MAIN_ID_OFFSET = 8;

Array<uint8> MakeSmallFile()
{
    return VoxFileBuilder().AddSize(4, 5, 6).AddVoxels({{1, 2, 3, 7}, {0, 0, 0, 2}}).AddPalette().Build();
}

struct RejectionCase
{
    const char* Name;
    Array<uint8> Bytes;
    VoxelStatus Status;
};
} // namespace

TEST_CASE("MagicaVoxel import maps Z-up voxels to Ludus cells and trims the palette", "[voxel][vox]")
{
    const Array<uint8> bytes = MakeSmallFile();
    VoxelGrid grid;
    const VoxelResult result = TryImportMagicaVoxel(View(bytes), CELL_SIZE, grid);
    REQUIRE(result.Status == VoxelStatus::Success);
    REQUIRE(grid.SizeX == 4);
    REQUIRE(grid.SizeY == 6);
    REQUIRE(grid.SizeZ == 5);
    REQUIRE(grid.CellSizeMicrometres == CELL_SIZE);
    // Voxel (1, 2, 3) is Ludus (1, 3, 5 - 1 - 2); voxel (0, 0, 0) is Ludus (0, 0, 4).
    REQUIRE(GetVoxelCell(grid, 1, 3, 2) == 7);
    REQUIRE(GetVoxelCell(grid, 0, 0, 4) == 2);
    usize occupied = 0;
    for (const ludus::foundation::uint16 cell : grid.Cells)
    {
        occupied += cell != 0 ? 1 : 0;
    }
    REQUIRE(occupied == 2);
    // Index i takes RGBA entry i - 1; the palette ends at the highest index used.
    REQUIRE(grid.Palette.GetSize() == 7);
    REQUIRE(grid.Palette[6].Red == 6);
    REQUIRE(grid.Palette[6].Green == 12);
    REQUIRE(grid.Palette[6].Blue == 18);
    REQUIRE(grid.Palette[6].Roughness == 255);
    REQUIRE(grid.Palette[6].Metallic == 0);
    REQUIRE(grid.Palette[6].EmissionNits == 0.0F);
    REQUIRE(ValidateVoxelGrid(grid).IsSuccess() == true);
}

TEST_CASE("MagicaVoxel import and the hand-written source cook to the same bytes", "[voxel][vox]")
{
    ludus::foundation::Array<uint8> voxFile;
    REQUIRE(TryBuildVoxelGoldenMagicaVoxel(voxFile) == true);
    VoxelGrid imported;
    REQUIRE(TryImportMagicaVoxel(voxFile.AsView(), GOLDEN_CELL_SIZE_MICROMETRES, imported).Status ==
            VoxelStatus::Success);
    VoxelGrid authored;
    REQUIRE(TryParseVoxelSource(GetVoxelGoldenSource(), authored).Status == VoxelStatus::Success);
    REQUIRE(AreGridsEqual(imported, authored) == true);

    ludus::foundation::Array<uint8> importedBytes;
    ludus::foundation::Array<uint8> authoredBytes;
    REQUIRE(TryCookVoxelGrid(imported, importedBytes).Status == VoxelStatus::Success);
    REQUIRE(TryCookVoxelGrid(authored, authoredBytes).Status == VoxelStatus::Success);
    REQUIRE(importedBytes == authoredBytes);
}

TEST_CASE("MagicaVoxel import accepts an empty model and a single-model PACK", "[voxel][vox]")
{
    Array<uint8> packCount;
    AppendUint32(packCount, 1);
    const Array<uint8> bytes =
        VoxFileBuilder().AddChunk("PACK", packCount).AddSize(2, 2, 2).AddVoxels({}).AddPalette().Build(200);
    VoxelGrid grid;
    REQUIRE(TryImportMagicaVoxel(View(bytes), CELL_SIZE, grid).Status == VoxelStatus::Success);
    REQUIRE(grid.Palette.GetSize() == 0);
    REQUIRE(grid.Cells.GetSize() == 8);
}

TEST_CASE("MagicaVoxel import rejects every truncation of a valid file", "[voxel][vox]")
{
    const Array<uint8> bytes = MakeSmallFile();
    for (usize length = 0; length < bytes.GetSize(); ++length)
    {
        CAPTURE(length);
        Array<uint8> prefix;
        prefix.AddRange(ludus::foundation::BorrowedView<const uint8>(bytes.GetData(), length));
        VoxelGrid grid = MakeSentinelGrid();
        const VoxelResult result = TryImportMagicaVoxel(View(prefix), CELL_SIZE, grid);
        CHECK(result.Status == VoxelStatus::Truncated);
        CHECK(IsSentinelGrid(grid) == true);
    }
}

TEST_CASE("MagicaVoxel import rejects malformed, duplicate and out-of-range files without changing the grid",
          "[voxel][vox]")
{
    Array<uint8> trailing = MakeSmallFile();
    trailing.Add(0);
    Array<uint8> badMagic = MakeSmallFile();
    badMagic[0] = 'W';
    Array<uint8> packCount;
    AppendUint32(packCount, 2);
    Array<uint8> shortSize;
    AppendUint32(shortSize, 1);
    Array<uint8> badCount;
    AppendUint32(badCount, 3);
    badCount.AddRange(View(Array<uint8>{0, 0, 0, 1}));
    Array<uint8> mainChild = VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({{0, 0, 0, 1}}).AddPalette().Build();
    mainChild[MAIN_ID_OFFSET] = 'X';

    const RejectionCase cases[] = {
        {"trailing byte", trailing, VoxelStatus::InvalidSyntax},
        {"bad magic", badMagic, VoxelStatus::InvalidSyntax},
        {"not MAIN", mainChild, VoxelStatus::InvalidSyntax},
        {"newer version",
         VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({}).AddPalette().Build(201),
         VoxelStatus::UnsupportedVersion},
        {"two models",
         VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({}).AddSize(1, 1, 1).AddVoxels({}).AddPalette().Build(),
         VoxelStatus::Unsupported},
        {"packed models",
         VoxFileBuilder().AddChunk("PACK", packCount).AddSize(1, 1, 1).AddVoxels({}).AddPalette().Build(),
         VoxelStatus::Unsupported},
        {"voxels before size",
         VoxFileBuilder().AddVoxels({}).AddSize(1, 1, 1).AddPalette().Build(),
         VoxelStatus::InvalidSyntax},
        {"short size",
         VoxFileBuilder().AddChunk("SIZE", shortSize).AddVoxels({}).AddPalette().Build(),
         VoxelStatus::InvalidSyntax},
        {"count mismatch",
         VoxFileBuilder().AddSize(1, 1, 1).AddChunk("XYZI", badCount).AddPalette().Build(),
         VoxelStatus::InvalidSyntax},
        {"short palette",
         VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({}).AddChunk("RGBA", {1, 2, 3, 4}).Build(),
         VoxelStatus::InvalidSyntax},
        {"duplicate palette",
         VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({}).AddPalette().AddPalette().Build(),
         VoxelStatus::DuplicateEntry},
        {"duplicate voxel",
         VoxFileBuilder().AddSize(2, 2, 2).AddVoxels({{1, 1, 1, 3}, {1, 1, 1, 4}}).AddPalette().Build(),
         VoxelStatus::DuplicateEntry},
        {"voxel outside",
         VoxFileBuilder().AddSize(2, 2, 2).AddVoxels({{0, 2, 0, 3}}).AddPalette().Build(),
         VoxelStatus::OutOfRange},
        {"empty index",
         VoxFileBuilder().AddSize(2, 2, 2).AddVoxels({{0, 0, 0, 0}}).AddPalette().Build(),
         VoxelStatus::OutOfRange},
        {"zero size", VoxFileBuilder().AddSize(0, 2, 2).AddVoxels({}).AddPalette().Build(), VoxelStatus::OutOfRange},
        {"long edge", VoxFileBuilder().AddSize(4096, 1, 1).AddVoxels({}).AddPalette().Build(), VoxelStatus::OutOfRange},
        {"too many cells",
         VoxFileBuilder().AddSize(2048, 9, 2048).AddVoxels({}).AddPalette().Build(),
         VoxelStatus::CapacityExceeded},
        {"missing size", VoxFileBuilder().AddPalette().Build(), VoxelStatus::MissingField},
        {"missing voxels", VoxFileBuilder().AddSize(1, 1, 1).AddPalette().Build(), VoxelStatus::MissingField},
        {"missing palette", VoxFileBuilder().AddSize(1, 1, 1).AddVoxels({}).Build(), VoxelStatus::MissingField},
    };
    for (const RejectionCase& rejection : cases)
    {
        CAPTURE(rejection.Name);
        VoxelGrid grid = MakeSentinelGrid();
        const VoxelResult result = TryImportMagicaVoxel(View(rejection.Bytes), CELL_SIZE, grid);
        CHECK(result.Status == rejection.Status);
        CHECK(IsSentinelGrid(grid) == true);
    }
}

TEST_CASE("MagicaVoxel import rejects invalid arguments and oversized files", "[voxel][vox]")
{
    const Array<uint8> bytes = MakeSmallFile();
    VoxelGrid grid = MakeSentinelGrid();
    REQUIRE(TryImportMagicaVoxel(View(bytes), 0, grid).Status == VoxelStatus::InvalidArgument);
    // An empty file is a truncated one.
    REQUIRE(TryImportMagicaVoxel(ludus::foundation::BorrowedView<const uint8>(), CELL_SIZE, grid).Status ==
            VoxelStatus::Truncated);
    Array<uint8> oversized(MAX_MAGICA_VOXEL_BYTES + 1, 0);
    REQUIRE(TryImportMagicaVoxel(View(oversized), CELL_SIZE, grid).Status == VoxelStatus::CapacityExceeded);
    REQUIRE(IsSentinelGrid(grid) == true);
}
