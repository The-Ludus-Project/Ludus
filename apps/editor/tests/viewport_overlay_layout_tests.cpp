// Viewport overlay layout: where the statistics, orientation widget, message and legend sit, how they give way to one
// another in small viewports, and that their panel stays legible over a bright scene.

#include "internal/orientation_widget.h"
#include "internal/theme_colour.h"
#include "internal/viewport_hud_text.h"
#include "internal/viewport_overlay_layout.h"
#include "internal/viewport_statistics.h"

#include <catch2/catch_test_macros.hpp>

#include <QColor>
#include <QList>
#include <QRectF>
#include <QSizeF>
#include <QString>
#include <QtGlobal>

#include <cmath>

using namespace ludus::editor;

namespace
{
/// Viewport sizes the round's screenshots use, in logical pixels.
constexpr qreal ROOMY_WIDTH = 1280;
constexpr qreal ROOMY_HEIGHT = 720;
constexpr qreal ORIENTATION_SIDE = 88;
/// A measured expanded statistics grid, the one-line chip, a legend, and a one-line message.
constexpr QSizeF EXPANDED_STATISTICS{300, 190};
constexpr QSizeF CHIP_STATISTICS{210, 24};
constexpr QSizeF LEGEND{260, 60};
constexpr QSizeF MESSAGE{420, 28};
/// WCAG 2.2 minimum contrast for body text, and for large or secondary text.
constexpr double MINIMUM_TEXT_CONTRAST = 4.5;
constexpr double MINIMUM_SECONDARY_CONTRAST = 3.0;
constexpr double CONTRAST_FLARE = 0.05;
constexpr double CHANNEL_MAXIMUM = 255.0;
constexpr double LINEAR_THRESHOLD = 0.04045;
constexpr double LINEAR_DIVISOR = 12.92;
constexpr double GAMMA_OFFSET = 0.055;
constexpr double GAMMA_SCALE = 1.055;
constexpr double GAMMA_EXPONENT = 2.4;
constexpr double LUMINANCE_RED = 0.2126;
constexpr double LUMINANCE_GREEN = 0.7152;
constexpr double LUMINANCE_BLUE = 0.0722;

ViewportOverlayInputs MakeInputs(QSizeF viewport)
{
    ViewportOverlayInputs inputs;
    inputs.ViewportSize = viewport;
    inputs.StatisticsSize = EXPANDED_STATISTICS;
    inputs.StatisticsChipSize = CHIP_STATISTICS;
    inputs.OrientationSize = QSizeF(ORIENTATION_SIDE, ORIENTATION_SIDE);
    return inputs;
}

QList<QRectF> GetDrawnRectangles(const ViewportOverlayLayout& layout)
{
    QList<QRectF> rectangles;
    for (const QRectF& rectangle : {layout.Orientation, layout.Message, layout.Legend})
    {
        if (rectangle.isEmpty() == false)
        {
            rectangles.append(rectangle);
        }
    }
    if (layout.StatisticsForm != ViewportStatisticsForm::Hidden)
    {
        rectangles.append(layout.Statistics);
    }
    return rectangles;
}

/// Whether no two drawn overlays touch and all lie inside the viewport with their margin.
bool IsLayoutClean(const ViewportOverlayLayout& layout, QSizeF viewport)
{
    const QList<QRectF> rectangles = GetDrawnRectangles(layout);
    const QRectF inside(
        QPointF(VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP, VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP),
        viewport - QSizeF(2 * (VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP),
                          2 * (VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP)));
    for (qsizetype first = 0; first < rectangles.size(); ++first)
    {
        // The message is centred and may be wider than a very narrow viewport; it is clamped, never moved off it.
        if (inside.contains(rectangles[first]) == false && rectangles[first] != layout.Message)
        {
            return false;
        }
        for (qsizetype second = first + 1; second < rectangles.size(); ++second)
        {
            if (rectangles[first].intersects(rectangles[second]) == true)
            {
                return false;
            }
        }
    }
    return true;
}

double Linearize(int channel)
{
    const double value = static_cast<double>(channel) / CHANNEL_MAXIMUM;
    return value <= LINEAR_THRESHOLD ? value / LINEAR_DIVISOR
                                     : std::pow((value + GAMMA_OFFSET) / GAMMA_SCALE, GAMMA_EXPONENT);
}

double RelativeLuminance(QRgb colour)
{
    return LUMINANCE_RED * Linearize(qRed(colour)) + LUMINANCE_GREEN * Linearize(qGreen(colour)) +
           LUMINANCE_BLUE * Linearize(qBlue(colour));
}

double GetContrastRatio(QRgb first, QRgb second)
{
    const double lighter = std::max(RelativeLuminance(first), RelativeLuminance(second));
    const double darker = std::min(RelativeLuminance(first), RelativeLuminance(second));
    return (lighter + CONTRAST_FLARE) / (darker + CONTRAST_FLARE);
}

/// source composited over backdrop at alpha, of 255.
QRgb Composite(QRgb source, QRgb backdrop, int alpha)
{
    const auto blend = [alpha](int top, int bottom) {
        return (top * alpha + bottom * (static_cast<int>(CHANNEL_MAXIMUM) - alpha)) / static_cast<int>(CHANNEL_MAXIMUM);
    };
    return qRgb(blend(qRed(source), qRed(backdrop)),
                blend(qGreen(source), qGreen(backdrop)),
                blend(qBlue(source), qBlue(backdrop)));
}
} // namespace

