#include "internal/saved_graph_comparison_view.h"

#include "internal/graph_comparison_run.h"
#include "internal/render_graph_targets.h"
#include "internal/rendering_experiment.h"
#include "internal/viewport_reference_capture.h"

#include <ludus/foundation/base/types.h>

#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QLabel>
#include <QMessageBox>
#include <QPair>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QUrl>
#include <QVBoxLayout>
#include <QWidget>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr qint64 MAXIMUM_MANIFEST_BYTES = qint64{2} * 1024 * 1024;
constexpr int32 VIEW_WIDTH = 1280;
constexpr int32 VIEW_HEIGHT = 800;
constexpr int32 PREVIEW_WIDTH = 300;
constexpr int32 PREVIEW_HEIGHT = 260;
constexpr int32 METRIC_PRECISION = 6;
constexpr int32 TIMING_DECIMAL_PLACES = 1;
constexpr int32 RATIO_DECIMAL_PLACES = 2;
constexpr int32 DIGEST_PREVIEW_CHARS = 12;
constexpr int32 RGB_CHANNEL_COUNT = 3;
constexpr float64 PERCENT = 100;

QString ShortDigest(const QString& hex)
{
    return hex.size() > DIGEST_PREVIEW_CHARS ? hex.left(DIGEST_PREVIEW_CHARS) : hex;
}

QLabel* AddText(QVBoxLayout& inoutLayout, const QString& text, QLatin1StringView objectName = {})
{
    QLabel* label = new QLabel(text);
    if (objectName.isEmpty() == false)
    {
        label->setObjectName(QString::fromLatin1(objectName));
    }
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    inoutLayout.addWidget(label);
    return label;
}

// SaveCapture writes a single RT1 comparison beside the HDR file. Adapt its original
// schema in memory so old and new captures share the batch viewer and its image checks.
QJsonObject MakeSingleComparison(const QJsonObject& report)
{
    const QJsonObject reference = report.value(QStringLiteral("reference")).toObject();
    const QJsonObject raster = report.value(QStringLiteral("raster")).toObject();
    const QJsonObject metrics = report.value(QStringLiteral("metrics")).toObject();
    const QString file = reference.value(QStringLiteral("file")).toString();
    const QString stem = QFileInfo(file).completeBaseName();
    const QString capture = raster.value(QStringLiteral("capture")).toString();
    // Before graph accumulation was supported the raster record only carried a frame count.
    const bool isLegacyRaster = raster.contains(QStringLiteral("capture")) == false &&
                                raster.value(QStringLiteral("frames")).isDouble() == true;
    const QString space = metrics.value(QStringLiteral("space")).toString();
    if (stem.isEmpty() == true || QFileInfo(file).fileName() != file ||
        (isLegacyRaster == false && capture != QStringLiteral("raster") && capture != QStringLiteral("graph")) ||
        (space != QStringLiteral("linear") && space != QStringLiteral("display")) ||
        metrics.value(QStringLiteral("rootMeanSquareError")).isDouble() == false)
    {
        return {};
    }
    const bool hasFailed = reference.value(QStringLiteral("failed")).toBool();
    const bool isComplete = reference.value(QStringLiteral("complete")).toBool() == true && hasFailed == false;
    const QString referenceState = hasFailed == true    ? QStringLiteral("failed")
                                   : isComplete == true ? QStringLiteral("complete")
                                                        : QStringLiteral("partial");
    const bool isPartial = isComplete == false || raster.value(QStringLiteral("stillAccumulating")).toBool() == true;
    const QString state = isPartial == true ? QStringLiteral("partial") : QStringLiteral("complete");
    const QJsonObject baseline{
        {QStringLiteral("kind"), QStringLiteral("rt1")},
        {QStringLiteral("state"), referenceState},
        {QStringLiteral("traversal"), reference.value(QStringLiteral("traversal"))},
        {QStringLiteral("error"), reference.value(QStringLiteral("error"))},
    };
    QString label = raster.value(QStringLiteral("label")).toString();
    if (label.isEmpty() == true)
    {
        const QFileInfo package(raster.value(QStringLiteral("package")).toString());
        label = package.fileName().isEmpty() == true ? stem
                                                     : package.dir().dirName() + QLatin1Char('/') + package.fileName();
    }
    const QJsonObject row{
        {QStringLiteral("label"), label},
        {QStringLiteral("state"), state},
        {QStringLiteral("image"), stem + QStringLiteral(".raster.png")},
        {QStringLiteral("difference"), stem + QStringLiteral(".difference.png")},
        {QStringLiteral("metrics"), metrics},
    };
    return {
        {QStringLiteral("width"), metrics.value(QStringLiteral("width"))},
        {QStringLiteral("height"), metrics.value(QStringLiteral("height"))},
        {QStringLiteral("state"), state},
        {QStringLiteral("baseline"), baseline},
        {QStringLiteral("referenceImage"), stem + QStringLiteral(".png")},
        {QStringLiteral("candidates"), QJsonArray{row}},
        {QStringLiteral("results"), QJsonArray{row}},
    };
}

