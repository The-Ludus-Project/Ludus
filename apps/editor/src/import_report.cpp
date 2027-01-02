#include "internal/import_report.h"

#include <QFileInfo>
#include <ludus/foundation/base/types.h>

#include <ludus/content/scene_format/luscn.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QJsonArray>
#include <QJsonValue>
#include <QStringList>

namespace ludus::editor
{
namespace
{
namespace format = content::scene_format;
namespace math = foundation::math;
using foundation::core::int32;
/// Reports written before the cooked format version was recorded describe version 4 bundles.
constexpr foundation::int64 UNRECORDED_SCENE_FORMAT_VERSION = format::VERSION_4;
/// Unit of the report's voxel cell size.
constexpr foundation::float64 MICROMETRES_PER_METRE = 1000000.0;

[[nodiscard]] QString FormatCount(const QJsonObject& object, const QString& key)
{
    return QString::number(object.value(key).toInteger());
}

[[nodiscard]] QString FormatMebibytes(foundation::int64 bytes)
{
    return QStringLiteral("%1 MiB").arg(static_cast<foundation::float64>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

/// Report angles are in radians; percentages come from shares in [0, 1].
constexpr foundation::float64 PERCENT = 100.0;

[[nodiscard]] QString FormatComponents(const QJsonArray& values)
{
    constexpr int32 SIGNIFICANT_DIGITS = 4;
    QStringList components;
    for (const QJsonValue value : values)
    {
        components.append(QString::number(value.toDouble(), 'g', SIGNIFICANT_DIGITS));
    }
    return components.join(QStringLiteral(", "));
}

/// The light that the import separated from the environment, or why it left the environment unchanged.
[[nodiscard]] QString DescribeSeparatedSun(const QJsonObject& sun)
{
    if (sun.value(QStringLiteral("outcome")).toString() != QStringLiteral("separated"))
    {
        const QString reason = sun.value(QStringLiteral("reason")).toString();
        return QStringLiteral("Sun: %1%2 (peak %3× the mean radiance, %4 texels at the peak value)")
            .arg(reason.left(1).toUpper(),
                 reason.mid(1),
                 QString::number(sun.value(QStringLiteral("peak_to_mean_ratio")).toDouble(), 'f', 0),
                 FormatCount(sun, QStringLiteral("plateau_texels")));
    }
    const QJsonArray direction = sun.value(QStringLiteral("direction_to_sun")).toArray();
    const foundation::float64 height = direction.at(1).toDouble();
    const foundation::float64 elevation =
        math::RadiansToDegrees(math::Atan2(height, math::Sqrt(math::Max(1 - height * height, foundation::float64{0}))));
    return QStringLiteral("Sun: separated into a directional light, elevation %1°, direction to sun (%2), illuminance "
                          "(%3) lux, angular radius %4°, %5% of the horizontal irradiance")
        .arg(QString::number(elevation, 'f', 1),
             FormatComponents(direction),
             FormatComponents(sun.value(QStringLiteral("irradiance_lux")).toArray()),
             QString::number(math::RadiansToDegrees(sun.value(QStringLiteral("angular_radius_radians")).toDouble()),
                             'f',
                             2),
             QString::number(sun.value(QStringLiteral("horizontal_irradiance_share")).toDouble() * PERCENT, 'f', 1));
}

[[nodiscard]] QString DescribeBestEffortReport(const QJsonObject& report)
{
    const QJsonObject source = report.value(QStringLiteral("source")).toObject();
    const QJsonObject cooked = report.value(QStringLiteral("cooked")).toObject();
    const QJsonObject lights = source.value(QStringLiteral("lights")).toObject();
    foundation::int64 otherLights = 0;
    for (const QString& key :
         {QStringLiteral("point"), QStringLiteral("spot"), QStringLiteral("distant"), QStringLiteral("other")})
    {
        otherLights += lights.value(key).toInteger();
    }
    QStringList lines;
    lines.append(QStringLiteral("Importer: %1 (%2)")
                     .arg(report.value(QStringLiteral("importer")).toString(),
                          report.value(QStringLiteral("entry")).toString()));
    lines.append(QStringLiteral("Source: %1 files, %2 placements, %3 vertices, %4 materials, %5 textures")
                     .arg(FormatCount(source, QStringLiteral("files")),
                          FormatCount(source, QStringLiteral("placements")),
                          FormatCount(source, QStringLiteral("vertices")),
                          FormatCount(source, QStringLiteral("materials")),
                          FormatCount(source, QStringLiteral("textures"))));
    const QJsonObject voxels = report.value(QStringLiteral("voxels")).toObject();
    if (voxels.isEmpty() == false)
    {
        const QJsonArray size = voxels.value(QStringLiteral("size")).toArray();
        const foundation::float64 cellMetres =
            voxels.value(QStringLiteral("cell_size_micrometres")).toDouble() / MICROMETRES_PER_METRE;
        lines.append(QStringLiteral("Voxels: %1 × %2 × %3 cells of %4 m, %5 exposed faces in %6 of %7 chunks")
                         .arg(QString::number(size.at(0).toInteger()),
                              QString::number(size.at(1).toInteger()),
                              QString::number(size.at(2).toInteger()),
                              QString::number(cellMetres),
                              FormatCount(voxels, QStringLiteral("faces")),
                              FormatCount(voxels, QStringLiteral("chunks_with_faces")),
                              FormatCount(voxels, QStringLiteral("chunks"))));
    }
    lines.append(QStringLiteral("Source lights: %1 area (emissive), %2 environment, %3 punctual/other")
                     .arg(FormatCount(lights, QStringLiteral("area")),
                          FormatCount(lights, QStringLiteral("infinite")),
                          QString::number(otherLights)));
    const QJsonObject environment = report.value(QStringLiteral("environment")).toObject();
    const QString environmentFile = environment.value(QStringLiteral("file")).toString();
    if (environment.isEmpty() == true)
    {
        lines.append(QStringLiteral("Environment: none"));
    }
    else if (environmentFile.isEmpty() == true)
    {
        lines.append(QStringLiteral("Environment: authored constant radiance"));
    }
    else
    {
        lines.append(QStringLiteral("Environment: %1 (%2)")
                         .arg(environmentFile, environment.value(QStringLiteral("fallback")).toString()));
    }
    const QJsonObject sun = environment.value(QStringLiteral("sun")).toObject();
    if (sun.isEmpty() == false)
    {
        lines.append(DescribeSeparatedSun(sun));
    }
    const foundation::int64 vertices = cooked.value(QStringLiteral("vertices")).toInteger();
    const foundation::int64 bytes = cooked.value(QStringLiteral("bundle_bytes")).toInteger();
    // The report describes one source cook. World assembly has its own byte limits.
    const foundation::int64 version =
        cooked.value(QStringLiteral("scene_format_version")).toInteger(UNRECORDED_SCENE_FORMAT_VERSION);
    const bool isImportProfile =
        version >= format::VERSION_5 && format::IsSupportedVersion(static_cast<foundation::uint32>(version)) == true;
    const format::BundleLimits& limits =
        isImportProfile == true ? format::IMPORT_LIMITS : format::RESIDENT_REFERENCE_LIMITS;
    lines.append(QStringLiteral("Cooked: %1/%2 meshes, %3/%4 materials, %5/%6 textures, %7 objects")
                     .arg(FormatCount(cooked, QStringLiteral("meshes")),
                          QString::number(limits.Meshes),
                          FormatCount(cooked, QStringLiteral("materials")),
                          QString::number(limits.Materials),
                          FormatCount(cooked, QStringLiteral("textures")),
                          QString::number(limits.Textures),
                          FormatCount(cooked, QStringLiteral("objects"))));
    const bool isDryRun = report.value(QStringLiteral("dry_run")).toBool();
    const QString geometryBudget = version >= format::VERSION_5
                                       ? QStringLiteral("%1 vertices (bundle byte budget)").arg(vertices)
                                       : QStringLiteral("%1 of %2 vertices").arg(vertices).arg(limits.Vertices);
    lines.append(QStringLiteral("Budget: %1; %2; %3 placements dropped")
                     .arg(geometryBudget,
                          isDryRun == true
                              ? QStringLiteral("source bundle and combined World sizes checked on import")
                              : QStringLiteral("%1 of %2")
                                    .arg(FormatMebibytes(bytes),
                                         FormatMebibytes(static_cast<foundation::int64>(limits.BundleBytes))),
                          FormatCount(cooked, QStringLiteral("dropped_placements"))));
    const foundation::int64 materialTexturePayloadBytes =
        cooked.value(QStringLiteral("material_texture_payload_bytes")).toInteger(-1);
    if (isDryRun == false && materialTexturePayloadBytes >= 0)
    {
        lines.append(QStringLiteral("Cooked material texture payload: %1 bytes").arg(materialTexturePayloadBytes));
    }
    QStringList fallbacks;
    for (const QJsonValue value : report.value(QStringLiteral("diagnostics")).toArray())
    {
        const QJsonObject diagnostic = value.toObject();
        const QString severity = diagnostic.value(QStringLiteral("severity")).toString();
        if (severity == QStringLiteral("info"))
        {
            continue;
        }
        fallbacks.append(QStringLiteral("  %1 %2 ×%3: %4")
                             .arg(severity,
                                  diagnostic.value(QStringLiteral("code")).toString(),
                                  FormatCount(diagnostic, QStringLiteral("count")),
                                  diagnostic.value(QStringLiteral("message")).toString()));
    }
    lines.append(fallbacks.isEmpty() == true ? QStringLiteral("Fallbacks: none")
                                             : QStringLiteral("Fallbacks:\n") + fallbacks.join(QLatin1Char('\n')));
    return lines.join(QLatin1Char('\n'));
}

[[nodiscard]] QString DescribeReferenceReport(const QJsonObject& manifest)
{
    QStringList lines;
    lines.append(
        QStringLiteral("Importer: pbrt-reference-v1 (%1)").arg(manifest.value(QStringLiteral("source")).toString()));
    lines.append(QStringLiteral("Source: %1 PLY meshes, %2 triangles")
                     .arg(FormatCount(manifest, QStringLiteral("source_ply_meshes")),
                          FormatCount(manifest, QStringLiteral("source_triangles"))));
    lines.append(QStringLiteral("Cooked: %1 meshes, %2 materials, %3 objects, %4 triangles, %5")
                     .arg(FormatCount(manifest, QStringLiteral("meshes")),
                          FormatCount(manifest, QStringLiteral("materials")),
                          FormatCount(manifest, QStringLiteral("items")),
                          FormatCount(manifest, QStringLiteral("cooked_triangles")),
                          FormatMebibytes(manifest.value(QStringLiteral("bytes")).toInteger())));
    QStringList approximations;
    for (const QJsonValue value : manifest.value(QStringLiteral("approximations")).toArray())
    {
        approximations.append(QStringLiteral("  ") + value.toString());
    }
    lines.append(approximations.isEmpty() == true
                     ? QStringLiteral("Fallbacks: none")
                     : QStringLiteral("Fallbacks:\n") + approximations.join(QLatin1Char('\n')));
    return lines.join(QLatin1Char('\n'));
}
} // namespace

ImportSource SplitImportSource(const QString& path)
{
    const QFileInfo info(path);
    if (info.isDir() == true)
    {
        return {info.absoluteFilePath(), {}};
    }
    return {info.absolutePath(), info.fileName()};
}

QString DescribeImportReport(const QJsonObject& report)
{
    // pbrt-best-effort-v1, gltf-best-effort-v1, obj-best-effort-v1, ludus-scene-v1 and voxel-chunk-mesh-v1 share
    // one report schema.
    const QString importer = report.value(QStringLiteral("importer")).toString();
    const bool isBestEffort = importer.endsWith(QStringLiteral("-best-effort-v1")) == true ||
                              importer == QStringLiteral("ludus-scene-v1") ||
                              importer == QStringLiteral("voxel-chunk-mesh-v1");
    return isBestEffort == true ? DescribeBestEffortReport(report) : DescribeReferenceReport(report);
}

QString DescribeImportOptions(const QJsonValue& options)
{
    if (options.isObject() == false)
    {
        return QStringLiteral("Import options: not recorded. This import predates stored import options, so "
                              "Reimport starts from the default options (source lighting).");
    }
    const QString environment = options.toObject().value(QStringLiteral("environment_file")).toString();
    const QString sun = options.toObject().value(QStringLiteral("separate_environment_sun")).toBool() == true
                            ? QStringLiteral("; separate the environment's sun")
                            : QString();
    return (environment.isEmpty() == true
                ? QStringLiteral("Import options: source lighting")
                : QStringLiteral("Import options: lighting environment %1").arg(environment)) +
           sun;
}

QString DescribeImportPreview(const QJsonObject& response)
{
    QString text = DescribeImportReport(response.value(QStringLiteral("report")).toObject());
    if (response.contains(QStringLiteral("import_options")) == true)
    {
        text += QStringLiteral("\n") + DescribeImportOptions(response.value(QStringLiteral("import_options")));
    }
    const QString rejection = response.value(QStringLiteral("reference_rejection")).toString();
    if (rejection.isEmpty() == false)
    {
        text += QStringLiteral("\nReference profile declined this scene (%1); using best effort.").arg(rejection);
    }
    return text;
}

QString DescribeImportReports(const QJsonObject& response)
{
    const QJsonObject reports = response.value(QStringLiteral("import_reports")).toObject();
    const QJsonObject sources = response.value(QStringLiteral("import_sources")).toObject();
    QStringList identities = reports.keys();
    for (const QString& identity : sources.keys())
    {
        if (reports.contains(identity) == false)
        {
            identities.append(identity);
        }
    }
    identities.sort();
    QStringList blocks;
    for (const QString& identity : identities)
    {
        QStringList lines{QStringLiteral("Import %1").arg(identity)};
        if (sources.contains(identity) == true)
        {
            const QJsonObject source = sources.value(identity).toObject();
            const QString origin = source.value(QStringLiteral("source_origin")).toString();
            if (origin.isEmpty() == false)
            {
                lines.append(QStringLiteral("Source: %1").arg(origin));
            }
            lines.append(DescribeImportOptions(source.value(QStringLiteral("import_options"))));
        }
        if (reports.contains(identity) == true)
        {
            lines.append(DescribeImportReport(reports.value(identity).toObject()));
        }
        blocks.append(lines.join(QLatin1Char('\n')));
    }
    return blocks.join(QStringLiteral("\n\n"));
}
} // namespace ludus::editor