TEST_CASE("Overlays share one margin from every edge of a roomy viewport", "[editor][viewport][overlay-layout]")
{
    ViewportOverlayInputs inputs = MakeInputs(QSizeF(ROOMY_WIDTH, ROOMY_HEIGHT));
    inputs.LegendSize = LEGEND;
    inputs.MessageSize = MESSAGE;
    const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
    CHECK(layout.StatisticsForm == ViewportStatisticsForm::AsChosen);
    CHECK(layout.Statistics.topLeft() == QPointF(VIEWPORT_OVERLAY_MARGIN, VIEWPORT_OVERLAY_MARGIN));
    CHECK(layout.IsOrientationShown == true);
    CHECK(layout.Orientation.top() == VIEWPORT_OVERLAY_MARGIN);
    CHECK(ROOMY_WIDTH - layout.Orientation.right() == VIEWPORT_OVERLAY_MARGIN);
    CHECK(layout.Legend.left() == VIEWPORT_OVERLAY_MARGIN);
    CHECK(ROOMY_HEIGHT - layout.Legend.bottom() == VIEWPORT_OVERLAY_MARGIN);
    CHECK(layout.Message.isEmpty() == false);
    CHECK(layout.Message.bottom() <= layout.Legend.top() - VIEWPORT_OVERLAY_MARGIN + 1);
    CHECK(IsLayoutClean(layout, inputs.ViewportSize) == true);
}

TEST_CASE("Overlay tokens keep the panel dense and the spacing on the design scale",
          "[editor][viewport][overlay-layout]")
{
    CHECK(VIEWPORT_OVERLAY_MARGIN == design::SPACING_SMALL);
    CHECK(VIEWPORT_OVERLAY_GAP == design::SPACING_EXTRA_SMALL);
    CHECK(ORIENTATION_WIDGET_MARGIN_PIXEL == VIEWPORT_OVERLAY_MARGIN);
    CHECK(VIEWPORT_STATISTICS_BACKGROUND_OPACITY == VIEWPORT_OVERLAY_BACKGROUND_OPACITY);
}

