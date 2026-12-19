// Voxel source schema, defaults, rounding and rejection with unchanged outputs.

#include "voxel_test_support.h"

#include <ludus/content/voxel/voxel_source.h>

#include <voxel_golden_corpus.h>

#include <catch2/catch_test_macros.hpp>

#include <string>

namespace
{
using namespace ludus::content::voxel;
using ludus::content::voxel::testing::GetVoxelGoldenSource;
using ludus::content::voxel::testing::IsSentinelGrid;
using ludus::content::voxel::testing::MakeSentinelGrid;

/// A one-material source whose body text is substituted per case.
std::string MakeSource(const std::string& body)
{
    return R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 0.5, "size": [4, 3, 2], )" + body + "}";
}

/// A one-entry palette member for MakeSource bodies.
std::string GetValidPalette()
{
    return R"("palette": [{"baseColor": [10, 20, 30]}])";
}

struct RejectionCase
{
    const char* Name;
    std::string Text;
    VoxelStatus Status;
};
} // namespace

TEST_CASE("Voxel source parses the golden corpus", "[voxel][source]")
{
    VoxelGrid grid;
    const VoxelResult result = TryParseVoxelSource(GetVoxelGoldenSource(), grid);
    REQUIRE(result.Status == VoxelStatus::Success);
    REQUIRE(grid.SizeX == 20);
    REQUIRE(grid.SizeY == 18);
    REQUIRE(grid.SizeZ == 17);
    REQUIRE(grid.CellSizeMicrometres == 250000);
    REQUIRE(grid.Palette.GetSize() == 3);
    REQUIRE(grid.Palette[0].Red == 120);
    REQUIRE(grid.Palette[0].Roughness == 255);
    REQUIRE(grid.Palette[0].Metallic == 0);
    REQUIRE(grid.Palette[0].EmissionNits == 0.0F);
    REQUIRE(GetVoxelCell(grid, 0, 0, 0) == 1);
    REQUIRE(GetVoxelCell(grid, 15, 15, 15) == 1);
    REQUIRE(GetVoxelCell(grid, 16, 0, 0) == 2);
    REQUIRE(GetVoxelCell(grid, 18, 0, 0) == 0);
    REQUIRE(GetVoxelCell(grid, 19, 5, 3) == 2);
    REQUIRE(GetVoxelCell(grid, 3, 17, 3) == 3);
    REQUIRE(GetVoxelCell(grid, 5, 16, 5) == 2);
    REQUIRE(GetVoxelCell(grid, 9, 17, 13) == 3);
    REQUIRE(GetVoxelCell(grid, 0, 0, 16) == 2);
    REQUIRE(GetVoxelCell(grid, 1, 0, 16) == 0);
    REQUIRE(ValidateVoxelGrid(grid).IsSuccess() == true);
}

TEST_CASE("Voxel source rounds material values and cell size to their stored codes", "[voxel][source]")
{
    const std::string text = MakeSource(
        R"("palette": [{"baseColor": [0, 128, 255], "roughness": 0.5, "metallic": 1, "emission": 50.25},
                       {"baseColor": [1, 2, 3], "roughness": 0.0019, "metallic": 0.002}],
           "cells": [[3, 2, 1, 2]])");
    VoxelGrid grid;
    REQUIRE(TryParseVoxelSource(text, grid).Status == VoxelStatus::Success);
    REQUIRE(grid.CellSizeMicrometres == 500000);
    REQUIRE(grid.Palette[0].Roughness == 128);
    REQUIRE(grid.Palette[0].Metallic == 255);
    REQUIRE(grid.Palette[0].EmissionNits == 50.25F);
    REQUIRE(grid.Palette[1].Roughness == 0);
    REQUIRE(grid.Palette[1].Metallic == 1);
    REQUIRE(GetVoxelCell(grid, 3, 2, 1) == 2);
    REQUIRE(GetVoxelCell(grid, 0, 0, 0) == 0);

    const std::string fine = R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 0.0000014,
                                 "size": [1, 1, 1], "palette": []})";
    REQUIRE(TryParseVoxelSource(fine, grid).Status == VoxelStatus::Success);
    REQUIRE(grid.CellSizeMicrometres == 1);
    REQUIRE(grid.Palette.GetSize() == 0);
}

