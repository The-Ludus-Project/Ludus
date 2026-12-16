#include "internal/world_terrain_sampled_heights.h"

#include "internal/world_terrain.h"
#include "internal/world_terrain_cook.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace math = foundation::math;

constexpr int64 MAX_SAMPLED_TERRAIN_FILE_BYTES = int64{128} * 1024;
constexpr qsizetype SAMPLED_TERRAIN_FIELDS = 4;
/// Lower height step for signed 32-bit pages, with headroom beyond the sampled elevation range.
constexpr float64 MIN_QUANTUM_METRES = 1.0 / 8388608.0;
/// Width and depth limits of the World terrain component, in metres.
constexpr float64 MAX_EXTENT_METRES = 256;
/// Authored local terrain elevations use the World terrain component's metre range.
constexpr float64 MAX_ELEVATION_METRES = 128;

[[nodiscard]] bool IsSampleCountAdmitted(qsizetype samples)
{
    return samples >= 2 && samples <= MAX_TERRAIN_SAMPLES_PER_AXIS;
}

[[nodiscard]] bool IsExactlyRepresentable(float64 value)
{
    return static_cast<float64>(static_cast<float32>(value)) == value;
}

[[nodiscard]] bool IsTerrainSpacingAdmitted(float64 spacingMetres, uint32 cells)
{
    const float64 extentMetres = spacingMetres * cells;
    if (extentMetres < 1 || extentMetres > MAX_EXTENT_METRES)
    {
        return false;
    }
    for (uint32 sample = 0; sample <= cells; ++sample)
    {
        if (IsExactlyRepresentable((static_cast<float64>(sample) - (0.5 * cells)) * spacingMetres) == false)
        {
            return false;
        }
    }
    return true;
}
} // namespace

bool ReadSampledTerrainHeights(const QJsonObject& source, SampledTerrainHeights& outHeights, QString& outError)
{
    const QJsonArray rows = source.value(QStringLiteral("rows")).toArray();
    const qsizetype columns = rows.isEmpty() == true ? 0 : rows.first().toArray().size();
    if (IsSampleCountAdmitted(rows.size()) == false || IsSampleCountAdmitted(columns) == false)
    {
        outError =
            QStringLiteral("Sampled heights require 2–%1 samples on each axis. Export a field within that limit.")
                .arg(MAX_TERRAIN_SAMPLES_PER_AXIS);
        return false;
    }
    const uint32 cellsX = static_cast<uint32>(columns - 1);
    const uint32 cellsZ = static_cast<uint32>(rows.size() - 1);
    const float64 spacingMetres = source.value(QStringLiteral("spacingMetres")).toDouble();
    if (spacingMetres <= 0 || spacingMetres > MAX_EXTENT_METRES || IsExactlyRepresentable(spacingMetres) == false ||
        IsTerrainSpacingAdmitted(spacingMetres, cellsX) == false ||
        IsTerrainSpacingAdmitted(spacingMetres, cellsZ) == false)
    {
        outError = QStringLiteral("Sample spacing must place every sample exactly in the preview, with Width and Depth "
                                  "between 1 and %1 m. Export a grid with an exact binary32 spacing and positions, "
                                  "such as a 1 m grid.")
                       .arg(MAX_EXTENT_METRES);
        return false;
    }
    const int32 pageCells = source.value(QStringLiteral("cellsPerPage")).toInt();
    const uint32 cellsPerPage = pageCells > 0 ? static_cast<uint32>(pageCells) : 0;
    if (cellsPerPage == 0 || cellsX % cellsPerPage != 0 || cellsZ % cellsPerPage != 0 ||
        cellsX / cellsPerPage > MAX_TERRAIN_INSPECTION_PAGES_PER_AXIS ||
        cellsZ / cellsPerPage > MAX_TERRAIN_INSPECTION_PAGES_PER_AXIS)
    {
        outError =
            QStringLiteral("Set cellsPerPage to a common divisor of %1 and %2 cells that leaves at most %3 pages "
                           "on each axis, or export a field with compatible dimensions.")
                .arg(cellsX)
                .arg(cellsZ)
                .arg(MAX_TERRAIN_INSPECTION_PAGES_PER_AXIS);
        return false;
    }
    const float64 quantumMetres = source.value(QStringLiteral("quantumMetres")).toDouble();
    if (quantumMetres < MIN_QUANTUM_METRES || quantumMetres > MAX_ELEVATION_METRES ||
        IsExactlyRepresentable(quantumMetres) == false)
    {
        outError = QStringLiteral("Choose an exact binary32 quantumMetres from %1 to %2 m for the cooked height step.")
                       .arg(MIN_QUANTUM_METRES, 0, 'g', QLocale::FloatingPointShortest)
                       .arg(MAX_ELEVATION_METRES);
        return false;
    }
    const QJsonObject geography = source.value(QStringLiteral("copernicus")).toObject();
    const bool hasSurvey = geography.isEmpty() == false;
    if (hasSurvey == true)
    {
        constexpr qsizetype SURVEY_FIELDS = 7;
        constexpr qsizetype DIGEST_LENGTH = 64;
        constexpr qsizetype MAX_METADATA_LENGTH = 512;
        constexpr float64 MAX_LATITUDE = 85;
        constexpr float64 MAX_LONGITUDE = 180;
        constexpr float64 MIN_DATUM_METRES = -500;
        constexpr float64 MAX_DATUM_METRES = 9000;
        const QString digest = geography.value(QStringLiteral("sourceDigest")).toString();
        const float64 longitude = geography.value(QStringLiteral("longitude")).toDouble();
        const float64 datumMetres = geography.value(QStringLiteral("datumMetres")).toDouble();
        if (geography.size() != SURVEY_FIELDS || geography.value(QStringLiteral("latitude")).isDouble() == false ||
            geography.value(QStringLiteral("longitude")).isDouble() == false ||
            geography.value(QStringLiteral("datumMetres")).isDouble() == false ||
            math::Abs(geography.value(QStringLiteral("latitude")).toDouble()) > MAX_LATITUDE ||
            longitude < -MAX_LONGITUDE || longitude >= MAX_LONGITUDE || datumMetres < MIN_DATUM_METRES ||
            datumMetres > MAX_DATUM_METRES || digest.size() != DIGEST_LENGTH ||
            QByteArray::fromHex(digest.toLatin1()).toHex() != digest.toLatin1())
        {
            outError = QStringLiteral("Reimport Earth terrain to restore its geographic reference.");
            return false;
        }
        for (const QString& key : {QStringLiteral("tile"), QStringLiteral("notice"), QStringLiteral("terms")})
        {
            const QString text = geography.value(key).toString();
            if (text.isEmpty() == true || text.size() > MAX_METADATA_LENGTH)
            {
                outError = QStringLiteral("Reimport Earth terrain to restore its source and credit.");
                return false;
            }
        }
    }
    if (source.size() != SAMPLED_TERRAIN_FIELDS + (hasSurvey == true ? 1 : 0))
    {
        outError = QStringLiteral("Export sampled heights with rows, spacingMetres, cellsPerPage and quantumMetres.");
        return false;
    }
    SampledTerrainHeights heights;
    heights.Grid =
    {
        .Columns = static_cast<uint32>(columns),
        .Rows = static_cast<uint32>(rows.size()),
        .SpacingXMetres = static_cast<float32>(spacingMetres),
        .SpacingZMetres = static_cast<float32>(spacingMetres),
    };
    heights.CellsPerPage = cellsPerPage;
    heights.QuantumMetres = static_cast<float32>(quantumMetres);
    heights.ElevationsMetres.reserve(columns * rows.size());
    for (const QJsonValue row : rows)
    {
        const QJsonArray samples = row.toArray();
        if (samples.size() != columns)
        {
            outError = QStringLiteral("Export a rectangular field with %1 elevations in every row.").arg(columns);
            return false;
        }
        for (const QJsonValue sample : samples)
        {
            const float64 elevationMetres = sample.toDouble();
            if (sample.isDouble() == false || math::Abs(elevationMetres) > MAX_ELEVATION_METRES ||
                IsExactlyRepresentable(elevationMetres) == false)
            {
                outError = QStringLiteral("Sampled heights must be exact binary32 numbers within ±%1 m. Export the "
                                          "stored float values as JSON numbers with enough digits to preserve them.")
                               .arg(MAX_ELEVATION_METRES);
                return false;
            }
            heights.ElevationsMetres.append(static_cast<float32>(elevationMetres));
        }
    }
    outHeights = Move(heights);
    return true;
}