QJsonObject ReadManifest(const QString& path, QString& outError)
{
    QFile file(path);
    if (file.open(QIODevice::ReadOnly) == false)
    {
        outError = QStringLiteral("Could not open %1. %2").arg(path, file.errorString());
        return {};
    }
    const QByteArray bytes = file.read(MAXIMUM_MANIFEST_BYTES + 1);
    if (bytes.size() > MAXIMUM_MANIFEST_BYTES)
    {
        outError = QStringLiteral("Choose a saved .comparison.json file or comparison.json from a results folder.");
        return {};
    }
    QJsonParseError parseError;
    QJsonObject run = QJsonDocument::fromJson(bytes, &parseError).object();
    if (parseError.error != QJsonParseError::NoError)
    {
        outError = QStringLiteral("The comparison file could not be read. %1. Choose an intact comparison.json.")
                       .arg(parseError.errorString());
        return {};
    }
    if (run.contains(QStringLiteral("reference")) == true && run.contains(QStringLiteral("baseline")) == false)
    {
        run = MakeSingleComparison(run);
    }
    const int32 schemaVersion = run.value(QStringLiteral("schemaVersion")).toInt(1);
    const int32 maxRows = schemaVersion >= EXPERIMENT_RESULT_SCHEMA_VERSION ? MAXIMUM_EXPERIMENT_ROWS
                                                                            : MAXIMUM_GRAPH_COMPARISON_CANDIDATES;
    const QJsonValue candidates = run.value(QStringLiteral("candidates"));
    const QJsonValue results = run.value(QStringLiteral("results"));
    const QSize extent(run.value(QStringLiteral("width")).toInt(), run.value(QStringLiteral("height")).toInt());
    if (run.value(QStringLiteral("baseline")).isObject() == false || candidates.isArray() == false ||
        results.isArray() == false || candidates.toArray().size() > maxRows ||
        results.toArray().size() > candidates.toArray().size() || extent.isEmpty() == true ||
        extent.width() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE) ||
        extent.height() > static_cast<int32>(MAXIMUM_REFERENCE_LONG_SIDE))
    {
        outError = QStringLiteral("Choose a saved .comparison.json file or comparison.json from a results folder.");
        return {};
    }
    return run;
}

