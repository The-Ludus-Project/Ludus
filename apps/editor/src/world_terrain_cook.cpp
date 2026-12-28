#include "internal/world_terrain_cook.h"

#include "internal/render_scene.h"
#include "internal/world_terrain.h"
#include "internal/world_terrain_sampled_heights.h"

#include <ludus/content/terrain/terrain_noise.h>
#include <ludus/content/terrain/terrain_tile.h>
#include <ludus/content/world_budget/world_budget.h>
#include <ludus/foundation/base/core.h>
#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QElapsedTimer>
#include <QLocale>
#include <QString>

#include <string_view>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;
namespace terrain = content::terrain;

/// Millimetres per metre, for the panel summary.
constexpr float64 MILLIMETRES_PER_METRE = 1000;
/// Decimal places of millimetre values in the panel summary.
constexpr int32 MILLIMETRE_DECIMALS = 2;

[[nodiscard]] uint32 GetGreatestCommonDivisor(uint32 first, uint32 second) noexcept
{
    while (second != 0)
    {
        const uint32 remainder = first % second;
        first = second;
        second = remainder;
    }
    return first;
}

[[nodiscard]] qsizetype GetSampleIndex(const terrain::TerrainFieldGrid& grid, uint32 column, uint32 row) noexcept
{
    return (static_cast<qsizetype>(row) * grid.Columns) + column;
}

/// Decode every page from its own byte range and assemble the cores; shared samples must agree.
[[nodiscard]] bool ReadInspectionPages(const terrain::TerrainManifest& manifest,
                                       BorrowedView<const uint8> pagePackBytes,
                                       const terrain::TerrainFieldGrid& grid,
                                       QList<float64>& outHeightsMetres,
                                       float32& outLargestErrorMetres)
{
    const terrain::TerrainRevisionLayout& layout = manifest.GetLayout();
    const qsizetype sampleCount = static_cast<qsizetype>(terrain::GetTerrainSampleCount(grid));
    QList<float64> heights(sampleCount, 0);
    QList<uint8> isWritten(sampleCount, 0);
    float32 largestError = 0;
    const BorrowedView<const terrain::TerrainPageRecord> records = manifest.GetPageRecords();
    for (usize pageIndex = 0; pageIndex < records.GetSize(); ++pageIndex)
    {
        const terrain::TerrainPageRecord& record = records[pageIndex];
        if (record.ByteOffset > pagePackBytes.GetSize() ||
            record.ByteSize > pagePackBytes.GetSize() - record.ByteOffset)
        {
            return false;
        }
        const BorrowedView<const uint8> pageBytes{pagePackBytes.GetDataOrNull() + record.ByteOffset, record.ByteSize};
        terrain::TerrainPage page;
        if (terrain::TryReadTerrainPage(manifest, pageIndex, pageBytes, page) != terrain::TerrainCookStatus::Success)
        {
            return false;
        }
        largestError = math::Max(largestError, record.MaximumErrorMetres);
        const uint32 firstColumn = static_cast<uint32>(pageIndex % layout.PagesX) * layout.CellsPerPage;
        const uint32 firstRow = static_cast<uint32>(pageIndex / layout.PagesX) * layout.CellsPerPage;
        for (uint32 row = 0; row <= layout.CellsPerPage; ++row)
        {
            for (uint32 column = 0; column <= layout.CellsPerPage; ++column)
            {
                float64 height = 0;
                if (terrain::TryGetTerrainPageHeight(page,
                                                     static_cast<int32>(column),
                                                     static_cast<int32>(row),
                                                     height) != terrain::TerrainCookStatus::Success)
                {
                    return false;
                }
                const qsizetype index = GetSampleIndex(grid, firstColumn + column, firstRow + row);
                if (isWritten[index] != 0 && heights[index] != height)
                {
                    return false;
                }
                heights[index] = height;
                isWritten[index] = 1;
            }
        }
    }
    if (isWritten.contains(0) == true)
    {
        return false;
    }
    outHeightsMetres = Move(heights);
    outLargestErrorMetres = largestError;
    return true;
}

