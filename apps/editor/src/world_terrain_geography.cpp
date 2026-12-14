#include "internal/world_terrain_geography.h"

#if !defined(Q_OS_WASM)
#    include "internal/world_celestial_light.h"
#    include "internal/world_terrain_sampled_heights.h"

#    include <ludus/foundation/base/core.h>

#    include <QDialog>
#    include <QDialogButtonBox>
#    include <QDoubleSpinBox>
#    include <QFile>
#    include <QFileInfo>
#    include <QFormLayout>
#    include <QJsonDocument>
#    include <QLabel>
#    include <QProcess>
#    include <QPushButton>
#    include <QTimer>

namespace ludus::editor
{
using namespace foundation;

bool ChooseGeographicTerrain(QWidget& inoutParent,
                             const QString& python,
                             const QJsonObject& observer,
                             QJsonObject& outSource)
{
    constexpr int32 COORDINATE_DECIMALS = 6;
    constexpr int32 MAX_LATITUDE_DEGREES = 85;
    constexpr int32 MAX_LONGITUDE_DEGREES = 180;
    constexpr int32 TIMEOUT_MILLISECONDS = 45000;
    constexpr int32 DIALOG_WIDTH = 480;
    QDialog dialog(&inoutParent);
    dialog.setWindowTitle(QStringLiteral("Import Earth terrain"));
    QFormLayout layout(&dialog);
    QLabel description(QStringLiteral(
        "Copernicus GLO-30 · 1,024 m square · 32 m grid. Surface elevations can include trees and buildings. "
        "The centre becomes Y = 0. This adds a terrain at scale 8.\n\n"
        "Download requests the containing one-degree tile and nearby blocks from Amazon S3 over HTTPS "
        "(up to 21 MiB). The service can infer the approximate area and receives your IP address. "
        "No account is needed. The World saves the heights and source credit for offline use."));
    description.setWordWrap(true);
    layout.addRow(&description);
    QDoubleSpinBox latitude;
    QDoubleSpinBox longitude;
    latitude.setObjectName(QStringLiteral("terrainLatitude"));
    longitude.setObjectName(QStringLiteral("terrainLongitude"));
    latitude.setDecimals(COORDINATE_DECIMALS);
    longitude.setDecimals(COORDINATE_DECIMALS);
    latitude.setRange(-MAX_LATITUDE_DEGREES, MAX_LATITUDE_DEGREES);
    longitude.setRange(-MAX_LONGITUDE_DEGREES, MAX_LONGITUDE_DEGREES);
    latitude.setValue(observer.value(WORLD_CELESTIAL_LATITUDE).toDouble());
    longitude.setValue(observer.value(WORLD_CELESTIAL_LONGITUDE).toDouble());
    layout.addRow(QStringLiteral("Latitude (° north)"), &latitude);
    layout.addRow(QStringLiteral("Longitude (° east)"), &longitude);
    QLabel status;
    status.setTextFormat(Qt::PlainText);
    status.setWordWrap(true);
    layout.addRow(&status);
    QDialogButtonBox buttons(QDialogButtonBox::Cancel);
    QPushButton* download = buttons.addButton(QStringLiteral("Download and preview"), QDialogButtonBox::ActionRole);
    download->setObjectName(QStringLiteral("terrainGeographicDownload"));
    download->setAutoDefault(false);
    buttons.button(QDialogButtonBox::Cancel)->setDefault(true);
    layout.addRow(&buttons);
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QFile script(QStringLiteral(":/terrain/copernicus.py"));
    if (QFileInfo(python).isAbsolute() == false || QFileInfo(python).isExecutable() == false ||
        script.open(QIODevice::ReadOnly) == false)
    {
        download->setEnabled(false);
        status.setText(QStringLiteral(
            "Restore the Editor tooling and managed Python, or cancel and choose a local height source."));
    }
    const QString program = script.isOpen() == true ? QString::fromUtf8(script.readAll()) : QString{};
    QProcess worker;
    QTimer timer;
    timer.setSingleShot(true);
    QJsonObject candidate;
    const auto setBusy = [&](bool isBusy) {
        download->setEnabled(isBusy == false);
        latitude.setEnabled(isBusy == false);
        longitude.setEnabled(isBusy == false);
    };
    QObject::connect(download, &QPushButton::clicked, &dialog, [&]() {
        setBusy(true);
        status.setText(QStringLiteral("Reading public elevation blocks… Cancel keeps your current draft."));
        timer.start(TIMEOUT_MILLISECONDS);
        worker.start(python,
                     {QStringLiteral("-I"),
                      QStringLiteral("-S"),
                      QStringLiteral("-c"),
                      program,
                      QString::number(latitude.value(), 'f', COORDINATE_DECIMALS),
                      QString::number(longitude.value(), 'f', COORDINATE_DECIMALS)});
    });
    QObject::connect(&timer, &QTimer::timeout, &dialog, [&]() { worker.kill(); });
    QObject::connect(&worker, &QProcess::errorOccurred, &dialog, [&](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
        {
            timer.stop();
            setBusy(false);
            status.setText(
                QStringLiteral("Could not start Python. Repair the Editor tooling or choose a local height source."));
        }
    });
    QObject::connect(&worker, &QProcess::finished, &dialog, [&](int32 code, QProcess::ExitStatus result) {
        timer.stop();
        setBusy(false);
        const QByteArray output = worker.readAllStandardOutput();
        const QString diagnostic = QString::fromUtf8(worker.readAllStandardError()).trimmed();
        const QJsonObject source = QJsonDocument::fromJson(output).object();
        QString error;
        SampledTerrainHeights samples;
        if (result != QProcess::NormalExit || code != 0 || source.contains(QStringLiteral("copernicus")) == false ||
            ReadSampledTerrainHeights(source, samples, error) == false)
        {
            status.setText(
                QStringLiteral("Could not load this area. %1 Try another location or choose a local height source.")
                    .arg(diagnostic.isEmpty() == true ? error : diagnostic));
            return;
        }
        candidate = source;
        dialog.accept();
    });
    dialog.resize(DIALOG_WIDTH, dialog.sizeHint().height());
    const bool isAccepted = dialog.exec() == QDialog::Accepted;
    if (worker.state() != QProcess::NotRunning)
    {
        worker.kill();
        worker.waitForFinished();
    }
    if (isAccepted == false || candidate.isEmpty() == true)
    {
        return false;
    }
    outSource = candidate;
    return true;
}
} // namespace ludus::editor
#endif