void AddImage(QVBoxLayout& inoutLayout,
              const QDir& directory,
              const QString& name,
              const QString& title,
              const QSize& extent)
{
    AddText(inoutLayout, title);
    if (name.isEmpty() == true)
    {
        AddText(inoutLayout, QStringLiteral("No image was saved."));
        return;
    }
    const QFileInfo file(directory.filePath(name));
    const QString path = file.canonicalFilePath();
    if (file.fileName() != name || file.suffix() != QStringLiteral("png") || path.isEmpty() == true ||
        QFileInfo(path).absolutePath() != directory.canonicalPath())
    {
        AddText(inoutLayout, QStringLiteral("Image unavailable. Restore %1 in the results folder.").arg(name));
        return;
    }
    QImageReader reader(path, QByteArrayLiteral("png"));
    if (reader.size() != extent)
    {
        AddText(inoutLayout, QStringLiteral("Image size does not match the run. Restore the saved %1.").arg(name));
        return;
    }
    reader.setScaledSize(extent.scaled(PREVIEW_WIDTH, PREVIEW_HEIGHT, Qt::KeepAspectRatio));
    const QImage image = reader.read();
    if (image.isNull() == true)
    {
        AddText(inoutLayout, QStringLiteral("Could not read %1. Restore the saved image.").arg(name));
        return;
    }
    QLabel* label = new QLabel;
    label->setObjectName(QStringLiteral("savedComparisonThumbnail"));
    label->setAccessibleName(title);
    label->setAlignment(Qt::AlignCenter);
    label->setPixmap(QPixmap::fromImage(image));
    inoutLayout.addWidget(label);
    QPushButton* open = new QPushButton(QStringLiteral("Open full image"));
    open->setAccessibleName(QStringLiteral("Open full image for %1").arg(title));
    inoutLayout.addWidget(open);
    QObject::connect(open, &QPushButton::clicked, open, [open, path]() {
        if (QDesktopServices::openUrl(QUrl::fromLocalFile(path)) == false)
        {
            QMessageBox::warning(open,
                                 QStringLiteral("Could not open image"),
                                 QStringLiteral("Open %1 from the results folder.").arg(path));
        }
    });
}