TEST_CASE("Voxel source rejects malformed, duplicate and out-of-range input without changing the grid",
          "[voxel][source]")
{
    const std::string golden(GetVoxelGoldenSource());
    const RejectionCase cases[] = {
        {"not JSON", "{", VoxelStatus::InvalidSyntax},
        {"truncated", golden.substr(0, golden.size() / 2), VoxelStatus::InvalidSyntax},
        {"root array", "[]", VoxelStatus::WrongType},
        {"duplicate key", MakeSource(GetValidPalette() + R"(, "palette": [])"), VoxelStatus::DuplicateEntry},
        {"duplicate entry key",
         MakeSource(R"("palette": [{"baseColor": [1, 2, 3], "baseColor": [1, 2, 3]}])"),
         VoxelStatus::DuplicateEntry},
        {"unknown field", MakeSource(GetValidPalette() + R"(, "colour": 1)"), VoxelStatus::UnknownField},
        {"unknown palette field",
         MakeSource(R"("palette": [{"baseColor": [1, 2, 3], "rough": 1}])"),
         VoxelStatus::UnknownField},
        {"missing palette", MakeSource(R"("cells": [])"), VoxelStatus::MissingField},
        {"missing base color", MakeSource(R"("palette": [{"roughness": 1}])"), VoxelStatus::MissingField},
        {"missing size",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1, "palette": []})",
         VoxelStatus::MissingField},
        {"other format", R"({"format": "ludus.scene", "version": 1})", VoxelStatus::Unsupported},
        {"newer version", R"({"format": "ludus.voxel-source", "version": 2})", VoxelStatus::UnsupportedVersion},
        {"zero size",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1, "size": [0, 1, 1],
                           "palette": []})",
         VoxelStatus::OutOfRange},
        {"long edge",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1, "size": [2049, 1, 1],
                           "palette": []})",
         VoxelStatus::OutOfRange},
        {"too many cells",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1,
                                "size": [2048, 2048, 9], "palette": []})",
         VoxelStatus::CapacityExceeded},
        {"size not integers",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1,
                                   "size": [1.5, 1, 1], "palette": []})",
         VoxelStatus::WrongType},
        {"size two values",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 1, "size": [1, 1],
                                 "palette": []})",
         VoxelStatus::WrongType},
        {"zero cell size",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 0,
                                "size": [1, 1, 1], "palette": []})",
         VoxelStatus::OutOfRange},
        {"huge cell size",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": 2000,
                                "size": [1, 1, 1], "palette": []})",
         VoxelStatus::OutOfRange},
        {"string cell size",
         R"({"format": "ludus.voxel-source", "version": 1, "cellSizeMetres": "1",
                                  "size": [1, 1, 1], "palette": []})",
         VoxelStatus::WrongType},
        {"channel above 255", MakeSource(R"("palette": [{"baseColor": [256, 0, 0]}])"), VoxelStatus::OutOfRange},
        {"negative channel", MakeSource(R"("palette": [{"baseColor": [-1, 0, 0]}])"), VoxelStatus::OutOfRange},
        {"two channels", MakeSource(R"("palette": [{"baseColor": [1, 2]}])"), VoxelStatus::WrongType},
        {"roughness above one",
         MakeSource(R"("palette": [{"baseColor": [1, 2, 3], "roughness": 1.5}])"),
         VoxelStatus::OutOfRange},
        {"negative emission",
         MakeSource(R"("palette": [{"baseColor": [1, 2, 3], "emission": -1}])"),
         VoxelStatus::OutOfRange},
        {"emission too bright",
         MakeSource(R"("palette": [{"baseColor": [1, 2, 3], "emission": 10001}])"),
         VoxelStatus::OutOfRange},
        {"box material zero",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [1, 1, 1], "material": 0}])"),
         VoxelStatus::OutOfRange},
        {"box material past palette",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [1, 1, 1], "material": 2}])"),
         VoxelStatus::OutOfRange},
        {"box past the grid",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [5, 1, 1], "material": 1}])"),
         VoxelStatus::OutOfRange},
        {"empty box",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [1, 0, 0], "maximum": [1, 1, 1], "material": 1}])"),
         VoxelStatus::OutOfRange},
        {"box missing material",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [1, 1, 1]}])"),
         VoxelStatus::MissingField},
        {"overlapping boxes",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [2, 2, 2], "material": 1},
                                                    {"minimum": [1, 1, 1], "maximum": [3, 3, 2], "material": 1}])"),
         VoxelStatus::DuplicateEntry},
        {"duplicate cell",
         MakeSource(GetValidPalette() + R"(, "cells": [[1, 1, 1, 1], [1, 1, 1, 1]])"),
         VoxelStatus::DuplicateEntry},
        {"cell inside a box",
         MakeSource(GetValidPalette() + R"(, "boxes": [{"minimum": [0, 0, 0], "maximum": [2, 2, 2], "material": 1}],
                                        "cells": [[1, 1, 1, 1]])"),
         VoxelStatus::DuplicateEntry},
        {"cell outside", MakeSource(GetValidPalette() + R"(, "cells": [[4, 0, 0, 1]])"), VoxelStatus::OutOfRange},
        {"negative cell", MakeSource(GetValidPalette() + R"(, "cells": [[-1, 0, 0, 1]])"), VoxelStatus::OutOfRange},
        {"empty cell entry", MakeSource(GetValidPalette() + R"(, "cells": [[0, 0, 0, 0]])"), VoxelStatus::OutOfRange},
        {"short cell entry", MakeSource(GetValidPalette() + R"(, "cells": [[0, 0, 0]])"), VoxelStatus::WrongType},
        {"cells object", MakeSource(GetValidPalette() + R"(, "cells": {})"), VoxelStatus::WrongType},
        {"nested cell value", MakeSource(GetValidPalette() + R"(, "cells": [[[0], 0, 0, 1]])"), VoxelStatus::WrongType},
        {"too deep", MakeSource(R"("palette": [{"baseColor": [[[1]], 2, 3]}])"), VoxelStatus::CapacityExceeded},
    };
    for (const RejectionCase& rejection : cases)
    {
        CAPTURE(rejection.Name);
        VoxelGrid grid = MakeSentinelGrid();
        const VoxelResult result = TryParseVoxelSource(rejection.Text, grid);
        CHECK(result.Status == rejection.Status);
        CHECK(IsSentinelGrid(grid) == true);
    }
}

