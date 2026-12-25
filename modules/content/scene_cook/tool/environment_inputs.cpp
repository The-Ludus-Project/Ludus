#include "environment_inputs.h"

#include "biome_command_io.h"
#include "tool_output.h"

#include <ludus/content/content.h>
#include <ludus/content/procedural/biome/biome_source.h>
#include <ludus/content/terrain/terrain_cook.h>
#include <ludus/content/terrain_format/terrain_format.h>
#include <ludus/content/weather_format/weather_format.h>
#include <ludus/foundation/containers/array.hpp>
#include <ludus/foundation/strings/string.hpp>

namespace ludus::tools::cook
{
namespace
{
using foundation::Array;
using foundation::BorrowedView;
using foundation::core::float32;
using foundation::core::float64;
using foundation::core::int32;
using foundation::core::int64;
using foundation::core::uint8;
using foundation::core::usize;
namespace procedural = content::procedural;
namespace terrain = content::terrain;
using terrain::TerrainCookStatus;

/// Files of a cooked terrain revision inside its directory.
constexpr std::string_view TERRAIN_MANIFEST_FILE = "/manifest.lutrn";
constexpr std::string_view TERRAIN_PAGES_FILE = "/pages.bin";
/// Largest page pack: a full domain of signed 32-bit pages, with room for headers and halos.
constexpr usize MAX_PAGE_PACK_BYTES = usize{1} << 28U;

/// A decoded terrain revision: its source grid and complete elevation field.
struct TerrainField final
{
    terrain::TerrainFieldGrid Grid{};
    terrain::TerrainSampleAddress Origin{};
    foundation::uint64 Revision = 0;
    Array<float32> ElevationMetres;
};

/// Copy one page's core samples into the domain field.
[[nodiscard]] bool TryCopyPage(const terrain::TerrainPage& page,
                               const terrain::TerrainRevisionLayout& layout,
                               usize pageIndex,
                               TerrainField& inoutField) noexcept
{
    const usize cells = layout.CellsPerPage;
    const usize firstColumn = (pageIndex % layout.PagesX) * cells;
    const usize firstRow = (pageIndex / layout.PagesX) * cells;
    for (usize row = 0; row <= cells; ++row)
    {
        for (usize column = 0; column <= cells; ++column)
        {
            float64 height = 0;
            if (terrain::TryGetTerrainPageHeight(page, static_cast<int32>(column), static_cast<int32>(row), height) !=
                TerrainCookStatus::Success)
            {
                return false;
            }
            inoutField.ElevationMetres[(firstRow + row) * inoutField.Grid.Columns + firstColumn + column] =
                static_cast<float32>(height);
        }
    }
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): ROOT precedes a path below it, as in TryReadInput.
[[nodiscard]] bool TryLoadTerrain(std::string_view root, std::string_view directory, TerrainField& outField) noexcept
{
    foundation::String manifestPath;
    foundation::String pagesPath;
    if (manifestPath.TryAppend(directory) != foundation::StringStatus::Ok ||
        manifestPath.TryAppend(TERRAIN_MANIFEST_FILE) != foundation::StringStatus::Ok ||
        pagesPath.TryAppend(directory) != foundation::StringStatus::Ok ||
        pagesPath.TryAppend(TERRAIN_PAGES_FILE) != foundation::StringStatus::Ok)
    {
        return ReportFailure(directory, ": out of memory\n");
    }
    content::Bytes manifestBytes;
    content::Bytes pageBytes;
    if (TryReadInput(root, manifestPath.GetView(), content::terrain_format::MAX_MANIFEST_BYTES, manifestBytes) ==
            false ||
        TryReadInput(root, pagesPath.GetView(), MAX_PAGE_PACK_BYTES, pageBytes) == false)
    {
        return false;
    }
    terrain::TerrainManifest manifest;
    if (terrain::TryReadTerrainManifest({manifestBytes.Data().data(), manifestBytes.Data().size()}, manifest) !=
        TerrainCookStatus::Success)
    {
        return ReportFailure(manifestPath.GetView(), ": not a valid terrain manifest; cook the terrain again\n");
    }
    const terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    outField.Grid =
    {
        .Columns = layout.PagesX * layout.CellsPerPage + 1,
        .Rows = layout.PagesZ * layout.CellsPerPage + 1,
        .SpacingXMetres = layout.SpacingMetres,
        .SpacingZMetres = layout.SpacingMetres,
    };
    outField.Revision = layout.Revision;
    // A valid manifest keeps its sample addresses inside the signed lattice.
    outField.Origin =
    {
        .X = layout.FirstPage.X * static_cast<int64>(layout.CellsPerPage),
        .Z = layout.FirstPage.Z * static_cast<int64>(layout.CellsPerPage),
    };
    if (outField.ElevationMetres.TryResize(terrain::GetTerrainSampleCount(outField.Grid)) == false)
    {
        return ReportFailure(directory, ": out of memory\n");
    }
    const BorrowedView<const uint8> pack{pageBytes.Data().data(), pageBytes.Data().size()};
    const BorrowedView<const terrain::TerrainPageRecord> records = manifest.GetPageRecords();
    for (usize i = 0; i < records.GetSize(); ++i)
    {
        const terrain::TerrainPageRecord& record = records[i];
        terrain::TerrainPage page;
        if (record.ByteOffset > pack.GetSize() || record.ByteSize > pack.GetSize() - record.ByteOffset ||
            terrain::TryReadTerrainPage(manifest,
                                        i,
                                        {pack.GetDataOrNull() + record.ByteOffset, record.ByteSize},
                                        page) != TerrainCookStatus::Success ||
            TryCopyPage(page, layout, i, outField) == false)
        {
            return ReportFailure(pagesPath.GetView(), ": a page does not match the manifest; cook the terrain again\n");
        }
    }
    return true;
}

} // namespace

bool TryBuildFields(const EnvironmentInputs& inputs, procedural::EnvironmentFieldSet& outFields) noexcept
{
    TerrainField field;
    if (TryLoadTerrain(inputs.Root, inputs.Terrain, field) == false)
    {
        return false;
    }
    procedural::EnvironmentTerrainSource source{};
    source.SourceRevision = field.Revision;
    source.Grid = field.Grid;
    source.DomainOriginSample = field.Origin;
    source.ElevationMetres = {field.ElevationMetres.GetData(), field.ElevationMetres.GetSize()};
    source.ShouldComputeDrainage = inputs.ShouldComputeDrainage;
    procedural::EnvironmentClimateNormals climate;
    if (inputs.Climate.empty() == false)
    {
        content::Bytes bytes;
        if (TryReadInput(inputs.Root, inputs.Climate, content::weather_format::MAX_CLIMATE_BYTES, bytes) == false)
        {
            return false;
        }
        if (procedural::TryBuildEnvironmentClimateNormalsFromBlob({bytes.Data().data(), bytes.Data().size()},
                                                                  0,
                                                                  {},
                                                                  climate) !=
            procedural::EnvironmentFieldStatus::Success)
        {
            return ReportFailure(inputs.Climate, ": not a valid cooked climate; cook the climate again\n");
        }
    }
    const procedural::EnvironmentFieldStatus status = procedural::TryBuildEnvironmentFieldSet(
        { .TerrainOrNull = &source, .ClimateNormalsOrNull = inputs.Climate.empty() == true ? nullptr : &climate },
        outFields);
    if (status != procedural::EnvironmentFieldStatus::Success)
    {
        return ReportFailure(inputs.Terrain,
                             status == procedural::EnvironmentFieldStatus::AllocationFailed
                                 ? ": out of memory while deriving fields\n"
                                 : ": the terrain cannot supply environment fields\n");
    }
    return true;
}

bool TryLoadClassifier(std::string_view root,
                       std::string_view recipePath,
                       BorrowedView<const std::string_view> definitionPaths,
                       procedural::BiomeClassifier& outClassifier) noexcept
{
    Array<procedural::BiomeDefinition> definitions;
    content::Bytes bytes;
    if (TryLoadDefinitions(root, definitionPaths, definitions) == false ||
        TryReadInput(root, recipePath, procedural::MAX_BIOME_SOURCE_BYTES, bytes) == false)
    {
        return false;
    }
    procedural::BiomeClassificationRecipe recipe;
    procedural::BiomeSourceReport report;
    if (procedural::TryReadBiomeRecipeSource(bytes.String(), recipe, report) != procedural::BiomeStatus::Success)
    {
        WriteDiagnostic(2, recipePath, report.Failure);
        return false;
    }
    procedural::BiomeDiagnostics diagnostics;
    const procedural::BiomeStatus status =
        procedural::TryCreateBiomeClassifier({definitions.GetData(), definitions.GetSize()},
                                             recipe,
                                             outClassifier,
                                             diagnostics);
    for (const procedural::BiomeDiagnostic& diagnostic : diagnostics.Items)
    {
        // Library findings name their definition; recipe findings belong to the recipe file.
        const bool isRecipe = diagnostic.Target == procedural::BiomePropertyKind::Recipe;
        const bool hasFile = isRecipe == false && diagnostic.Element < definitionPaths.GetSize();
        WriteDiagnostic(2,
                        isRecipe == true  ? recipePath
                        : hasFile == true ? definitionPaths[diagnostic.Element]
                                          : std::string_view("library"),
                        diagnostic);
    }
    if (status != procedural::BiomeStatus::Success && diagnostics.Items.IsEmpty() == true)
    {
        WriteAll(2, "biome: the library or recipe exceeds its bounds or memory is unavailable\n");
    }
    return status == procedural::BiomeStatus::Success;
}
} // namespace ludus::tools::cook
