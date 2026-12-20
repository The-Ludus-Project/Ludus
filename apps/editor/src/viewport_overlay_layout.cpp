#include "internal/viewport_overlay_layout.h"

#include <algorithm>

namespace ludus::editor
{
namespace
{
/// Whether first and second come closer than VIEWPORT_OVERLAY_GAP. An absent overlay never collides.
bool AreOverlaysTooClose(const QRectF& first, const QRectF& second)
{
    return first.isEmpty() == false && second.isEmpty() == false &&
           first.adjusted(-VIEWPORT_OVERLAY_GAP, -VIEWPORT_OVERLAY_GAP, VIEWPORT_OVERLAY_GAP, VIEWPORT_OVERLAY_GAP)
               .intersects(second);
}
/// Whether rectangle lies inside the viewport with its margin to spare.
bool IsInsideViewport(const QRectF& rectangle, const QSizeF& viewportSize)
{
    return rectangle.left() >= VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP &&
           rectangle.top() >= VIEWPORT_OVERLAY_MARGIN - VIEWPORT_OVERLAY_GAP &&
           rectangle.right() <= viewportSize.width() - VIEWPORT_OVERLAY_MARGIN + VIEWPORT_OVERLAY_GAP &&
           rectangle.bottom() <= viewportSize.height() - VIEWPORT_OVERLAY_MARGIN + VIEWPORT_OVERLAY_GAP;
}
} // namespace

ViewportOverlayLayout ComputeViewportOverlayLayout(const ViewportOverlayInputs& inputs)
{
    ViewportOverlayLayout layout;
    const QSizeF& viewport = inputs.ViewportSize;
    if (viewport.isEmpty() == true)
    {
        // No frame has a size yet, so there is nothing for an overlay to collide with: keep what was asked for.
        layout.IsOrientationShown = inputs.OrientationSize.isEmpty() == false;
        layout.StatisticsForm = inputs.StatisticsSize.isEmpty() == false ? ViewportStatisticsForm::AsChosen
                                                                         : ViewportStatisticsForm::Hidden;
        return layout;
    }
    // The legend sits at the bottom left and the message above it, both where they always have.
    qreal reservedHeight = 0;
    if (inputs.LegendSize.isEmpty() == false)
    {
        layout.Legend = QRectF(
            QPointF(VIEWPORT_OVERLAY_MARGIN, viewport.height() - inputs.LegendSize.height() - VIEWPORT_OVERLAY_MARGIN),
            inputs.LegendSize);
        reservedHeight = inputs.LegendSize.height() + VIEWPORT_OVERLAY_MARGIN;
    }
    if (inputs.MessageSize.isEmpty() == false)
    {
        const qreal left = std::max(VIEWPORT_OVERLAY_MARGIN, (viewport.width() - inputs.MessageSize.width()) / 2);
        const qreal top =
            std::max(VIEWPORT_OVERLAY_MARGIN,
                     viewport.height() - reservedHeight - inputs.MessageSize.height() - VIEWPORT_OVERLAY_MARGIN);
        layout.Message = QRectF(QPointF(left, top), inputs.MessageSize);
    }
    // The message outranks the legend, which outranks the orientation widget and the statistics. A legend wider than
    // the viewport has no room at all.
    if (layout.Legend.isEmpty() == false && IsInsideViewport(layout.Legend, viewport) == false)
    {
        layout.Legend = QRectF();
    }
    if (AreOverlaysTooClose(layout.Legend, layout.Message) == true)
    {
        layout.Legend = QRectF();
    }
    if (inputs.OrientationSize.isEmpty() == false)
    {
        const QRectF orientation(QPointF(viewport.width() - inputs.OrientationSize.width() - VIEWPORT_OVERLAY_MARGIN,
                                         VIEWPORT_OVERLAY_MARGIN),
                                 inputs.OrientationSize);
        layout.IsOrientationShown = IsInsideViewport(orientation, viewport) == true &&
                                    AreOverlaysTooClose(orientation, layout.Message) == false &&
                                    AreOverlaysTooClose(orientation, layout.Legend) == false;
        layout.Orientation = layout.IsOrientationShown == true ? orientation : QRectF();
    }
    layout.StatisticsForm = ViewportStatisticsForm::Hidden;
    if (inputs.StatisticsSize.isEmpty() == false)
    {
        const QPointF origin(VIEWPORT_OVERLAY_MARGIN, VIEWPORT_OVERLAY_MARGIN);
        const auto isClear = [&](const QRectF& panel) {
            return IsInsideViewport(panel, viewport) == true &&
                   AreOverlaysTooClose(panel, layout.Orientation) == false &&
                   AreOverlaysTooClose(panel, layout.Message) == false &&
                   AreOverlaysTooClose(panel, layout.Legend) == false;
        };
        const QRectF chosen(origin, inputs.StatisticsSize);
        const QRectF chip(origin,
                          inputs.StatisticsChipSize.isEmpty() == false ? inputs.StatisticsChipSize
                                                                       : inputs.StatisticsSize);
        if (isClear(chosen) == true)
        {
            layout.Statistics = chosen;
            layout.StatisticsForm = ViewportStatisticsForm::AsChosen;
        }
        else if (isClear(chip) == true)
        {
            layout.Statistics = chip;
            layout.StatisticsForm = ViewportStatisticsForm::Chip;
        }
    }
    if (inputs.ProjectSize.isEmpty() == false)
    {
        const qreal top = layout.Statistics.isEmpty() == true ? VIEWPORT_OVERLAY_MARGIN
                                                              : layout.Statistics.bottom() + VIEWPORT_OVERLAY_GAP;
        for (const ViewportStatisticsForm form : {ViewportStatisticsForm::AsChosen, ViewportStatisticsForm::Chip})
        {
            const QRectF panel(QPointF(VIEWPORT_OVERLAY_MARGIN, top),
                               form == ViewportStatisticsForm::Chip ? inputs.ProjectChipSize : inputs.ProjectSize);
            if (panel.isEmpty() == false && IsInsideViewport(panel, viewport) == true &&
                AreOverlaysTooClose(panel, layout.Orientation) == false &&
                AreOverlaysTooClose(panel, layout.Message) == false &&
                AreOverlaysTooClose(panel, layout.Legend) == false)
            {
                layout.Project = panel;
                layout.ProjectForm = form;
                break;
            }
        }
    }
    return layout;
}
} // namespace ludus::editor