void AddMetrics(QVBoxLayout& inoutLayout, const QJsonObject& row)
{
    const QString verdict = row.value(QStringLiteral("toleranceVerdict")).toString();
    if (verdict.isEmpty() == false)
    {
        AddText(inoutLayout,
                QStringLiteral("Verdict  %1").arg(verdict.toUpper()),
                QLatin1StringView("savedComparisonVerdict"));
    }
    const QJsonArray toleranceFailures = row.value(QStringLiteral("toleranceFailures")).toArray();
    for (const QJsonValueConstRef failure : toleranceFailures)
    {
        AddText(inoutLayout, QStringLiteral("Tolerance failed: %1").arg(failure.toString()));
    }

    const QJsonObject bindings = row.value(QStringLiteral("bindings")).toObject();
    if (bindings.isEmpty() == false)
    {
        const QString traversal = bindings.value(QStringLiteral("rayTraversal")).toString();
        const QString packageSha = ShortDigest(row.value(QStringLiteral("cookedPackageSha256")).toString());
        QStringList bindingParts;
        if (traversal.isEmpty() == false)
        {
            bindingParts.append(QStringLiteral("Traversal: %1").arg(traversal));
        }
        if (packageSha.isEmpty() == false)
        {
            bindingParts.append(QStringLiteral("Package: %1").arg(packageSha));
        }
        if (bindings.value(QStringLiteral("isCaptureProfile")).toBool(false) == true)
        {
            bindingParts.append(QStringLiteral("Capture profile"));
        }
        if (bindingParts.isEmpty() == false)
        {
            AddText(inoutLayout, bindingParts.join(QStringLiteral(" · ")));
        }
        const QString providers = DescribeQueryProviders(bindings.value(QStringLiteral("queryProviders")).toObject());
        if (providers.isEmpty() == false)
        {
            AddText(inoutLayout,
                    QStringLiteral("Query providers: %1").arg(providers),
                    QLatin1StringView("savedComparisonProviders"));
        }
    }

    if (row.contains(QStringLiteral("seed")) == true)
    {
        const QString seedPolicy = row.value(QStringLiteral("seedPolicy")).toString();
        const QString policyLabel = seedPolicy == QStringLiteral("independent_repeats")
                                        ? QStringLiteral("Independent stochastic repeat")
                                        : QStringLiteral("Matched samples");
        const int32 repeatIndex = row.value(QStringLiteral("repeatIndex")).toInt(0);
        const int32 repeatCount = row.value(QStringLiteral("repeatCount")).toInt(1);
        AddText(inoutLayout,
                QStringLiteral("%1 · Repeat %2/%3 · Seed %4")
                    .arg(policyLabel)
                    .arg(repeatIndex + 1)
                    .arg(repeatCount)
                    .arg(row.value(QStringLiteral("seed")).toString()));
    }

    if (row.contains(QStringLiteral("warmupSamples")) == true ||
        row.contains(QStringLiteral("minimumCommittedInvocations")) == true)
    {
        AddText(inoutLayout,
                QStringLiteral("Samples  requested %1 · warm-up %2 · committed %3")
                    .arg(row.value(QStringLiteral("requestedSamples")).toInteger(0))
                    .arg(row.value(QStringLiteral("warmupSamples")).toInteger(0))
                    .arg(row.value(QStringLiteral("minimumCommittedInvocations")).toInteger(0)));
    }

    const QJsonObject timings = row.value(QStringLiteral("timings")).toObject();
    if (timings.isEmpty() == false)
    {
        AddText(
            inoutLayout,
            QStringLiteral("Timing  total %1 ms (prepare %2 ms, render %3 ms)")
                .arg(timings.value(QStringLiteral("totalMilliseconds")).toDouble(0), 0, 'f', TIMING_DECIMAL_PLACES)
                .arg(timings.value(QStringLiteral("prepareMilliseconds")).toDouble(0), 0, 'f', TIMING_DECIMAL_PLACES)
                .arg(timings.value(QStringLiteral("renderMilliseconds")).toDouble(0), 0, 'f', TIMING_DECIMAL_PLACES));
    }

    const QJsonObject timeComparison = row.value(QStringLiteral("timeComparison")).toObject();
    if (timeComparison.isEmpty() == false)
    {
        AddText(inoutLayout,
                QStringLiteral("Equivalent timing  %1x vs baseline (%2 ms)")
                    .arg(timeComparison.value(QStringLiteral("speedupRatio")).toDouble(0), 0, 'f', RATIO_DECIMAL_PLACES)
                    .arg(timeComparison.value(QStringLiteral("baselineTotalMilliseconds")).toDouble(0),
                         0,
                         'f',
                         TIMING_DECIMAL_PLACES));
    }

    const QJsonObject raw = row.value(QStringLiteral("rawObservations")).toObject();
    if (raw.isEmpty() == false)
    {
        const QJsonArray mean = raw.value(QStringLiteral("meanRgb")).toArray();
        if (mean.size() == RGB_CHANNEL_COUNT)
        {
            AddText(inoutLayout,
                    QStringLiteral("Raw linear mean RGB (%1, %2, %3) · %4/%5 sampled")
                        .arg(QString::number(mean.at(0).toDouble(), 'g', METRIC_PRECISION),
                             QString::number(mean.at(1).toDouble(), 'g', METRIC_PRECISION),
                             QString::number(mean.at(2).toDouble(), 'g', METRIC_PRECISION))
                        .arg(raw.value(QStringLiteral("sampledPixels")).toInteger(0))
                        .arg(raw.value(QStringLiteral("totalPixels")).toInteger(0)));
        }
    }

    const QJsonObject metrics = row.value(QStringLiteral("metrics")).toObject();
    if (metrics.isEmpty() == true)
    {
        // A graph-output baseline row explains itself in its summary.
        const QString summary = row.value(QStringLiteral("summary")).toString();
        AddText(inoutLayout,
                summary.isEmpty() == false ? summary : QStringLiteral("No comparison metrics were saved."));
    }
    else
    {
        const QString space = metrics.value(QStringLiteral("space")).toString();
        AddText(inoutLayout,
                space == QStringLiteral("linear") ? QStringLiteral("Scene-linear RGB")
                                                  : QStringLiteral("sRGB display"));
        const QString summary = row.value(QStringLiteral("summary")).toString();
        if (summary.contains(QStringLiteral("partial diagnostic")) == true)
        {
            AddText(inoutLayout, QStringLiteral("Partial diagnostic"));
        }
        const QJsonValue compared = metrics.value(QStringLiteral("comparedPixels"));
        const QJsonValue total = metrics.value(QStringLiteral("totalPixels"));
        if (compared.isDouble() == true && total.isDouble() == true)
        {
            AddText(inoutLayout,
                    QStringLiteral("Compared pixels  %1 / %2").arg(compared.toInteger()).arg(total.toInteger()));
        }
        const QPair<QString, QString> fields[]{
            {QStringLiteral("meanAbsoluteError"), QStringLiteral("MAE")},
            {QStringLiteral("rootMeanSquareError"), QStringLiteral("RMSE")},
            {QStringLiteral("maximumAbsoluteError"), QStringLiteral("Max error")},
            {QStringLiteral("meanSignedLuminanceError"), QStringLiteral("Luminance bias")},
            {QStringLiteral("relativeMeanSquareError"), QStringLiteral("Relative MSE")},
            {QStringLiteral("peakSignalToNoiseRatio"), QStringLiteral("PSNR (dB)")},
        };
        const QJsonValue visiblyDifferent = metrics.value(QStringLiteral("visiblyDifferentFraction"));
        if (visiblyDifferent.isDouble() == true)
        {
            AddText(inoutLayout,
                    QStringLiteral("Visibly different  %1%")
                        .arg(QString::number(visiblyDifferent.toDouble() * PERCENT, 'g', METRIC_PRECISION)));
        }
        for (const QPair<QString, QString>& field : fields)
        {
            const QJsonValue value = metrics.value(field.first);
            if (value.isDouble() == true)
            {
                AddText(inoutLayout,
                        QStringLiteral("%1  %2").arg(field.second,
                                                     QString::number(value.toDouble(), 'g', METRIC_PRECISION)));
            }
        }
    }
    for (const QString& field : {QStringLiteral("message"),
                                 QStringLiteral("exportError"),
                                 QStringLiteral("comparisonError"),
                                 QStringLiteral("differenceError")})
    {
        const QString message = row.value(field).toString();
        if (message.isEmpty() == false)
        {
            AddText(inoutLayout, message);
        }
    }
}