/// Page borders through the decoded heights, at the mesh's horizontal positions.
[[nodiscard]] QList<QList<math::Vector3>> BuildBorderLines(const terrain::TerrainRevisionLayout& layout,
                                                           const terrain::TerrainFieldGrid& grid,
                                                           const PreviewMesh& mesh,
                                                           const QList<float64>& heightsMetres)
{
    const auto pointAt = [&](uint32 column, uint32 row) {
        const qsizetype index = GetSampleIndex(grid, column, row);
        const math::Vector3 positionMesh = mesh.Positions[index];
        return math::Vector3{positionMesh.X, static_cast<float32>(heightsMetres[index]), positionMesh.Z};
    };
    QList<QList<math::Vector3>> lines;
    lines.reserve(static_cast<qsizetype>(layout.PagesX) + layout.PagesZ + 2);
    for (uint32 edge = 0; edge <= layout.PagesX; ++edge)
    {
        const uint32 column = edge * layout.CellsPerPage;
        QList<math::Vector3> line;
        line.reserve(grid.Rows);
        for (uint32 row = 0; row < grid.Rows; ++row)
        {
            line.append(pointAt(column, row));
        }
        lines.append(Move(line));
    }
    for (uint32 edge = 0; edge <= layout.PagesZ; ++edge)
    {
        const uint32 row = edge * layout.CellsPerPage;
        QList<math::Vector3> line;
        line.reserve(grid.Columns);
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            line.append(pointAt(column, row));
        }
        lines.append(Move(line));
    }
    return lines;
}
} // namespace

uint32 ChooseTerrainInspectionPageCells(uint32 cellsX, uint32 cellsZ) noexcept
{
    const uint32 common = GetGreatestCommonDivisor(cellsX, cellsZ);
    const uint32 longest = math::Max(cellsX, cellsZ);
    for (uint32 cells = 1; cells < common; ++cells)
    {
        if (common % cells == 0 && longest / cells <= MAX_TERRAIN_INSPECTION_PAGES_PER_AXIS)
        {
            return cells;
        }
    }
    return common;
}

namespace
{
/// The inspection always starts at (0,0) and uses signed heights around zero. Only the extent, spacing,
/// page size and quantum vary. An incompatible source starts a new inspection.
[[nodiscard]] bool CanReusePages(const terrain::TerrainRevisionLayout& layout, const TerrainCookedInspection& previous)
{
    return previous.Revision.IsEmpty() == false && previous.Layout.PagesX == layout.PagesX &&
           previous.Layout.PagesZ == layout.PagesZ && previous.Layout.CellsPerPage == layout.CellsPerPage &&
           previous.Layout.SpacingMetres == layout.SpacingMetres &&
           previous.Layout.Codec.QuantumMetres == layout.Codec.QuantumMetres;
}

/// Compute the inclusive edited rectangle from the actual finest samples after all layers, including rivers
/// and smoothing. The cooker expands it by the halo, so a stroke near a page edge updates both normals.
[[nodiscard]] terrain::TerrainSampleRegion
FindChangedSamples(const terrain::TerrainFieldGrid& grid, const QList<float32>& previous, const QList<float32>& next)
{
    LUDUS_REQUIRE(previous.size() == next.size());
    terrain::TerrainSampleRegion region;
    region.Minimum = {grid.Columns, grid.Rows};
    for (uint32 row = 0; row < grid.Rows; ++row)
    {
        for (uint32 column = 0; column < grid.Columns; ++column)
        {
            const qsizetype sample = GetSampleIndex(grid, column, row);
            if (previous[sample] != next[sample])
            {
                region.Minimum.X = math::Min(region.Minimum.X, static_cast<int64>(column));
                region.Minimum.Z = math::Min(region.Minimum.Z, static_cast<int64>(row));
                region.Maximum.X = math::Max(region.Maximum.X, static_cast<int64>(column));
                region.Maximum.Z = math::Max(region.Maximum.Z, static_cast<int64>(row));
            }
        }
    }
    return region;
}
} // namespace

bool CookTerrainForInspection(const QJsonObject& recipe, TerrainCookedInspection& outInspection, QString& outError)
{
    TerrainCookedInspection inspection;
    if (RefreshTerrainCookedInspection(recipe, inspection, outError) == false)
    {
        return false;
    }
    outInspection = Move(inspection);
    return true;
}

