#include "internal/world_ambience_route_plot.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/containers/borrowed_view.hpp>
#include <ludus/foundation/math/scalar.hpp>

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

namespace ludus::editor
{
namespace
{
using namespace foundation;
namespace ambience = gameplay::ambience;

constexpr int32 PLOT_WIDTH = 420;
constexpr int32 PLOT_HEIGHT = 180;
constexpr int32 MINIMUM_PLOT_WIDTH = 240;
constexpr int32 MINIMUM_PLOT_HEIGHT = 120;
constexpr float64 CURVE_WIDTH = 2;
constexpr float64 RIGHT_MARGIN = 12;
/// Share of the plot width that a curve's name may take beside its peak.
constexpr float64 NAME_WIDTH_SHARE = 0.4;
/// Line patterns that tell the curves apart.
constexpr Qt::PenStyle CURVE_STYLES[] = {Qt::SolidLine, Qt::DashLine, Qt::DotLine, Qt::DashDotLine, Qt::DashDotDotLine};
constexpr usize CURVE_STYLE_COUNT = sizeof(CURVE_STYLES) / sizeof(CURVE_STYLES[0]);
/// Rows on which the names of curves with one peak are stacked.
constexpr usize NAME_ROW_COUNT = 3;
} // namespace

WorldAmbienceRoutePlot::WorldAmbienceRoutePlot(QWidget* parentOrNull) : QWidget(parentOrNull)
{
    setObjectName(QStringLiteral("worldAmbienceRoutePlot"));
    setAccessibleName(QStringLiteral("Cue gains along the route"));
    setCursor(Qt::SplitHCursor);
}

void WorldAmbienceRoutePlot::SetLeg(const ambience::AmbienceRouteTrace* traceOrNull,
                                    const ambience::AmbienceRouteLeg* legOrNull)
{
    mTraceOrNull = traceOrNull;
    mLegOrNull = legOrNull;
    update();
}

void WorldAmbienceRoutePlot::SetListenerMetres(float64 metres)
{
    mListenerMetres = metres;
    update();
}

QSize WorldAmbienceRoutePlot::sizeHint() const
{
    return {PLOT_WIDTH, PLOT_HEIGHT};
}

QSize WorldAmbienceRoutePlot::minimumSizeHint() const
{
    return {MINIMUM_PLOT_WIDTH, MINIMUM_PLOT_HEIGHT};
}

QRectF WorldAmbienceRoutePlot::getPlotRectangle() const
{
    const float64 line = fontMetrics().height();
    const float64 left = fontMetrics().horizontalAdvance(QStringLiteral("100% "));
    return {left, line, width() - left - RIGHT_MARGIN, height() - (2 * line)};
}

void WorldAmbienceRoutePlot::requestListener(float64 x)
{
    const QRectF plot = getPlotRectangle();
    if (mTraceOrNull != nullptr && plot.width() > 0)
    {
        Q_EMIT ListenerRequested(math::Clamp((x - plot.left()) / plot.width(), 0.0, 1.0) * mTraceOrNull->LengthMetres);
    }
}

void WorldAmbienceRoutePlot::mousePressEvent(QMouseEvent* event)
{
    requestListener(event->position().x());
}

void WorldAmbienceRoutePlot::mouseMoveEvent(QMouseEvent* event)
{
    requestListener(event->position().x());
}

void WorldAmbienceRoutePlot::paintEvent(QPaintEvent* /*event*/)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF plot = getPlotRectangle();
    if (mTraceOrNull == nullptr || mLegOrNull == nullptr || mTraceOrNull->LengthMetres <= 0 || plot.isEmpty() == true)
    {
        painter.setPen(palette().color(QPalette::PlaceholderText));
        painter.drawText(rect(), Qt::AlignCenter | Qt::TextWordWrap, QStringLiteral("Add zones and a route."));
        return;
    }
    const float64 line = fontMetrics().height();
    const float64 length = mTraceOrNull->LengthMetres;
    const auto toX = [&plot, length](float64 metres) { return plot.left() + (metres / length * plot.width()); };
    painter.setPen(palette().color(QPalette::Mid));
    painter.drawLine(plot.topLeft(), plot.topRight());
    painter.drawLine(plot.bottomLeft(), plot.bottomRight());
    painter.setPen(palette().color(QPalette::WindowText));
    painter.drawText(QRectF(0, plot.top() - (line / 2), plot.left(), line), Qt::AlignLeft, QStringLiteral("100%"));
    painter.drawText(QRectF(0, plot.bottom() - (line / 2), plot.left(), line), Qt::AlignLeft, QStringLiteral("0%"));
    const QRectF axis(plot.left(), plot.bottom(), plot.width(), line);
    painter.drawText(axis, Qt::AlignLeft, QStringLiteral("0 m"));
    painter.drawText(axis, Qt::AlignRight, QStringLiteral("%1 m").arg(length, 0, 'f', 0));

    for (usize cue = 0; cue < mTraceOrNull->Cues.GetSize(); ++cue)
    {
        QPainterPath curve;
        float64 peak = 0;
        float64 peakMetres = 0;
        for (usize i = 0; i < mLegOrNull->Samples.GetSize(); ++i)
        {
            const float64 metres = mLegOrNull->Samples[i].DistanceMetres;
            const float64 gain = ambience::GetAmbienceRouteGains(*mTraceOrNull, *mLegOrNull, i)[cue];
            const QPointF point(toX(metres), plot.bottom() - (gain * plot.height()));
            if (i == 0)
            {
                curve.moveTo(point);
            }
            else
            {
                curve.lineTo(point);
            }
            if (gain > peak)
            {
                peak = gain;
                peakMetres = metres;
            }
        }
        if (peak <= ambience::AMBIENCE_AUDIBLE_GAIN)
        {
            continue;
        }
        painter.setPen(QPen(palette().color(QPalette::Highlight), CURVE_WIDTH, CURVE_STYLES[cue % CURVE_STYLE_COUNT]));
        painter.drawPath(curve);
        const float64 nameWidth = plot.width() * NAME_WIDTH_SHARE;
        const float64 nameLeft = math::Clamp(toX(peakMetres), plot.left(), plot.right() - nameWidth);
        const QString name = fontMetrics().elidedText(QString::fromUtf8(mTraceOrNull->Cues[cue].View()),
                                                      Qt::ElideLeft,
                                                      static_cast<int32>(nameWidth));
        // Names of cues that peak together are stacked.
        const float64 nameTop =
            plot.bottom() - (peak * plot.height()) + (line * static_cast<float64>(cue % NAME_ROW_COUNT));
        const QRectF nameRectangle(nameLeft, nameTop, fontMetrics().horizontalAdvance(name), line);
        painter.fillRect(nameRectangle, palette().color(QPalette::Window));
        painter.setPen(palette().color(QPalette::WindowText));
        painter.drawText(nameRectangle, Qt::AlignLeft | Qt::TextDontClip, name);
    }
    painter.setPen(QPen(palette().color(QPalette::WindowText), 1));
    painter.drawLine(QPointF(toX(mListenerMetres), plot.top()), QPointF(toX(mListenerMetres), plot.bottom()));
}
} // namespace ludus::editor
