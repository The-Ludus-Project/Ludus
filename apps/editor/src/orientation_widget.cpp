#include "internal/orientation_widget.h"

#include "design_tokens.h"

#include <ludus/foundation/math/quaternion.hpp>

#include <QColor>
#include <QFont>
#include <QPainter>
#include <QtMath>

namespace ludus::editor
{
using namespace foundation;
namespace math = foundation::math;
namespace
{
constexpr qreal ARM_LENGTH_PIXEL = 29;
constexpr qreal POSITIVE_RADIUS_PIXEL = 9;
constexpr qreal NEGATIVE_RADIUS_PIXEL = 5.5;
constexpr qreal LINE_WIDTH_PIXEL = 2;
constexpr qreal RING_WIDTH_PIXEL = 1.5;
constexpr qreal RING_GAP_PIXEL = 2;
constexpr qreal GLYPH_PADDING_PIXEL = 1;
/// Extra pixels around a handle that still count as a click on it.
constexpr qreal HIT_SLOP_PIXEL = 2;
constexpr int NEGATIVE_FILL_ALPHA = 110;
/// Opacity of the disc behind the handles, of 255. Light enough that the widget does not read as a panel over the
/// scene, dark enough that the pastel handles keep their edge over a bright sky.
constexpr int DISC_BACKGROUND_ALPHA = 44;
constexpr int OUTLINE_ALPHA = 150;
/// Opacity of the hover halo, of 255. Quiet so the handle itself stays the signal, not a loud disc.
constexpr int HOVER_FILL_ALPHA = 56;
/// Extra radius of the hover halo around a handle, in logical pixels.
constexpr qreal HOVER_GROWTH_PIXEL = design::SPACING_EXTRA_SMALL * 0.75;
constexpr qreal LETTER_POINT_SIZE = 8.5;
constexpr QRgb LETTER_COLOUR = design::GetThemeArgb(design::ThemeColour::SurfaceViewport, true);
constexpr QRgb RING_COLOUR = design::GetThemeArgb(design::ThemeColour::TextHud, true);

struct AxisEnd final
{
    EditorAxisView View;
    math::Vector3 DirectionWorld;
    QRgb Colour;
    char Letter;
    bool IsPositive;
};
/// Looking at the scene from +X is the Right view (it looks along -X), from +Y the Top view, from +Z the Front view.
const StaticArray<AxisEnd, ORIENTATION_HANDLE_COUNT> AXIS_ENDS{{
    {EditorAxisView::Right, {1, 0, 0}, design::GetThemeArgb(design::ThemeColour::AxisX, true), 'X', true},
    {EditorAxisView::Left, {-1, 0, 0}, design::GetThemeArgb(design::ThemeColour::AxisX, true), 0, false},
    {EditorAxisView::Top, {0, 1, 0}, design::GetThemeArgb(design::ThemeColour::AxisY, true), 'Y', true},
    {EditorAxisView::Bottom, {0, -1, 0}, design::GetThemeArgb(design::ThemeColour::AxisY, true), 0, false},
    {EditorAxisView::Front, {0, 0, 1}, design::GetThemeArgb(design::ThemeColour::AxisZ, true), 'Z', true},
    {EditorAxisView::Back, {0, 0, -1}, design::GetThemeArgb(design::ThemeColour::AxisZ, true), 0, false},
}};

QImage MakeCircleGlyph(qreal ratio,
                       qreal radiusPixel,
                       const QPen& pen,
                       const QBrush& brush,
                       const QFont& font = {},
                       char letter = 0)
{
    const qreal halfStrokePixel = pen.style() == Qt::NoPen ? 0 : pen.widthF() * 0.5;
    const int32 diameter = qCeil(2 * (radiusPixel + halfStrokePixel + GLYPH_PADDING_PIXEL) * ratio);
    QImage glyph(diameter, diameter, QImage::Format_ARGB32_Premultiplied);
    if (glyph.isNull() == false)
    {
        glyph.setDevicePixelRatio(ratio);
        glyph.fill(Qt::transparent);
        QPainter painter(&glyph);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(pen);
        painter.setBrush(brush);
        const QPointF centrePixel = QRectF(QPointF(), glyph.deviceIndependentSize()).center();
        painter.drawEllipse(centrePixel, radiusPixel, radiusPixel);
        if (letter != 0)
        {
            painter.setFont(font);
            painter.setPen(QColor::fromRgb(LETTER_COLOUR));
            const QPointF radius(radiusPixel, radiusPixel);
            painter.drawText(QRectF(centrePixel - radius, centrePixel + radius),
                             Qt::AlignCenter,
                             QString(QLatin1Char(letter)));
        }
    }
    return glyph;
}

void DrawGlyph(QPainter& inoutPainter, const QImage& glyph, QPointF centrePixel)
{
    const qreal ratio = glyph.devicePixelRatio();
    const QPointF topLeftPhysical = centrePixel * ratio - QPointF(glyph.width(), glyph.height()) * 0.5;
    // Match glyph texels to device pixels so moving handles use the image blitter.
    const QPointF alignedTopLeftPhysical(qRound(topLeftPhysical.x()), qRound(topLeftPhysical.y()));
    inoutPainter.drawImage(alignedTopLeftPhysical / ratio, glyph);
}
} // namespace

QRectF GetOrientationWidgetRect(qreal viewportWidthPixel) noexcept
{
    return {viewportWidthPixel - ORIENTATION_WIDGET_SIZE_PIXEL - ORIENTATION_WIDGET_MARGIN_PIXEL,
            ORIENTATION_WIDGET_MARGIN_PIXEL,
            ORIENTATION_WIDGET_SIZE_PIXEL,
            ORIENTATION_WIDGET_SIZE_PIXEL};
}

OrientationLayout BuildOrientationLayout(const gameplay::camera::CameraSample& sample, const QRectF& rect) noexcept
{
    OrientationLayout layout;
    layout.OriginPixel = rect.center();
    const math::Vector3 rightWorld = math::Rotate(sample.Pose.Orientation, {1, 0, 0});
    const math::Vector3 upWorld = math::Rotate(sample.Pose.Orientation, {0, 1, 0});
    const math::Vector3 forwardWorld = math::Rotate(sample.Pose.Orientation, {0, 0, -1});
    for (usize index = 0; index < ORIENTATION_HANDLE_COUNT; ++index)
    {
        const AxisEnd& end = AXIS_ENDS[index];
        OrientationHandle& handle = layout.Handles[index];
        handle.View = end.View;
        handle.CentrePixel = layout.OriginPixel + QPointF(static_cast<qreal>(math::Dot(end.DirectionWorld, rightWorld)),
                                                          -static_cast<qreal>(math::Dot(end.DirectionWorld, upWorld))) *
                                                      ARM_LENGTH_PIXEL;
        handle.RadiusPixel = end.IsPositive == true ? POSITIVE_RADIUS_PIXEL : NEGATIVE_RADIUS_PIXEL;
        handle.Depth = math::Dot(end.DirectionWorld, forwardWorld);
        handle.Colour = end.Colour;
        handle.Letter = end.Letter;
        handle.IsPositive = end.IsPositive;
    }
    // Insertion sort, farthest first, so nearer handles paint over farther ones.
    for (usize index = 1; index < ORIENTATION_HANDLE_COUNT; ++index)
    {
        const OrientationHandle moving = layout.Handles[index];
        usize slot = index;
        while (slot > 0 && layout.Handles[slot - 1].Depth < moving.Depth)
        {
            layout.Handles[slot] = layout.Handles[slot - 1];
            --slot;
        }
        layout.Handles[slot] = moving;
    }
    return layout;
}

bool TryHitOrientationHandle(const OrientationLayout& layout, QPointF pointPixel, EditorAxisView& outView) noexcept
{
    // The last handle is the nearest one, so test from the back of the array.
    for (usize index = ORIENTATION_HANDLE_COUNT; index > 0; --index)
    {
        const OrientationHandle& handle = layout.Handles[index - 1];
        const QPointF offset = pointPixel - handle.CentrePixel;
        const qreal reach = handle.RadiusPixel + HIT_SLOP_PIXEL;
        if (QPointF::dotProduct(offset, offset) <= reach * reach)
        {
            outView = handle.View;
            return true;
        }
    }
    return false;
}

void OrientationWidgetPainter::updateGlyphs(qreal pixelRatio, const QFont& font)
{
    if (mPixelRatio == pixelRatio && mFont == font)
    {
        return;
    }
    mPixelRatio = pixelRatio;
    mFont = font;
    QFont letterFont = font;
    letterFont.setBold(true);
    letterFont.setPointSizeF(LETTER_POINT_SIZE);
    QColor discBackground = QColor::fromRgb(design::GetThemeArgb(design::ThemeColour::SurfaceViewport, true));
    discBackground.setAlpha(DISC_BACKGROUND_ALPHA);
    mDisc = MakeCircleGlyph(pixelRatio,
                            ARM_LENGTH_PIXEL + POSITIVE_RADIUS_PIXEL + RING_GAP_PIXEL,
                            Qt::NoPen,
                            discBackground);
    const QPen ringPen(QColor::fromRgb(RING_COLOUR), RING_WIDTH_PIXEL);
    mPositiveRing = MakeCircleGlyph(pixelRatio, POSITIVE_RADIUS_PIXEL + RING_GAP_PIXEL, ringPen, Qt::NoBrush);
    mNegativeRing = MakeCircleGlyph(pixelRatio, NEGATIVE_RADIUS_PIXEL + RING_GAP_PIXEL, ringPen, Qt::NoBrush);
    for (const AxisEnd& end : AXIS_ENDS)
    {
        HandleGlyphs& glyphs = mHandles[static_cast<usize>(end.View)];
        const qreal radiusPixel = end.IsPositive == true ? POSITIVE_RADIUS_PIXEL : NEGATIVE_RADIUS_PIXEL;
        QColor hover = QColor::fromRgb(end.Colour);
        hover.setAlpha(HOVER_FILL_ALPHA);
        glyphs.Hover = MakeCircleGlyph(pixelRatio, radiusPixel + HOVER_GROWTH_PIXEL, Qt::NoPen, hover);
        QColor colour = QColor::fromRgb(end.Colour);
        if (end.IsPositive == true)
        {
            glyphs.Handle = MakeCircleGlyph(pixelRatio, radiusPixel, Qt::NoPen, colour, letterFont, end.Letter);
        }
        else
        {
            QColor fill = colour;
            fill.setAlpha(NEGATIVE_FILL_ALPHA);
            colour.setAlpha(OUTLINE_ALPHA);
            glyphs.Handle = MakeCircleGlyph(pixelRatio, radiusPixel, QPen(colour, 1), fill);
        }
    }
}

void OrientationWidgetPainter::Paint(QPainter& inoutPainter,
                                     const OrientationLayout& layout,
                                     const gameplay::camera::CameraSample& sample,
                                     const EditorAxisView* hoveredViewOrNull)
{
    // Qt Quick may scale the painter instead of setting the backing image's device pixel ratio.
    updateGlyphs(inoutPainter.deviceTransform().m11(), inoutPainter.font());
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    inoutPainter.setRenderHint(QPainter::SmoothPixmapTransform, false);
    DrawGlyph(inoutPainter, mDisc, layout.OriginPixel);
    EditorAxisView current = EditorAxisView::Front;
    const bool isOnAxis = TryGetEditorAxisView(sample, current);
    for (const OrientationHandle& handle : layout.Handles)
    {
        const HandleGlyphs& glyphs = mHandles[static_cast<usize>(handle.View)];
        const bool isHovered = hoveredViewOrNull != nullptr && handle.View == *hoveredViewOrNull;
        if (isHovered == true)
        {
            DrawGlyph(inoutPainter, glyphs.Hover, handle.CentrePixel);
        }
        if (handle.IsPositive == true)
        {
            inoutPainter.setPen(QPen(QColor::fromRgb(handle.Colour), LINE_WIDTH_PIXEL, Qt::SolidLine, Qt::RoundCap));
            inoutPainter.drawLine(layout.OriginPixel, handle.CentrePixel);
        }
        DrawGlyph(inoutPainter, glyphs.Handle, handle.CentrePixel);
        if (isOnAxis == true && handle.View == current)
        {
            DrawGlyph(inoutPainter, handle.IsPositive == true ? mPositiveRing : mNegativeRing, handle.CentrePixel);
        }
    }
    inoutPainter.restore();
}
} // namespace ludus::editor