TEST_CASE("Voxel source rejects text above its byte limit", "[voxel][source]")
{
    std::string text = MakeSource(GetValidPalette());
    text.append(MAX_VOXEL_SOURCE_BYTES, ' ');
    VoxelGrid grid = MakeSentinelGrid();
    const VoxelResult result = TryParseVoxelSource(text, grid);
    REQUIRE(result.Status == VoxelStatus::CapacityExceeded);
    REQUIRE(IsSentinelGrid(grid) == true);
}

TEST_CASE("Voxel source results do not depend on box and cell order", "[voxel][source]")
{
    const std::string forward = MakeSource(GetValidPalette() + R"(,
        "boxes": [{"minimum": [0, 0, 0], "maximum": [2, 1, 1], "material": 1},
                  {"minimum": [2, 2, 1], "maximum": [4, 3, 2], "material": 1}],
        "cells": [[3, 0, 0, 1], [0, 2, 1, 1]])");
    const std::string reversed = MakeSource(GetValidPalette() + R"(,
        "cells": [[0, 2, 1, 1], [3, 0, 0, 1]],
        "boxes": [{"material": 1, "maximum": [4, 3, 2], "minimum": [2, 2, 1]},
                  {"maximum": [2, 1, 1], "minimum": [0, 0, 0], "material": 1}])");
    VoxelGrid first;
    VoxelGrid second;
    REQUIRE(TryParseVoxelSource(forward, first).Status == VoxelStatus::Success);
    REQUIRE(TryParseVoxelSource(reversed, second).Status == VoxelStatus::Success);
    REQUIRE(first.Cells == second.Cells);
    REQUIRE(first.Palette == second.Palette);
}
