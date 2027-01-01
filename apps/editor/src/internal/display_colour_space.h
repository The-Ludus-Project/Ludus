#pragma once

#include <QtGlobal>
#if defined(Q_OS_MACOS)
#    include <QColorSpace>
#    include <QSurfaceFormat>
#endif

namespace ludus::editor
{
/// Declare that windows created from now on hold sRGB colours, so macOS converts them for the display. Call once before
/// the first window. Other systems keep Qt's default: there the request would only ask OpenGL for an sRGB framebuffer.
///
/// Qt leaves a macOS window in the display's own colour space. On a wide-gamut display that shows sRGB values too
/// saturated, unlike the same values in a game, whose Metal layer is sRGB. Thanks to Rune Madsen, "Color models and
/// color spaces", Programming Design Systems, for the reminder that an RGB value names a colour only within a colour
/// space: https://programmingdesignsystems.com/color/color-models-and-color-spaces/index.html
/// The mechanism is The Qt Company, "QSurfaceFormat Class", setColorSpace and setDefaultFormat:
/// https://doc.qt.io/qt-6/qsurfaceformat.html
inline void DeclareWindowColourSpace()
{
#if defined(Q_OS_MACOS)
    QSurfaceFormat format = QSurfaceFormat::defaultFormat();
    format.setColorSpace(QColorSpace(QColorSpace::SRgb));
    QSurfaceFormat::setDefaultFormat(format);
#endif
}
} // namespace ludus::editor
