#pragma once

#include <ludus/foundation/base/types.h>
#include <ludus/gameplay/ambience/ambience_route.h>

#include <QWidget>

namespace ludus::editor
{
/// Gain of every cue along a route, with the listener. Each curve has its own dash pattern and its name at its peak, so
/// the plot does not depend on color.
class WorldAmbienceRoutePlot final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldAmbienceRoutePlot(QWidget* parentOrNull = nullptr);

    /// Show one direction of a walk. The plot borrows both until the next call.
    void SetLeg(const gameplay::ambience::AmbienceRouteTrace* traceOrNull,
                const gameplay::ambience::AmbienceRouteLeg* legOrNull);
    /// Move the listener line to a distance along the route.
    void SetListenerMetres(foundation::float64 metres);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

Q_SIGNALS:
    /// The author clicked or dragged at a distance along the route.
    void ListenerRequested(ludus::foundation::float64 metres);

private:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void requestListener(foundation::float64 x);
    [[nodiscard]] QRectF getPlotRectangle() const;

    const gameplay::ambience::AmbienceRouteTrace* mTraceOrNull = nullptr;
    const gameplay::ambience::AmbienceRouteLeg* mLegOrNull = nullptr;
    foundation::float64 mListenerMetres = 0;
};
} // namespace ludus::editor