void SetSampledTerrainSource(const QJsonObject& source, QJsonObject& inoutRecipe)
{
    const QJsonArray rows = source.value(QStringLiteral("rows")).toArray();
    const float64 spacingMetres = source.value(QStringLiteral("spacingMetres")).toDouble();
    inoutRecipe.insert(QStringLiteral("shape"), QString(SAMPLED_TERRAIN_SHAPE));
    inoutRecipe.insert(SAMPLED_TERRAIN_FIELD, source);
    inoutRecipe.insert(QStringLiteral("width"),
                       spacingMetres * static_cast<float64>(rows.first().toArray().size() - 1));
    inoutRecipe.insert(QStringLiteral("depth"), spacingMetres * static_cast<float64>(rows.size() - 1));
    SetTerrainRecipeVersion(inoutRecipe);
}

bool ImportSampledTerrainHeights(const QString& path, QJsonObject& outSource, QString& outError)
{
    const QFileInfo source(path);
    QFile file(path);
    if (source.isFile() == false || source.size() > MAX_SAMPLED_TERRAIN_FILE_BYTES ||
        file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Open a readable sampled height JSON file no larger than %1 bytes.")
                       .arg(MAX_SAMPLED_TERRAIN_FILE_BYTES);
        return false;
    }
    const QByteArray bytes = file.read(MAX_SAMPLED_TERRAIN_FILE_BYTES + 1);
    if (bytes.size() > MAX_SAMPLED_TERRAIN_FILE_BYTES || file.error() != QFileDevice::NoError)
    {
        outError =
            QStringLiteral("Could not read the sampled heights within the file limit. Export a smaller JSON file.");
        return false;
    }
    const QJsonDocument document = QJsonDocument::fromJson(bytes);
    if (document.isObject() == false)
    {
        outError = QStringLiteral("Export sampled heights as a JSON object with rows, spacingMetres, cellsPerPage "
                                  "and quantumMetres.");
        return false;
    }
    const QJsonObject object = document.object();
    SampledTerrainHeights heights;
    if (ReadSampledTerrainHeights(object, heights, outError) == false)
    {
        return false;
    }
    outSource = object;
    return true;
}
} // namespace ludus::editor