TEST_CASE("The statistics condense to their chip, then hide, rather than cover another overlay",
          "[editor][viewport][overlay-layout]")
{
    // Wide enough for the chip and the orientation widget side by side, too narrow for the expanded grid.
    ViewportOverlayInputs inputs = MakeInputs(
        QSizeF(CHIP_STATISTICS.width() + ORIENTATION_SIDE + 3 * VIEWPORT_OVERLAY_MARGIN + VIEWPORT_OVERLAY_GAP,
               ROOMY_HEIGHT));
    inputs.StatisticsSize = QSizeF(CHIP_STATISTICS.width() + 60, EXPANDED_STATISTICS.height());
    ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
    CHECK(layout.IsOrientationShown == true);
    CHECK(layout.StatisticsForm == ViewportStatisticsForm::Chip);
    CHECK(layout.Statistics.size() == CHIP_STATISTICS);
    CHECK(IsLayoutClean(layout, inputs.ViewportSize) == true);

    inputs.ViewportSize.setWidth(CHIP_STATISTICS.width() + 2 * VIEWPORT_OVERLAY_MARGIN);
    layout = ComputeViewportOverlayLayout(inputs);
    // The orientation widget outranks the statistics, so the statistics are what give way when both cannot fit.
    CHECK(layout.StatisticsForm != ViewportStatisticsForm::AsChosen);
    CHECK(IsLayoutClean(layout, inputs.ViewportSize) == true);
}

TEST_CASE("A message keeps its place and pushes the orientation widget and statistics aside",
          "[editor][viewport][overlay-layout]")
{
    // A short, narrow strip: the centred message reaches the widget at the top right.
    ViewportOverlayInputs inputs =
        MakeInputs(QSizeF(MESSAGE.width() + 100, ORIENTATION_SIDE + 2 * VIEWPORT_OVERLAY_MARGIN));
    inputs.MessageSize = MESSAGE;
    const ViewportOverlayLayout withMessage = ComputeViewportOverlayLayout(inputs);
    inputs.MessageSize = QSizeF();
    const ViewportOverlayLayout withoutMessage = ComputeViewportOverlayLayout(inputs);
    CHECK(withoutMessage.IsOrientationShown == true);
    CHECK(withMessage.Message.isEmpty() == false);
    CHECK(withMessage.IsOrientationShown == false);
    CHECK(withMessage.Message.center().x() == inputs.ViewportSize.width() / 2);
    CHECK(IsLayoutClean(withMessage, inputs.ViewportSize) == true);
}

TEST_CASE("The legend yields to a message that would touch it", "[editor][viewport][overlay-layout]")
{
    // Narrow enough that the centred message spans the legend's columns, short enough that they meet.
    ViewportOverlayInputs inputs = MakeInputs(QSizeF(MESSAGE.width() + 2 * VIEWPORT_OVERLAY_MARGIN,
                                                     MESSAGE.height() + LEGEND.height() + VIEWPORT_OVERLAY_MARGIN));
    inputs.StatisticsSize = QSizeF();
    inputs.StatisticsChipSize = QSizeF();
    inputs.OrientationSize = QSizeF();
    inputs.LegendSize = LEGEND;
    inputs.MessageSize = MESSAGE;
    const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
    CHECK(layout.Message.isEmpty() == false);
    CHECK(layout.Legend.isEmpty() == true);
    CHECK(layout.StatisticsForm == ViewportStatisticsForm::Hidden);
}

TEST_CASE("No overlay pair touches at the screenshot sizes or in small windows", "[editor][viewport][overlay-layout]")
{
    const QList<QSizeF> viewports = {QSizeF(1280, 720),
                                     QSizeF(1440, 900),
                                     QSizeF(1920, 1080),
                                     QSizeF(2560, 1440),
                                     QSizeF(640, 360),
                                     QSizeF(420, 300),
                                     QSizeF(320, 240),
                                     QSizeF(500, 410),
                                     QSizeF(260, 600),
                                     QSizeF(900, 140)};
    for (const QSizeF& viewport : viewports)
    {
        for (const bool hasMessage : {false, true})
        {
            for (const bool hasLegend : {false, true})
            {
                ViewportOverlayInputs inputs = MakeInputs(viewport);
                inputs.MessageSize = hasMessage == true ? MESSAGE : QSizeF();
                inputs.LegendSize = hasLegend == true ? LEGEND : QSizeF();
                const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(inputs);
                INFO(viewport.width() << "x" << viewport.height() << " message " << hasMessage << " legend "
                                      << hasLegend);
                CHECK(IsLayoutClean(layout, viewport) == true);
            }
        }
    }
}