void AddCandidate(SavedGraphComparisonView& inoutWindow,
                  QVBoxLayout& inoutLayout,
                  const QString& manifestPath,
                  const QDir& directory,
                  const QSize& extent,
                  qsizetype index,
                  const QJsonObject& candidate,
                  const QJsonObject& row,
                  const QString& runState,
                  bool canRepeatRows)
{
    const QString label =
        row.value(QStringLiteral("label")).toString(candidate.value(QStringLiteral("label")).toString());
    const QString poseName =
        row.value(QStringLiteral("poseName")).toString(candidate.value(QStringLiteral("poseName")).toString());
    const QString rowId =
        row.value(QStringLiteral("rowId")).toString(candidate.value(QStringLiteral("rowId")).toString());
    const QString missingState =
        runState == QStringLiteral("running") ? QStringLiteral("pending at save") : QStringLiteral("skipped");
    const QString state = row.value(QStringLiteral("state")).toString(missingState);
    QGroupBox* card = new QGroupBox;
    card->setObjectName(QStringLiteral("savedComparisonCandidate"));
    QVBoxLayout* layout = new QVBoxLayout(card);
    QString heading = QStringLiteral("%1. %2 · %3").arg(index + 1).arg(label, state);
    if (poseName.isEmpty() == false)
    {
        heading = QStringLiteral("%1. %2 · %3 · %4").arg(index + 1).arg(poseName, label, state);
    }
    QHBoxLayout* header = new QHBoxLayout;
    QLabel* titleLabel = new QLabel(heading);
    titleLabel->setTextFormat(Qt::PlainText);
    titleLabel->setWordWrap(true);
    titleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    header->addWidget(titleLabel, 1);
    if (canRepeatRows == true && rowId.isEmpty() == false)
    {
        QPushButton* repeat = new QPushButton(QStringLiteral("Repeat row"));
        repeat->setObjectName(QStringLiteral("savedComparisonRepeatRow"));
        repeat->setProperty("rowId", rowId);
        repeat->setAccessibleName(QStringLiteral("Repeat row %1").arg(heading));
        QObject::connect(repeat, &QPushButton::clicked, &inoutWindow, [&inoutWindow, manifestPath, rowId]() {
            Q_EMIT inoutWindow.RepeatRowRequested(manifestPath, rowId);
        });
        header->addWidget(repeat);
    }
    layout->addLayout(header);

    QHBoxLayout* columns = new QHBoxLayout;
    QVBoxLayout* render = new QVBoxLayout;
    QVBoxLayout* difference = new QVBoxLayout;
    QVBoxLayout* metrics = new QVBoxLayout;
    AddImage(*render, directory, row.value(QStringLiteral("image")).toString(), QStringLiteral("Render"), extent);
    AddImage(*difference,
             directory,
             row.value(QStringLiteral("difference")).toString(),
             QStringLiteral("Saved difference"),
             extent);
    AddMetrics(*metrics, row);
    metrics->addStretch();
    columns->addLayout(render, 1);
    columns->addLayout(difference, 1);
    columns->addLayout(metrics, 1);
    layout->addLayout(columns);
    inoutLayout.addWidget(card);
}

