#pragma once

// Where the viewport's own overlays sit and which of them yield when the viewport is too small for all of them.
// Overlays are editor chrome painted over the rendered image; nothing here changes what the renderer draws.
// Pure geometry, so the native Qt Quick items, the readback canvas and their hit tests share one answer.

#include "design_tokens.h"

#include <ludus/foundation/base/types.h>

#include <QRectF>
#include <QSizeF>

namespace ludus::editor
{
/// Inset of every viewport overlay from the viewport's edges, in logical pixels.
inline constexpr qreal VIEWPORT_OVERLAY_MARGIN = design::SPACING_SMALL;

/// Smallest clear space kept between two overlays, in logical pixels. Overlays that would come closer than this give
/// way to the more important one instead of touching it.
inline constexpr qreal VIEWPORT_OVERLAY_GAP = design::SPACING_EXTRA_SMALL;

/// Opacity, of 255, of the panel behind every viewport overlay (statistics, messages and the debug legend). Dense
/// enough that light text stays legible over a bright sky, while the picture behind stays visible.
inline constexpr int VIEWPORT_OVERLAY_BACKGROUND_OPACITY = 208;

/// The form the statistics overlay takes after the viewport's size is taken into account.
enum class ViewportStatisticsForm : foundation::uint8
{
    /// The form the person chose: the grid they opened, or the one-line chip they left it collapsed to.
    AsChosen,
    /// Condensed to the one-line chip because the chosen form would cover another overlay or leave the viewport.
    Chip,
    /// Not drawn: not even the chip fits beside the other overlays.
    Hidden,
};

/// What the overlays measure and whether they are present. An empty size means the overlay is absent.
struct ViewportOverlayInputs final
{
    /// Size of the viewport's frame in logical pixels.
    QSizeF ViewportSize;
    /// Size of the statistics panel in the form the person chose.
    QSizeF StatisticsSize;
    /// Size of the statistics panel as the one-line chip; the form it condenses to.
    QSizeF StatisticsChipSize;
    /// Side of the square orientation widget.
    QSizeF OrientationSize;
    /// Size of the message panel (live shader status, a graph problem, the fly speed).
    QSizeF MessageSize;
    /// Size of the debug view's legend panel.
    QSizeF LegendSize;
    /// Independent watch group and its fallback chip.
    QSizeF ProjectSize{};
    QSizeF ProjectChipSize{};
};

/// Rectangles of the overlays in the viewport's logical pixels. A rectangle is empty when its overlay is absent or
/// yielded.
struct ViewportOverlayLayout final
{
    /// Where the statistics panel is drawn, at the size of StatisticsForm.
    QRectF Statistics;
    ViewportStatisticsForm StatisticsForm = ViewportStatisticsForm::AsChosen;
    QRectF Project;
    ViewportStatisticsForm ProjectForm = ViewportStatisticsForm::Hidden;
    QRectF Orientation;
    QRectF Message;
    QRectF Legend;
    /// Whether the orientation widget is drawn and answers clicks.
    bool IsOrientationShown = false;
};

/// Place the overlays: statistics at the top left, the orientation widget at the top right, the legend at the bottom
/// left and the message centred above the legend. When they cannot all be shown without touching, the more important
/// one stays and the other yields, in this order: message, legend, orientation widget, statistics. Statistics condense
/// to their chip first and disappear only when the chip does not fit either. Nothing here moves a message or the
/// legend; they keep their usual place whenever they fit the viewport.
[[nodiscard]] ViewportOverlayLayout ComputeViewportOverlayLayout(const ViewportOverlayInputs& inputs);
} // namespace ludus::editor
