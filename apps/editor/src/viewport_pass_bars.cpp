#include "internal/viewport_pass_bars.h"
#include "design_tokens.h"
#include "internal/theme_colour.h"

#include <algorithm>

namespace ludus::editor
{
namespace
{
/// Corner radius of a pass bar, in logical pixels.
constexpr qreal BAR_RADIUS = 2;
/// Opacity, of 255, of a pass bar. The bar is a strip under its row text, so it can be stronger than a fill behind
/// the text and still leave every pass name on the plain panel.
constexpr int BAR_OPACITY = 200;
/// Pass bar of every scope but the slowest.
constexpr QRgb BAR_COLOUR = WithAlpha(GetViewportArgb(design::ThemeColour::AccentPrimary), BAR_OPACITY);
/// Pass bar of the slowest scope when it dominates the others, so the frame's bottleneck stands out at a glance.
constexpr QRgb SLOWEST_BAR_COLOUR = WithAlpha(GetViewportArgb(design::ThemeColour::StatusWarning), BAR_OPACITY);
} // namespace
void PaintViewportPassBars(QPainter& inoutPainter,
                           const QRectF& textArea,
                           qreal lineHeight,
                           qsizetype firstLine,
                           const ViewportPassBars& bars)
{
    if (firstLine < 0)
    {
        return;
    }
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    inoutPainter.setPen(Qt::NoPen);
    for (foundation::usize row = 0; row < bars.RowCount; ++row)
    {
        const qreal rowTop = textArea.top() + static_cast<qreal>(firstLine + static_cast<qsizetype>(row)) * lineHeight;
        const qreal thickness = std::min(VIEWPORT_PASS_BAR_THICKNESS, lineHeight);
        // A thin strip on the row's bottom edge, between its descenders and the next row's ascenders, never a fill
        // behind the text.
        const QRectF bar(textArea.left(),
                         rowTop + lineHeight - thickness / 2,
                         textArea.width() * static_cast<qreal>(bars.Fractions[row]),
                         thickness);
        const qreal radius = std::min(BAR_RADIUS, thickness / 2);
        inoutPainter.setBrush(QColor::fromRgba(
            bars.IsSlowestWarning == true && row == bars.SlowestRow ? SLOWEST_BAR_COLOUR : BAR_COLOUR));
        inoutPainter.drawRoundedRect(bar, radius, radius);
    }
    inoutPainter.restore();
}
} // namespace ludus::editor
