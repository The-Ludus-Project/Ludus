#include "../src/internal/mobile_preview.h"

#include <QApplication>
#include <QFile>
#include <QImage>
#include <QTemporaryDir>
#include <QTextStream>

int main(int argc, char** argv)
{
    QApplication application(argc, argv);
    QTemporaryDir directory;
    if (directory.isValid() == false)
    {
        return 1;
    }
    const QString output = directory.filePath(QStringLiteral("route.png"));
    const QStringList arguments{QStringLiteral(LUDUS_ROUTE_DIRECTORY), output};
    using ludus::editor::RunMobilePreview;
    if (RunMobilePreview({directory.path(), output}) == 0 || RunMobilePreview(arguments) != 0 ||
        RunMobilePreview(arguments) == 0)
    {
        return 1;
    }
    const QImage result(output);
    const QString title = result.text(QStringLiteral("Title"));
    const QString digest = result.text(QStringLiteral("Pack SHA256"));
    QTextStream(stdout) << title << QLatin1Char(' ') << digest << QLatin1Char('\n');
    // The route crosses the canvas at 38% height. Its authored RGBA
    // bytes must survive the shader, BGRA readback and PNG round trip.
    if (result.size() != QSize(2420, 1668) || title.contains(QStringLiteral("17 draws")) == false ||
        digest.size() != 64 || result.pixel(1210, 634) != 0xFF526884 || result.pixel(0, 0) == result.pixel(1210, 634))
    {
        return 1;
    }
    const QStringList inputs = application.arguments();
    if (inputs.size() == 2 && QFile::copy(output, inputs.back()) == false)
    {
        QTextStream(stderr) << QStringLiteral("Choose a new, writable capture path.\n");
        return 1;
    }
    return 0;
}