void AddExperimentHeader(QVBoxLayout& inoutLayout, const QJsonObject& run)
{
    const QJsonObject experiment = run.value(QStringLiteral("experiment")).toObject();
    if (experiment.isEmpty() == true)
    {
        return;
    }
    const QString name = experiment.value(QStringLiteral("name")).toString();
    const QString units = experiment.value(QStringLiteral("measurementUnits")).toString();
    const QString seedPolicy = experiment.value(QStringLiteral("seedPolicyDescription")).toString();
    const QString metrics = experiment.value(QStringLiteral("selectedMetrics")).toString();
    QStringList lines;
    if (name.isEmpty() == false)
    {
        lines.append(QStringLiteral("Experiment: %1").arg(name));
    }
    if (units.isEmpty() == false)
    {
        lines.append(QStringLiteral("Measurement space: %1").arg(units));
    }
    if (seedPolicy.isEmpty() == false)
    {
        lines.append(QStringLiteral("Seed policy: %1 (base seed %2, repetitions %3)")
                         .arg(seedPolicy, experiment.value(QStringLiteral("baseSeed")).toString())
                         .arg(experiment.value(QStringLiteral("repetitions")).toInteger(1)));
    }
    if (metrics.isEmpty() == false)
    {
        lines.append(QStringLiteral("Selected metrics: %1").arg(metrics));
    }
    const QJsonObject environment = run.value(QStringLiteral("environment")).toObject();
    const QJsonObject device = environment.value(QStringLiteral("device")).toObject();
    const QJsonObject tools = environment.value(QStringLiteral("tools")).toObject();
    if (device.isEmpty() == false)
    {
        lines.append(QStringLiteral("Device: %1 · %2 (driver %3)")
                         .arg(device.value(QStringLiteral("backend")).toString(),
                              device.value(QStringLiteral("adapterName")).toString(),
                              device.value(QStringLiteral("driverInfo")).toString().isEmpty() == false
                                  ? device.value(QStringLiteral("driverInfo")).toString()
                                  : QString::number(device.value(QStringLiteral("driverVersion")).toInteger(0))));
    }
    if (tools.isEmpty() == false)
    {
        lines.append(QStringLiteral("Tools: Ludus %1 · Qt %2 · %3")
                         .arg(tools.value(QStringLiteral("editorVersion")).toString(),
                              tools.value(QStringLiteral("qtVersion")).toString(),
                              tools.value(QStringLiteral("operatingSystem")).toString()));
    }
    QStringList revisions;
    const QString sceneDigest = ShortDigest(run.value(QStringLiteral("sceneIdentity")).toString());
    const QString generationDigest = ShortDigest(run.value(QStringLiteral("graphGeneration")).toString());
    const QString worldDigest = ShortDigest(run.value(QStringLiteral("worldFileSha256")).toString());
    if (worldDigest.isEmpty() == false)
    {
        revisions.append(QStringLiteral("World %1").arg(worldDigest));
    }
    if (sceneDigest.isEmpty() == false)
    {
        revisions.append(QStringLiteral("Scene %1").arg(sceneDigest));
    }
    if (generationDigest.isEmpty() == false)
    {
        revisions.append(QStringLiteral("Graph %1").arg(generationDigest));
    }
    if (revisions.isEmpty() == false)
    {
        lines.append(QStringLiteral("Input revisions: %1").arg(revisions.join(QStringLiteral(" · "))));
    }
    AddText(inoutLayout, lines.join(QLatin1Char('\n')), QLatin1StringView("savedComparisonExperimentSummary"));

    // Highlight single-row repeat linkage and changed inputs when present.
    const QString parentManifest = run.value(QStringLiteral("parentManifest")).toString();
    if (parentManifest.isEmpty() == false)
    {
        const QString repeatedRow = run.value(QStringLiteral("repeatedRowId")).toString();
        const QJsonArray changes = run.value(QStringLiteral("inputChanges")).toArray();
        QStringList changeLines;
        changeLines.append(QStringLiteral("Single-row repeat of %1 from %2").arg(repeatedRow, parentManifest));
        if (changes.isEmpty() == true)
        {
            changeLines.append(QStringLiteral("Inputs unchanged relative to parent run."));
        }
        else
        {
            changeLines.append(QStringLiteral("Changed inputs (%1):").arg(changes.size()));
            for (const QJsonValueConstRef value : changes)
            {
                changeLines.append(
                    QStringLiteral("  • %1").arg(value.toObject().value(QStringLiteral("summary")).toString()));
            }
        }
        AddText(inoutLayout, changeLines.join(QLatin1Char('\n')), QLatin1StringView("savedComparisonInputChanges"));
    }

    // Show stochastic repeat uncertainty separately from matched-sample comparisons.
    const QJsonArray repeatSummary = run.value(QStringLiteral("repeatSummary")).toArray();
    QStringList uncertaintyLines;
    for (const QJsonValueConstRef value : repeatSummary)
    {
        const QJsonObject group = value.toObject();
        if (group.value(QStringLiteral("comparisonKind")).toString() !=
            QStringLiteral("independent_stochastic_repeats"))
        {
            continue;
        }
        const QJsonObject rmse = group.value(QStringLiteral("rootMeanSquareError")).toObject();
        if (rmse.contains(QStringLiteral("sampleStandardDeviation")) == true)
        {
            uncertaintyLines.append(
                QStringLiteral("%1 · %2: RMSE mean %3 ± %4 (SE %5, n=%6)")
                    .arg(group.value(QStringLiteral("poseName")).toString(),
                         group.value(QStringLiteral("label")).toString(),
                         QString::number(rmse.value(QStringLiteral("mean")).toDouble(), 'g', METRIC_PRECISION),
                         QString::number(rmse.value(QStringLiteral("sampleStandardDeviation")).toDouble(),
                                         'g',
                                         METRIC_PRECISION),
                         QString::number(rmse.value(QStringLiteral("standardError")).toDouble(), 'g', METRIC_PRECISION))
                    .arg(rmse.value(QStringLiteral("count")).toInteger(0)));
        }
    }
    if (uncertaintyLines.isEmpty() == false)
    {
        AddText(inoutLayout,
                QStringLiteral("Independent stochastic repeat uncertainty:\n") +
                    uncertaintyLines.join(QLatin1Char('\n')),
                QLatin1StringView("savedComparisonRepeatUncertainty"));
    }
}
} // namespace

