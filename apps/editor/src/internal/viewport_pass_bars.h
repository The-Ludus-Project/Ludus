#pragma once

#include "internal/viewport_statistics.h"

#include <QPainter>
#include <QRectF>

namespace ludus::editor
{
/// Paint the bars of the pass rows of the statistics overlay, before its text. textArea is the
/// label area (see GetViewportHudBarArea: it ends before the value column, so no bar runs under a
/// timing), lineHeight the font's line spacing and firstLine the text line of the first barred row. Each bar is a
/// thin strip that starts just below the bottom edge of its row, under the pass name and its descenders, so the name
/// stays on the plain panel. A bar is as wide as textArea in proportion to its pass's share of the slowest pass; bars
/// use the accent token, and the slowest uses the warning token when bars.IsSlowestWarning says it dominates.
void PaintViewportPassBars(QPainter& inoutPainter,
                           const QRectF& textArea,
                           qreal lineHeight,
                           qsizetype firstLine,
                           const ViewportPassBars& bars);
} // namespace ludus::editor