bool RefreshTerrainCookedInspection(const QJsonObject& recipe,
                                    TerrainCookedInspection& inoutInspection,
                                    QString& outError)
{
    PreviewMesh mesh;
    terrain::TerrainFieldGrid grid;
    if (BuildTerrainMesh(recipe, mesh, grid, outError) == false)
    {
        return false;
    }
    const uint32 cellsX = grid.Columns - 1;
    const uint32 cellsZ = grid.Rows - 1;
    if (grid.SpacingXMetres != grid.SpacingZMetres)
    {
        outError = QStringLiteral("Cooked pages need square cells, but these cells are %1 m along X and %2 m along Z. "
                                  "Set Depth to %3 m to match Width, or change Width.")
                       .arg(static_cast<float64>(grid.SpacingXMetres))
                       .arg(static_cast<float64>(grid.SpacingZMetres))
                       .arg(static_cast<float64>(grid.SpacingXMetres) * cellsZ);
        return false;
    }
    QList<float32> elevations;
    elevations.reserve(mesh.Positions.size());
    for (const math::Vector3& positionMesh : mesh.Positions)
    {
        elevations.append(positionMesh.Y);
    }
    const BorrowedView<const float32> elevationView{elevations.constData(), static_cast<usize>(elevations.size())};
    terrain::TerrainRevisionLayout layout;
    layout.Revision = TERRAIN_INSPECTION_REVISION;
    const QJsonObject sampledSource = recipe.value(SAMPLED_TERRAIN_FIELD).toObject();
    const bool hasSampledSource = sampledSource.isEmpty() == false;
    // BuildTerrainMesh already validated the source, including its page settings.
    layout.RecipeVersion =
        hasSampledSource == true
            ? SAMPLED_TERRAIN_RECIPE_VERSION
            : static_cast<uint32>(recipe.value(GetTerrainNoiseLayoutKey())
                                      .toInt(static_cast<int32>(terrain::TerrainNoiseLayout::CubicFade)));
    layout.FirstPage = {0, 0};
    layout.CellsPerPage = hasSampledSource == true
                              ? static_cast<uint32>(sampledSource.value(QStringLiteral("cellsPerPage")).toInt())
                              : ChooseTerrainInspectionPageCells(cellsX, cellsZ);
    layout.PagesX = cellsX / layout.CellsPerPage;
    layout.PagesZ = cellsZ / layout.CellsPerPage;
    layout.SpacingMetres = grid.SpacingXMetres;
    layout.Codec =
    {
        .Encoding = terrain::TerrainHeightEncoding::Signed32,
        .OriginMetres = 0,
        .QuantumMetres = hasSampledSource == true
                             ? static_cast<float32>(sampledSource.value(QStringLiteral("quantumMetres")).toDouble())
                             : TERRAIN_INSPECTION_QUANTUM_METRES,
    };
    TerrainCookedInspection inspection;
    terrain::TerrainManifest manifest;
    QElapsedTimer cook;
    cook.start();
    if (terrain::TryComputeTerrainFieldDigest(grid, elevationView, layout.SourceDigest) !=
        terrain::TerrainCookStatus::Success)
    {
        outError = QStringLiteral("Could not identify the terrain field. Refresh the draft and try again.");
        return false;
    }
    terrain::TerrainCookStatus cookStatus = terrain::TerrainCookStatus::Success;
    const usize pageCount = static_cast<usize>(layout.PagesX) * layout.PagesZ;
    if (CanReusePages(layout, inoutInspection) == true)
    {
        const terrain::TerrainSampleRegion region =
            FindChangedSamples(grid, inoutInspection.SourceHeightsMetres, elevations);
        if (region.Minimum.X > region.Maximum.X && layout.RecipeVersion == inoutInspection.Layout.RecipeVersion &&
            layout.SourceDigest == inoutInspection.Layout.SourceDigest)
        {
            inoutInspection.Summary = {0, pageCount};
            inoutInspection.CookNanoseconds = 0;
            return true;
        }
        if (region.Minimum.X <= region.Maximum.X)
        {
            layout.Revision = inoutInspection.Layout.Revision + 1;
            terrain::TerrainManifest base;
            cookStatus = terrain::TryReadTerrainManifest(inoutInspection.Revision.GetManifestBytes(), base);
            if (cookStatus == terrain::TerrainCookStatus::Success)
            {
                cookStatus = terrain::TryRecookTerrainRevision(base,
                                                               inoutInspection.Revision.GetPagePackBytes(),
                                                               layout,
                                                               grid,
                                                               elevationView,
                                                               region,
                                                               inspection.Revision,
                                                               inspection.Summary);
            }
        }
    }
    if (cookStatus == terrain::TerrainCookStatus::Success && inspection.Revision.IsEmpty() == true)
    {
        cookStatus = terrain::TryCookTerrainRevision(layout, grid, elevationView, inspection.Revision);
        inspection.Summary = {pageCount, 0};
    }
    inspection.CookNanoseconds = static_cast<uint64>(cook.nsecsElapsed());
    if (hasSampledSource == true && cookStatus == terrain::TerrainCookStatus::HeightOutOfRange)
    {
        outError =
            QStringLiteral("The final terrain exceeds the range of signed 32-bit pages at a height step of %1 m. "
                           "Undo the height edit or reimport the source with a larger quantumMetres.")
                .arg(static_cast<float64>(layout.Codec.QuantumMetres));
        return false;
    }
    if (cookStatus != terrain::TerrainCookStatus::Success ||
        terrain::TryReadTerrainManifest(inspection.Revision.GetManifestBytes(), manifest) !=
            terrain::TerrainCookStatus::Success ||
        ReadInspectionPages(manifest,
                            inspection.Revision.GetPagePackBytes(),
                            grid,
                            inspection.HeightsMetres,
                            inspection.LargestErrorMetres) == false)
    {
        outError = QStringLiteral("Could not cook or read back the terrain pages. Refresh the draft and try again.");
        return false;
    }
    inspection.Layout = manifest.GetLayout();
    inspection.Grid = grid;
    inspection.SourceHeightsMetres = Move(elevations);
    inspection.BorderLinesMesh = BuildBorderLines(inspection.Layout, grid, mesh, inspection.HeightsMetres);
    inoutInspection = Move(inspection);
    return true;
}

