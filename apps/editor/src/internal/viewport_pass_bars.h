#pragma once

#include "design_tokens.h"
#include "internal/viewport_statistics.h"

#include <QPainter>
#include <QRectF>

namespace ludus::editor
{
/// Thickness of a pass bar's strip, in logical pixels: half the smallest spacing token.
inline constexpr qreal VIEWPORT_PASS_BAR_THICKNESS = design::SPACING_EXTRA_SMALL / 2.0;
/// Least room between a pass bar's strip and the text box of the rows on either side, in logical pixels, so not even
/// the antialiased fringe of a descender or an ascender reaches the strip: half the smallest spacing token.
inline constexpr qreal VIEWPORT_PASS_BAR_CLEARANCE = design::SPACING_EXTRA_SMALL / 2.0;

/// Paint the bars of the pass rows of the statistics overlay, before its text. textArea is the
/// label area (see GetViewportHudBarArea: it ends before the value column, so no bar runs under a
/// timing), lineHeight the grid's row height (GetViewportHudLineHeight) and firstLine the text line of the first
/// barred row. Each bar is a thin strip centred on the bottom edge of its row, between the row's descenders and the
/// next row's ascenders, which that row height keeps apart, so the name stays on the plain panel. A bar is as wide as
/// textArea in proportion to its pass's share of the slowest pass; bars use the accent token, and the slowest uses the
/// warning token when bars.IsSlowestWarning says it dominates.
void PaintViewportPassBars(QPainter& inoutPainter,
                           const QRectF& textArea,
                           qreal lineHeight,
                           qsizetype firstLine,
                           const ViewportPassBars& bars);
} // namespace ludus::editor
