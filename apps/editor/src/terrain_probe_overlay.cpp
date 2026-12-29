#include "internal/terrain_probe_overlay.h"

namespace ludus::editor
{
ProbeMarker MakeProbeMarker(QPointF anchorPixel, QPointF normalTipPixel)
{
    constexpr foundation::float64 HALF_CROSS_PIXELS = 4;
    constexpr foundation::float64 ARROW_PIXELS = 24;
    constexpr foundation::float64 HEAD_LENGTH_PIXELS = 6;
    constexpr foundation::float64 MIN_DIRECTION_PIXELS = 0.01;
    const QPointF horizontal(HALF_CROSS_PIXELS, 0);
    const QPointF vertical(0, HALF_CROSS_PIXELS);
    ProbeMarker lines;
    static_cast<void>(lines.TryAdd(QLineF(anchorPixel - horizontal, anchorPixel + horizontal)));
    static_cast<void>(lines.TryAdd(QLineF(anchorPixel - vertical, anchorPixel + vertical)));
    const foundation::float64 length = QLineF(anchorPixel, normalTipPixel).length();
    if (length >= MIN_DIRECTION_PIXELS)
    {
        const QPointF direction = (normalTipPixel - anchorPixel) / length;
        const QPointF tip = anchorPixel + direction * ARROW_PIXELS;
        const QPointF base = tip - direction * HEAD_LENGTH_PIXELS;
        const QPointF wing = QPointF(-direction.y(), direction.x()) * HALF_CROSS_PIXELS;
        static_cast<void>(lines.TryAdd(QLineF(anchorPixel, tip)));
        static_cast<void>(lines.TryAdd(QLineF(tip, base + wing)));
        static_cast<void>(lines.TryAdd(QLineF(tip, base - wing)));
    }
    return lines;
}
} // namespace ludus::editor