QString DescribeTerrainCookedInspection(const TerrainCookedInspection& inspection)
{
    const terrain::TerrainRevisionLayout& layout = inspection.Layout;
    return QStringLiteral("Cooked revision %1: %2 × %3 pages of %4 cells, each read back from its own bytes. "
                          "Height step %5 mm; largest error %6 mm. %7 Rebuilt %8 pages, reused %9.")
        .arg(layout.Revision)
        .arg(layout.PagesX)
        .arg(layout.PagesZ)
        .arg(layout.CellsPerPage)
        .arg(static_cast<float64>(layout.Codec.QuantumMetres) * MILLIMETRES_PER_METRE, 0, 'f', MILLIMETRE_DECIMALS)
        .arg(static_cast<float64>(inspection.LargestErrorMetres) * MILLIMETRES_PER_METRE, 0, 'f', MILLIMETRE_DECIMALS)
        .arg(layout.RecipeVersion == SAMPLED_TERRAIN_RECIPE_VERSION
                 ? QStringLiteral("Sampled heights.")
                 : QStringLiteral("Noise layout %1.").arg(layout.RecipeVersion))
        .arg(inspection.Summary.RecookedPages)
        .arg(inspection.Summary.ReusedPages);
}

namespace
{
namespace world_budget = content::world_budget;

/// Significant digits of budget times, a proposed sample spacing and a proposed extent.
constexpr int SECONDS_DIGITS = 3;
constexpr int SAMPLE_STEP_DIGITS = 4;
constexpr int EXTENT_DIGITS = 6;

QString FormatBytes(float64 bytes)
{
    return QLocale().formattedDataSize(static_cast<qint64>(bytes), 1, QLocale::DataSizeTraditionalFormat);
}

QString GetMetricLabel(world_budget::WorldMetric metric)
{
    const std::string_view name = world_budget::GetWorldMetricName(metric);
    return QString::fromLatin1(name.data(), static_cast<qsizetype>(name.size()))
        .replace(QLatin1Char('_'), QLatin1Char(' '));
}

QString FormatMetric(world_budget::WorldMetric metric, float64 value)
{
    switch (world_budget::GetWorldMetricUnit(metric))
    {
        case world_budget::WorldMetricUnit::Bytes:
            return FormatBytes(value);
        case world_budget::WorldMetricUnit::BytesPerMetre:
            return QStringLiteral("%1/m").arg(FormatBytes(value));
        case world_budget::WorldMetricUnit::Frames:
            return QString::number(value);
        case world_budget::WorldMetricUnit::Seconds:
            return QStringLiteral("%1 s").arg(value, 0, 'g', SECONDS_DIGITS);
    }
    return QString::number(value);
}

QString DescribeReduction(const world_budget::WorldBudgetReduction& reduction)
{
    switch (reduction.Kind)
    {
        case world_budget::WorldReductionKind::CoarserSampleSpacing:
            return QStringLiteral("A sample spacing of %1 m fits.")
                .arg(reduction.ProposedValue, 0, 'g', SAMPLE_STEP_DIGITS);
        case world_budget::WorldReductionKind::SmallerExtent:
            return QStringLiteral("An extent of %1 m along the longer side fits.")
                .arg(reduction.ProposedValue, 0, 'g', EXTENT_DIGITS);
        case world_budget::WorldReductionKind::LowerFoliageDensity:
            return QStringLiteral("An average of %1 plants per square metre fits. Lower the Density of the layers "
                                  "under Paint Foliage.")
                .arg(reduction.ProposedValue, 0, 'g', EXTENT_DIGITS);
        case world_budget::WorldReductionKind::SmallerResidentRadius:
            break;
    }
    return QStringLiteral("Reduce the extent or the sample count.");
}
} // namespace