SavedGraphComparisonView::SavedGraphComparisonView(QWidget* parentOrNull) : QWidget(parentOrNull, Qt::Window) {}

SavedGraphComparisonView* CreateSavedGraphComparisonView(const QString& manifestPath,
                                                         QWidget* parentOrNull,
                                                         QString& outError,
                                                         bool canRepeatRows)
{
    const QJsonObject run = ReadManifest(manifestPath, outError);
    if (run.isEmpty() == true)
    {
        return nullptr;
    }
    const QDir directory = QFileInfo(manifestPath).absoluteDir();
    const QSize extent(run.value(QStringLiteral("width")).toInt(), run.value(QStringLiteral("height")).toInt());
    const QString state = run.value(QStringLiteral("state")).toString();
    SavedGraphComparisonView* window = new SavedGraphComparisonView(parentOrNull);
    window->setObjectName(QStringLiteral("savedGraphComparisonView"));
    window->setWindowTitle(run.value(QStringLiteral("isExperiment")).toBool(false) == true
                               ? QStringLiteral("Saved rendering experiment")
                               : QStringLiteral("Saved graph comparison"));
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->resize(VIEW_WIDTH, VIEW_HEIGHT);
    QVBoxLayout* layout = new QVBoxLayout(window);
    AddText(*layout,
            QStringLiteral("%1 · %2 × %3 · %4")
                .arg(directory.dirName())
                .arg(extent.width())
                .arg(extent.height())
                .arg(state));
    AddExperimentHeader(*layout, run);
    AddText(*layout,
            QStringLiteral("Saved differences show per-pixel luminance changes. Orange is brighter, blue is "
                           "darker, and grey marks pixels without a comparison. Older runs use red instead of "
                           "orange."));
    QHBoxLayout* body = new QHBoxLayout;
    QVBoxLayout* baselineLayout = new QVBoxLayout;
    const QJsonObject baseline = run.value(QStringLiteral("baseline")).toObject();
    const QString source = baseline.value(QStringLiteral("source")).toString();
    // Runs before baseline kinds were recorded used RT1 without a source and a display image with one.
    const QString kind = baseline.value(QStringLiteral("kind"))
                             .toString(source.isEmpty() == true ? QStringLiteral("rt1") : QStringLiteral("image"));
    QString baselineName = QStringLiteral("RT1");
    if (kind == QStringLiteral("image"))
    {
        baselineName = QFileInfo(source).fileName();
    }
    else if (kind == QStringLiteral("graph"))
    {
        baselineName = QStringLiteral("Graph output 1 · %1").arg(baseline.value(QStringLiteral("label")).toString());
    }
    if (kind == QStringLiteral("none"))
    {
        AddText(*baselineLayout, QStringLiteral("No baseline · outputs were rendered without differences or metrics."));
    }
    else
    {
        const QString image = run.value(QStringLiteral("referenceImage")).toString(QStringLiteral("baseline.png"));
        const QString title = run.contains(QStringLiteral("referenceImage")) == true
                                  ? QStringLiteral("Reference image")
                                  : QStringLiteral("Shared baseline");
        AddImage(*baselineLayout, directory, image, title, extent);
        AddText(*baselineLayout,
                QStringLiteral("%1 · %2").arg(baselineName, baseline.value(QStringLiteral("state")).toString()));
    }
    const QString traversal = baseline.value(QStringLiteral("traversal")).toString();
    if (traversal.isEmpty() == false)
    {
        AddText(*baselineLayout, traversal);
    }
    const QString error = baseline.value(QStringLiteral("error")).toString();
    if (error.isEmpty() == false)
    {
        AddText(*baselineLayout, error);
    }
    baselineLayout->addStretch();
    body->addLayout(baselineLayout);

    QScrollArea* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    QWidget* series = new QWidget;
    QVBoxLayout* seriesLayout = new QVBoxLayout(series);
    const QJsonArray candidates = run.value(QStringLiteral("candidates")).toArray();
    const QJsonArray results = run.value(QStringLiteral("results")).toArray();
    for (qsizetype index = 0; index < candidates.size(); ++index)
    {
        const QJsonObject result = index < results.size() ? results.at(index).toObject() : QJsonObject{};
        AddCandidate(*window,
                     *seriesLayout,
                     manifestPath,
                     directory,
                     extent,
                     index,
                     candidates.at(index).toObject(),
                     result,
                     state,
                     canRepeatRows);
    }
    seriesLayout->addStretch();
    scroll->setWidget(series);
    body->addWidget(scroll, 1);
    layout->addLayout(body);
    return window;
}

SavedGraphComparisonView* OpenSavedGraphComparison(QWidget& inoutParent, const QString& directory, bool canRepeatRows)
{
    const QString path = QFileDialog::getOpenFileName(&inoutParent,
                                                      QStringLiteral("Open saved graph comparison"),
                                                      directory,
                                                      QStringLiteral("Comparison files (*.json)"));
    if (path.isEmpty() == true)
    {
        return nullptr;
    }
    QString error;
    SavedGraphComparisonView* windowOrNull = CreateSavedGraphComparisonView(path, &inoutParent, error, canRepeatRows);
    if (windowOrNull == nullptr)
    {
        QMessageBox::warning(&inoutParent, QStringLiteral("Could not open comparison"), error);
        return nullptr;
    }
    windowOrNull->show();
    return windowOrNull;
}
} // namespace ludus::editor