TEST_CASE("Without a frame size overlays keep what was asked for", "[editor][viewport][overlay-layout]")
{
    const ViewportOverlayLayout layout = ComputeViewportOverlayLayout(MakeInputs(QSizeF()));
    CHECK(layout.IsOrientationShown == true);
    CHECK(layout.StatisticsForm == ViewportStatisticsForm::AsChosen);
    ViewportOverlayInputs absent;
    CHECK(ComputeViewportOverlayLayout(absent).StatisticsForm == ViewportStatisticsForm::Hidden);
}

TEST_CASE("Overlay text stays legible over a bright scene", "[editor][viewport][overlay-layout][contrast]")
{
    constexpr QRgb WHITE_SKY = qRgb(255, 255, 255);
    constexpr QRgb BRIGHT_SKY = qRgb(210, 225, 245);
    const QRgb panel = GetViewportArgb(design::ThemeColour::SurfaceViewport);
    for (const QRgb sky : {WHITE_SKY, BRIGHT_SKY})
    {
        const QRgb behindText = Composite(panel, sky, VIEWPORT_OVERLAY_BACKGROUND_OPACITY);
        CHECK(GetContrastRatio(GetViewportArgb(design::ThemeColour::TextHud), behindText) >= MINIMUM_TEXT_CONTRAST);
        CHECK(GetContrastRatio(GetViewportArgb(design::ThemeColour::TextHudQuiet), behindText) >=
              MINIMUM_SECONDARY_CONTRAST);
    }
}

TEST_CASE("The collapsed statistics chip names the GPU and CPU frame time", "[editor][viewport][overlay-layout]")
{
    ViewportStatistics statistics;
    statistics.CpuMilliseconds.Add(13.98);
    statistics.GpuState = ViewportGpuTimeState::Waiting;
    CHECK(FormatViewportStatisticsSummary(statistics) == QStringLiteral("CPU 13.98 ms"));
    statistics.GpuState = ViewportGpuTimeState::Available;
    statistics.GpuMilliseconds.Add(94.4);
    CHECK(FormatViewportStatisticsSummary(statistics) == QStringLiteral("GPU 94.40 ms · CPU 13.98 ms"));
    statistics.GpuState = ViewportGpuTimeState::Unavailable;
    CHECK(FormatViewportStatisticsSummary(statistics) == QStringLiteral("CPU 13.98 ms"));
    CHECK(MakeCollapsedStatisticsOverlayText(QString(), QStringLiteral("CPU 1 ms")).isEmpty() == true);
    CHECK(MakeCollapsedStatisticsOverlayText(QStringLiteral("detail"), QStringLiteral("CPU 1 ms")) ==
          QStringLiteral("▸ CPU 1 ms"));
}

TEST_CASE("The graph statistics chip pairs the frame time with the update rate", "[editor][viewport][overlay-layout]")
{
    ViewportStatistics device;
    device.GpuState = ViewportGpuTimeState::Available;
    device.GpuMilliseconds.Add(94.4);
    const GraphViewportStatistics graph;
    const QString idle = FormatGraphViewportStatisticsSummary(graph, device, 0);
    CHECK(idle == QStringLiteral("GPU 94.40 ms · idle"));
    CHECK(idle.contains(QLatin1Char('\n')) == false);
    device.GpuState = ViewportGpuTimeState::Unavailable;
    CHECK(FormatGraphViewportStatisticsSummary(graph, device, 0).startsWith(QStringLiteral("CPU ")) == true);
}