QString DescribeTerrainBudget(const TerrainCookedInspection& inspection, uint32 foliagePlacements)
{
    const terrain::TerrainRevisionLayout& layout = inspection.Layout;
    const world_budget::WorldBudget& row =
        world_budget::GetNativeDesktopWorldBudget(world_budget::WorldScale::Resident);
    world_budget::WorldWorkload workload = world_budget::GetReferenceWorldWorkload(world_budget::WorldScale::Resident);
    const float64 spacing = static_cast<float64>(layout.SpacingMetres);
    workload.ExtentXMetres = static_cast<float64>(layout.PagesX) * layout.CellsPerPage * spacing;
    workload.ExtentZMetres = static_cast<float64>(layout.PagesZ) * layout.CellsPerPage * spacing;
    workload.SampleSpacingMetres = spacing;
    workload.CellsPerPage = layout.CellsPerPage;
    workload.CellsPerPatch = layout.CellsPerPage;
    workload.Encoding = layout.Codec.Encoding == terrain::TerrainHeightEncoding::Signed32
                            ? content::terrain_format::HeightEncodingTag::Signed32
                            : content::terrain_format::HeightEncodingTag::Unsigned16;
    workload.FoliagePlacementsPerSquareMetre =
        static_cast<float64>(foliagePlacements) / (workload.ExtentXMetres * workload.ExtentZMetres);
    world_budget::WorldValues values{};
    world_budget::WorldBudgetReport report;
    if (world_budget::CheckWorldBudget(workload, row, values, report) != world_budget::WorldBudgetStatus::Success)
    {
        return QStringLiteral("The landscape budget cannot estimate this revision's layout.");
    }
    const auto valueOf = [&values](world_budget::WorldMetric metric) {
        return values[static_cast<usize>(metric)].Value;
    };
    const QString costs = QStringLiteral("Estimated cost: reads %1, peak CPU %2, peak GPU %3.")
                              .arg(FormatBytes(valueOf(world_budget::WorldMetric::ReadBytesBeforeControl)))
                              .arg(FormatBytes(valueOf(world_budget::WorldMetric::PeakCpuBytes)))
                              .arg(FormatBytes(valueOf(world_budget::WorldMetric::PeakGpuBytes)));
    if (report.OverCount == 0)
    {
        return QStringLiteral("%1 Within the native desktop resident budget; frame times need a measured run.")
            .arg(costs);
    }
    const world_budget::WorldMetricResult& limiting = report.Metrics[static_cast<usize>(report.LimitingMetric)];
    QString text = QStringLiteral("%1 Over the native desktop resident budget: %2 is %3 of %4.")
                       .arg(costs)
                       .arg(GetMetricLabel(report.LimitingMetric))
                       .arg(FormatMetric(report.LimitingMetric, limiting.Value.Value))
                       .arg(FormatMetric(report.LimitingMetric, limiting.Limit));
    world_budget::WorldBudgetReduction reduction;
    if (world_budget::TryFindWorldBudgetReduction(workload, row, reduction) == world_budget::WorldBudgetStatus::Success)
    {
        return QStringLiteral("%1 %2").arg(text, DescribeReduction(reduction));
    }
    return QStringLiteral("%1 Reduce the extent, the sample count or the foliage density.").arg(text);
}
} // namespace ludus::editor
