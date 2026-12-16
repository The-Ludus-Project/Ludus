#pragma once

// Statistics over the viewport drawn as a two-column grid: each "label: value" line of the overlay text
// (VIEWPORT_STATISTICS_VALUE_SEPARATOR) becomes a quiet label and a right-aligned value in body type with
// tabular figures, so numbers line up without a monospace font. A line without the separator spans both
// columns. Every row is GetViewportHudLineHeight tall, so pass bars can be drawn between rows by index. GUI or
// scene-graph render thread; nothing here allocates per frame beyond the text it lays out.

#include "design_tokens.h"
#include "internal/viewport_overlay_layout.h"

#include <QFont>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QRectF>
#include <QRgb>
#include <QSizeF>
#include <QString>

namespace ludus::editor
{
/// Body type with tabular figures, the font of the viewport's statistics and messages.
[[nodiscard]] QFont GetViewportHudFont();

/// Caption-scaled HUD font used by the statistics overlay so the panel stays compact.
[[nodiscard]] QFont GetViewportStatisticsFont();

/// Opacity, of 255, of the statistics overlay panel: the same dense panel as every other viewport overlay, so the
/// light text keeps its contrast over a bright sky (see VIEWPORT_OVERLAY_BACKGROUND_OPACITY).
inline constexpr int VIEWPORT_STATISTICS_BACKGROUND_OPACITY = VIEWPORT_OVERLAY_BACKGROUND_OPACITY;

/// Padding between the statistics panel edge and its text, in logical pixels.
inline constexpr int VIEWPORT_STATISTICS_PADDING = design::SPACING_EXTRA_SMALL;

/// Prefix compactText with a disclosure mark, or replace it with the collapsed one-line chip.
[[nodiscard]] QString MakeStatisticsOverlayText(const QString& compactText, const QString& summary);

/// The one-line chip: a closed disclosure mark and summary. Empty while there is nothing to show. This is also the
/// form the overlay condenses to when the viewport has no room for the grid.
[[nodiscard]] QString MakeCollapsedStatisticsOverlayText(const QString& compactText, const QString& summary);

/// The overlay's whole tooltip: what a click does now. Short on purpose, so hovering never covers the frame.
[[nodiscard]] QString GetStatisticsOverlayHint();

/// Space between the label and value columns, in logical pixels.
[[nodiscard]] qreal GetViewportHudColumnGap();

/// The part of area that bars behind rows may fill: the label side of the grid, ending one column gap before the
/// widest value of the lineCount lines from firstLine, so no bar runs under a value and every value keeps the plain
/// panel behind it. Lines without a label are ignored; the result is as tall as area and at most as wide.
[[nodiscard]] QRectF GetViewportHudBarArea(const QRectF& area,
                                           const QString& text,
                                           const QFont& font,
                                           qsizetype firstLine,
                                           qsizetype lineCount);

/// Height of one grid row in font, in logical pixels: the font's line spacing, or more when its leading leaves too
/// little room for a pass bar between two rows (see PaintViewportPassBars). Text is centred in its row, so the room
/// beyond the text box is split evenly above and below it.
[[nodiscard]] qreal GetViewportHudLineHeight(const QFont& font);

/// Size of text laid out as the grid in font, without padding; empty text is empty.
[[nodiscard]] QSizeF MeasureViewportHudGrid(const QString& text, const QFont& font);

/// Draw text as the grid at the top-left of area: labels in labelColour, values and spanning lines in valueColour.
void PaintViewportHudGrid(QPainter& inoutPainter,
                          const QRectF& area,
                          const QString& text,
                          const QFont& font,
                          QRgb labelColour,
                          QRgb valueColour);

/// A HUD label (see HudLabel in overlay_widgets.h) whose plain text is drawn as the grid. GUI thread only.
class HudGridLabel final : public QLabel
{
public:
    explicit HudGridLabel(QWidget* parent);

    /// compactText is the mean-times grid and summary is the collapsed chip. The label paints the grid or the
    /// chip, and a click toggles that state. The tooltip is only the click hint: the grid already is the
    /// detail, so a second copy of it would cover the picture.
    void SetStatisticsText(const QString& compactText, const QString& summary);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    void applyStatisticsDisplay();
    QString mCompactText;
    QString mSummary;
};
} // namespace ludus::editor
