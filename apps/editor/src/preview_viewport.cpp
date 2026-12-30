#include "internal/preview_viewport.h"

#include "internal/camera_composition_preview.h"
#include "internal/editor_icons.h"
#include "internal/editor_style.h"
#include "internal/empty_world_view.h"
#include "internal/orientation_widget.h"
#include "internal/preview_shading.h"
#include "internal/reference_capture_window.h"
#include "internal/theme_colour.h"
#include "internal/tooltip_text.h"
#include "internal/viewport_debug_text.h"
#include "internal/viewport_hud_text.h"
#include "internal/viewport_pass_bars.h"
#include "internal/viewport_screenshot.h"
#include "internal/viewport_size.h"
#include "internal/viewport_statistics.h"
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/rendering_workspace_status.h"
#    include "internal/virtual_camera.h"
#    include "internal/world_workspace.h"
#    include <QDialog>
#endif

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/foundation/time/time.hpp>
#include <ludus/graphics/renderer/render_graph.hpp>

#include <algorithm>
#include <new>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QKeySequence>
#include <QLabel>
#include <QLayout>
#include <QLinearGradient>
#include <QList>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QStringList>
#include <QStringView>
#include <QStyle>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWidgetAction>
#include <QtGlobal>

#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
#    include "internal/browser_viewport.h"
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    include "internal/offscreen_frame_reader.h"
#    include "internal/preview_shader_reload.h"
#    include "internal/qt_viewport_device.h"
#    include "internal/ray_path_inspection.h"
#    include "internal/render_graph_preview.h"
#    include "internal/renderer_workspace.h"
#    include "internal/viewport_debug_panel.h"
#    include "internal/viewport_object_overlay_item.h"
#    include "internal/viewport_render_recovery.h"
#    include "internal/world_graph_view.h"
#    include <QLibraryInfo>
#    include <QQuickItem>
#    include <QQuickItemGrabResult>
#    include <QQuickPaintedItem>
#    include <QQuickWindow>
#    include <QSGSimpleTextureNode>
#    include <QSGTexture>
#    include <QThread>
#    include <QVersionNumber>
#endif

namespace ludus::editor
{
using namespace foundation;
namespace math = foundation::math;
namespace renderer = graphics::renderer;
namespace rhi = graphics::rhi;
namespace
{
/// Colour of the viewport background, also painted in the bars around a letterboxed frame.
constexpr QRgb VIEWPORT_BACKGROUND = GetViewportArgb(design::ThemeColour::SurfaceViewport);
/// Arrow-key and spin-button step of the field of view control, in degrees.
constexpr float64 FIELD_OF_VIEW_STEP_DEGREES = 5;
/// Arrow-key and spin-button step of the fly speed control, as a multiplier.
constexpr float64 FLY_SPEED_STEP = 0.25;
/// Decimals the fly speed control shows, enough for a quarter step and the slowest admitted speed.
constexpr int32 FLY_SPEED_DECIMALS = 2;
/// Significant digits of the fly speed readout over the frame, such as "1.25×" or "0.0128×".
constexpr int32 FLY_SPEED_READOUT_DIGITS = 3;
/// The fly speed multiplier as the status overlay shows it.
[[nodiscard]] QString FormatFlySpeedStatus(float32 multiplier)
{
    return QStringLiteral("Fly speed %1×")
        .arg(QString::number(static_cast<float64>(multiplier), 'g', FLY_SPEED_READOUT_DIGITS));
}
/// Outline drawn around a letterboxed frame so its edge stays visible over a dark scene.
constexpr QRgb FRAME_OUTLINE = GetViewportArgb(design::ThemeColour::BorderSubtle);
/// Width of the shading menu in characters; longer labels are cut, and the full text is in the tooltip.
constexpr int SHADING_COMBO_CHARACTERS = 12;
/// Side of the viewport toolbar's icons, in logical pixels.
constexpr int VIEWPORT_TOOLBAR_ICON_PIXELS = design::SPACING_LARGE;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// Shows or hides a widget that was added to the controls toolbar. A toolbar owns the visibility of its
/// widgets through their actions, so hiding the widget itself would be undone on the next layout.
void SetControlVisible(QToolBar& inoutControls, QWidget* controlOrNull, bool isVisible)
{
    if (controlOrNull == nullptr)
    {
        return;
    }
    for (QAction* action : inoutControls.actions())
    {
        if (inoutControls.widgetForAction(action) == controlOrNull)
        {
            action->setVisible(isVisible);
            return;
        }
    }
}
#endif
/// Inserts @p inoutAction into the controls toolbar before @p beforeOrNull (appends when null) and names the
/// button the toolbar makes for it. A plain action rather than a custom widget: when the row is too narrow, the
/// toolbar's overflow menu lists the actions that did not fit but leaves custom widgets out, so a command added as
/// its own button would become unreachable.
QToolButton&
InsertCommand(QToolBar& inoutControls, QAction* beforeOrNull, QAction& inoutAction, const QString& objectName)
{
    inoutControls.insertAction(beforeOrNull, &inoutAction);
    QToolButton* button = qobject_cast<QToolButton*>(inoutControls.widgetForAction(&inoutAction));
    LUDUS_REQUIRE(button != nullptr);
    button->setObjectName(objectName);
    // Toolbar buttons take no keyboard focus by default; the viewport's commands stay reachable with Tab.
    button->setFocusPolicy(Qt::TabFocus);
    return *button;
}
/// What the Rendering menu holds; its tooltip adds which of its switches are on, since they are not on the row.
constexpr QStringView RENDERING_MENU_TOOLTIP =
    u"Exposure, Work Light, trial renderer features and Force raster. A tick marks each switch that is on.";
/// Keeps the Rendering command's tooltip naming the switches in @p menu that are on.
void RefreshRenderingSummary(QAction& inoutRendering, const QMenu& menu)
{
    QStringList enabled;
    for (const QAction* action : menu.actions())
    {
        if (action->isCheckable() == true && action->isChecked() == true && action->isVisible() == true)
        {
            enabled.append(action->text());
        }
    }
    const QString summary = RENDERING_MENU_TOOLTIP.toString();
    inoutRendering.setToolTip(enabled.isEmpty() == true
                                  ? summary
                                  : QStringLiteral("%1\\nOn: %2.").arg(summary, enabled.join(QStringLiteral(", "))));
    // A toolbar button keeps the tooltip it had when its action was added, so copy the summary onto it.
    if (QWidget* viewportOrNull = qobject_cast<QWidget*>(inoutRendering.parent()); viewportOrNull != nullptr)
    {
        if (QToolButton* buttonOrNull = viewportOrNull->findChild<QToolButton*>(QStringLiteral("viewportRendering"));
            buttonOrNull != nullptr)
        {
            buttonOrNull->setToolTip(inoutRendering.toolTip());
        }
    }
}
/// Adds @p inoutSwitch to the Rendering menu before @p beforeOrNull and keeps the Rendering tooltip's summary in
/// step with its state.
void AddRenderingSwitch(QAction& inoutRendering, QMenu& inoutMenu, QAction* beforeOrNull, QAction& inoutSwitch)
{
    inoutMenu.insertAction(beforeOrNull, &inoutSwitch);
    QObject::connect(&inoutSwitch, &QAction::changed, &inoutRendering, [&inoutRendering, &inoutMenu]() {
        RefreshRenderingSummary(inoutRendering, inoutMenu);
    });
    RefreshRenderingSummary(inoutRendering, inoutMenu);
}
/// Places every presentation widget (message and grid, render surface, readback canvas, graph
/// view or browser proxy) on the frame of the current size preset, centred in the layout's area.
/// Only one of them is visible at a time, so they share the frame instead of stacking.
/// Accent strip along the bottom edge of the viewport controls, just above the frame, lit while the viewport has
/// keyboard focus. The native render surface covers the frame, so a ring cannot be painted around it; the strip
/// floats over the toolbar's edge rather than taking layout space, so focus never resizes the surface.
class ViewportFocusStrip final : public QWidget
{
public:
    ViewportFocusStrip(QWidget& inoutViewport, QWidget& inoutControls)
        : QWidget(&inoutViewport), mViewport(inoutViewport), mControls(inoutControls)
    {
        setObjectName(QStringLiteral("viewportFocusStrip"));
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setFocusPolicy(Qt::NoFocus);
        inoutViewport.installEventFilter(this);
        inoutControls.installEventFilter(this);
        place();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        const QEvent::Type type = event->type();
        const bool isFocusChange = watched == &mViewport && (type == QEvent::FocusIn || type == QEvent::FocusOut);
        const bool isControlsChange = watched == &mControls && (type == QEvent::Resize || type == QEvent::Move ||
                                                                type == QEvent::Show || type == QEvent::Hide);
        if (isFocusChange == true || isControlsChange == true)
        {
            place();
        }
        return QWidget::eventFilter(watched, event);
    }
    void paintEvent(QPaintEvent*) override
    {
        // Link carries the accent the editor style draws focus rings with.
        QPainter(this).fillRect(rect(), palette().color(QPalette::Link));
    }

private:
    void place()
    {
        const EditorStyle* editorStyleOrNull = GetEditorStyleOrNull();
        const int height = editorStyleOrNull != nullptr ? editorStyleOrNull->GetFocusRingWidth()
                                                        : style()->pixelMetric(QStyle::PM_DefaultFrameWidth);
        const QRect controls = mControls.geometry();
        setGeometry(controls.left(), controls.bottom() + 1 - height, controls.width(), height);
        setVisible(mViewport.hasFocus() == true && mControls.isVisible() == true);
        raise();
    }

    QWidget& mViewport;
    QWidget& mControls;
};

class ViewportFrameLayout final : public QLayout
{
public:
    ViewportFrameLayout() = default;
    ~ViewportFrameLayout() override
    {
        for (QLayoutItem* item : mItems)
        {
            delete item;
        }
    }
    /// Select the preset and place the widgets on its frame at once.
    void SetSize(ViewportSize size)
    {
        mSize = size;
        setGeometry(geometry());
    }
    [[nodiscard]] QRect GetFrameRectangle() const noexcept
    {
        return ComputeViewportFrameRectangle(mSize, geometry());
    }
    void addItem(QLayoutItem* item) override
    {
        mItems.append(item);
        invalidate();
    }
    [[nodiscard]] int count() const override
    {
        return static_cast<int>(mItems.size());
    }
    [[nodiscard]] QLayoutItem* itemAt(int index) const override
    {
        return index >= 0 && index < mItems.size() ? mItems.at(index) : nullptr;
    }
    QLayoutItem* takeAt(int index) override
    {
        if (index < 0 || index >= mItems.size())
        {
            return nullptr;
        }
        QLayoutItem* item = mItems.takeAt(index);
        invalidate();
        return item;
    }
    [[nodiscard]] Qt::Orientations expandingDirections() const override
    {
        return Qt::Horizontal | Qt::Vertical;
    }
    [[nodiscard]] QSize sizeHint() const override
    {
        QSize hint;
        for (const QLayoutItem* item : mItems)
        {
            if (item->isEmpty() == false)
            {
                hint = hint.expandedTo(item->sizeHint());
            }
        }
        return hint;
    }
    [[nodiscard]] QSize minimumSize() const override
    {
        QSize minimum;
        for (const QLayoutItem* item : mItems)
        {
            if (item->isEmpty() == false)
            {
                minimum = minimum.expandedTo(item->minimumSize());
            }
        }
        return minimum;
    }
    void setGeometry(const QRect& rectangle) override
    {
        QLayout::setGeometry(rectangle);
        const QRect frame = GetFrameRectangle();
        for (QLayoutItem* item : mItems)
        {
            item->setGeometry(frame);
        }
    }

private:
    QList<QLayoutItem*> mItems;
    ViewportSize mSize;
};
/// The navigation help: three short lines, so it stays beside its button and off the picture. Every
/// preview backend shows it, including the browser editor.
QString GetNavigationHelp()
{
#if defined(Q_OS_MACOS)
    const QString modifier = QStringLiteral("Option");
#else
    const QString modifier = QStringLiteral("Alt");
#endif
    return modifier + QStringLiteral("-drag: orbit · Shift-") + modifier +
           QStringLiteral("-drag: pan · Scroll: zoom\n"
                          "Hold right mouse to look; add WASD/QE to fly (scroll sets speed)\n"
                          "F frames the selection · Home frames all");
}
} // namespace
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
namespace
{
/// Inset of the statistics panel from the viewport's top-left corner, in logical pixels.
constexpr qreal STATISTICS_MARGIN = VIEWPORT_OVERLAY_MARGIN;
/// Padding of a viewport message chip, in logical pixels. Statistics use VIEWPORT_STATISTICS_PADDING.
constexpr qreal STATISTICS_PADDING = design::SPACING_SMALL;
/// Corner radius of the statistics panel, in logical pixels.
constexpr qreal STATISTICS_CORNER_RADIUS = design::RADIUS_GROUP;
/// Width of the severity edge at the left of an error message, in logical pixels.
constexpr qreal MESSAGE_SEVERITY_EDGE_WIDTH = design::SPACING_EXTRA_SMALL;
/// Opacity, of 255, of the message and legend panels (the statistics panel shares the value) and of the shader error
/// panel.
constexpr int STATISTICS_BACKGROUND_OPACITY = VIEWPORT_OVERLAY_BACKGROUND_OPACITY;
constexpr int SHADER_ERROR_OPACITY = 215;
/// Translucent dark panel behind the statistics text, kept readable over any debug view.
constexpr QRgb STATISTICS_BACKGROUND =
    WithAlpha(GetViewportArgb(design::ThemeColour::SurfaceViewport), STATISTICS_BACKGROUND_OPACITY);
/// Statistics text colour.
constexpr QRgb STATISTICS_TEXT = GetViewportArgb(design::ThemeColour::TextHud);
/// Statistics labels, quieter than their values.
constexpr QRgb STATISTICS_LABEL = GetViewportArgb(design::ThemeColour::TextHudQuiet);
/// Edge that marks an error message.
constexpr QRgb MESSAGE_ERROR_EDGE = GetViewportArgb(design::ThemeColour::StatusDanger);
/// Translucent red panel behind live shader errors and restart notices.
constexpr QRgb SHADER_ERROR_BACKGROUND =
    WithAlpha(GetViewportArgb(design::ThemeColour::StatusDangerSurface), SHADER_ERROR_OPACITY);
/// Live shaders toggle tooltip; while an error is shown the tooltip carries its full text instead.
QString GetLiveShadersToolTip()
{
    return QStringLiteral(
        "Watch this engine checkout's renderer shaders (modules/graphics/renderer/shaders and their "
        "includes). Saved edits compile in the background with ludus-shader-worker and replace the "
        "viewport's shaders in every shading mode without restarting. Compile errors keep the last good "
        "shaders and are shown over the viewport.");
}
/// Stacking order above the frame item, so clearFrames recreating that item never covers it.
constexpr qreal STATISTICS_Z = 1;
/// What an overlay panel holds: statistics are a label and value grid; messages are wrapped sentences, and an
/// error message carries the danger colour.
enum class OverlayKind : uint8
{
    Statistics,
    Message,
    ErrorMessage,
};
/// Padding at the left of a panel's text, which holds the severity edge of an error message.
QFont GetOverlayFont(OverlayKind kind)
{
    return kind == OverlayKind::Statistics ? GetViewportStatisticsFont() : GetViewportHudFont();
}
qreal GetOverlayPadding(OverlayKind kind)
{
    return kind == OverlayKind::Statistics ? static_cast<qreal>(VIEWPORT_STATISTICS_PADDING) : STATISTICS_PADDING;
}
int GetOverlayBackgroundOpacity(OverlayKind kind)
{
    return kind == OverlayKind::Statistics ? VIEWPORT_STATISTICS_BACKGROUND_OPACITY : STATISTICS_BACKGROUND_OPACITY;
}
qreal GetOverlayLeftPadding(OverlayKind kind)
{
    return kind == OverlayKind::ErrorMessage ? GetOverlayPadding(kind) + MESSAGE_SEVERITY_EDGE_WIDTH
                                             : GetOverlayPadding(kind);
}
/// Size of the padded overlay panel for text, in logical pixels; empty text has no panel.
QSizeF MeasureStatistics(const QString& text, OverlayKind kind = OverlayKind::Statistics)
{
    if (text.isEmpty() == true)
    {
        return {};
    }
    const QSizeF content = kind == OverlayKind::Statistics
                               ? MeasureViewportHudGrid(text, GetOverlayFont(kind))
                               : QFontMetricsF(GetOverlayFont(kind)).boundingRect(QRectF(), Qt::AlignLeft, text).size();
    return {content.width() + GetOverlayLeftPadding(kind) + GetOverlayPadding(kind),
            content.height() + 2 * GetOverlayPadding(kind)};
}
/// Draw the pass bars behind the last lines of the text, which are the pass rows, in the label area only:
/// content is the grid's rectangle and a bar never reaches the value column.
void PaintPassBars(QPainter& inoutPainter, const QString& text, const QRectF& content, const ViewportPassBars& bars)
{
    if (bars.RowCount == 0)
    {
        return;
    }
    const qsizetype lineCount = text.count(QLatin1Char('\n')) + 1;
    const qsizetype firstRow = lineCount - static_cast<qsizetype>(bars.RowCount + bars.TrailingLines);
    const QFont font = GetOverlayFont(OverlayKind::Statistics);
    PaintViewportPassBars(inoutPainter,
                          GetViewportHudBarArea(content, text, font, firstRow, static_cast<qsizetype>(bars.RowCount)),
                          GetViewportHudLineHeight(font),
                          firstRow,
                          bars);
}
/// Paint an overlay panel (statistics or a viewport message) with its top-left corner at origin.
void PaintStatistics(QPainter& inoutPainter,
                     const QString& text,
                     QPointF origin,
                     OverlayKind kind = OverlayKind::Statistics,
                     const ViewportPassBars& bars = {})
{
    if (text.isEmpty() == true)
    {
        return;
    }
    const QRectF panel(origin, MeasureStatistics(text, kind));
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    inoutPainter.setPen(Qt::NoPen);
    const QRgb background =
        kind == OverlayKind::ErrorMessage
            ? SHADER_ERROR_BACKGROUND
            : WithAlpha(GetViewportArgb(design::ThemeColour::SurfaceViewport), GetOverlayBackgroundOpacity(kind));
    inoutPainter.setBrush(QColor::fromRgba(background));
    inoutPainter.drawRoundedRect(panel, STATISTICS_CORNER_RADIUS, STATISTICS_CORNER_RADIUS);
    const QRectF content = panel.adjusted(GetOverlayLeftPadding(kind),
                                          GetOverlayPadding(kind),
                                          -GetOverlayPadding(kind),
                                          -GetOverlayPadding(kind));
    if (kind == OverlayKind::ErrorMessage)
    {
        // The severity edge says "error" before the text is read, as the status colours do elsewhere.
        inoutPainter.setBrush(QColor::fromRgb(MESSAGE_ERROR_EDGE));
        inoutPainter.drawRoundedRect(QRectF(panel.left(), panel.top(), MESSAGE_SEVERITY_EDGE_WIDTH, panel.height()),
                                     MESSAGE_SEVERITY_EDGE_WIDTH / 2,
                                     MESSAGE_SEVERITY_EDGE_WIDTH / 2);
    }
    if (kind == OverlayKind::Statistics)
    {
        PaintPassBars(inoutPainter, text, content, bars);
        PaintViewportHudGrid(inoutPainter, content, text, GetOverlayFont(kind), STATISTICS_LABEL, STATISTICS_TEXT);
    }
    else
    {
        inoutPainter.setFont(GetOverlayFont(kind));
        inoutPainter.setPen(QColor::fromRgb(STATISTICS_TEXT));
        inoutPainter.drawText(content, Qt::AlignLeft | Qt::AlignTop, text);
    }
    inoutPainter.restore();
}
} // namespace

/// Fit each line of an overlay to maxWidth (the viewport minus margins): wrap a sentence at spaces, so
/// an explanation stays whole, and shorten only a single word wider than the panel, keeping both ends
/// so a long path still shows its file name and line. A non-positive maxWidth keeps text.
QString FitOverlayText(const QString& text, qreal maxWidth)
{
    const qreal available = maxWidth - 2 * (STATISTICS_MARGIN + STATISTICS_PADDING) - MESSAGE_SEVERITY_EDGE_WIDTH;
    if (text.isEmpty() == true || maxWidth <= 0 || available <= 0)
    {
        return text;
    }
    const QFontMetricsF metrics(GetViewportHudFont());
    QStringList fitted;
    for (const QString& line : text.split(QLatin1Char('\n')))
    {
        QString current;
        for (const QString& word : line.split(QLatin1Char(' ')))
        {
            const QString candidate = current.isEmpty() == true ? word : current + QLatin1Char(' ') + word;
            if (current.isEmpty() == false && metrics.horizontalAdvance(candidate) > available)
            {
                fitted.append(current);
                current = metrics.elidedText(word, Qt::ElideMiddle, available);
                continue;
            }
            current = metrics.elidedText(candidate, Qt::ElideMiddle, available);
        }
        fitted.append(current);
    }
    return fitted.join(QLatin1Char('\n'));
}

QMessageBox* SuggestRasterFallback(QWidget& inoutParent, RenderPreview& inoutSource, float64 frameMilliseconds)
{
    constexpr float64 MILLISECONDS_PER_SECOND = 1000;
    QMessageBox* suggestion = new QMessageBox(&inoutParent);
    suggestion->setObjectName(QStringLiteral("viewportSlowFrameSuggestion"));
    suggestion->setAttribute(Qt::WA_DeleteOnClose);
    suggestion->setIcon(QMessageBox::Question);
    suggestion->setWindowTitle(QStringLiteral("Slow viewport"));
    suggestion->setText(QStringLiteral("The project's render graph took %1 s per frame over the last %2 frames.")
                            .arg(QString::number(frameMilliseconds / MILLISECONDS_PER_SECOND, 'f', 1))
                            .arg(ViewportSlowFrameMonitor::SLOW_FRAME_STREAK));
    suggestion->setInformativeText(
        QStringLiteral("Switch this viewport to the engine's default raster renderer? This turns on Force raster in "
                       "the viewport toolbar; turn it off there to return to the project's render graph. The render "
                       "graph and the World are not changed."));
    QPushButton* switchToRaster = suggestion->addButton(QStringLiteral("Switch to raster"), QMessageBox::AcceptRole);
    switchToRaster->setObjectName(QStringLiteral("viewportSlowFrameSwitch"));
    QPushButton* keep = suggestion->addButton(QStringLiteral("Keep current renderer"), QMessageBox::RejectRole);
    keep->setObjectName(QStringLiteral("viewportSlowFrameKeep"));
    suggestion->setDefaultButton(switchToRaster);
    suggestion->setEscapeButton(keep);
    suggestion->setWindowModality(Qt::WindowModal);
    QObject::connect(switchToRaster, &QPushButton::clicked, &inoutSource, [&inoutSource]() {
        inoutSource.SetForceRaster(true);
    });
    suggestion->open();
    return suggestion;
}

namespace
{
/// Top-left of a viewport message (live shader status, a graph problem, fly speed): centred at the bottom of a
/// viewport of viewportSize, apart from the statistics at the top-left, and above the bottom reservedHeight (the
/// legend's band). A message wider than the viewport starts at the margin.
QPointF GetShaderStatusOrigin(QSizeF viewportSize, QSizeF messageSize, qreal reservedHeight)
{
    const qreal left = std::max(STATISTICS_MARGIN, (viewportSize.width() - messageSize.width()) / 2);
    const qreal top =
        std::max(STATISTICS_MARGIN, viewportSize.height() - reservedHeight - messageSize.height() - STATISTICS_MARGIN);
    return {left, top};
}
/// Width of the legend's colour bar, in logical pixels.
constexpr qreal LEGEND_BAR_WIDTH = 168;
/// Height of the legend's colour bar, in logical pixels.
constexpr qreal LEGEND_BAR_HEIGHT = 10;
/// Gap between the legend's title, bar and end labels, in logical pixels.
constexpr qreal LEGEND_GAP = 4;
/// Colour stops sampled along the legend bar; the ramp is smooth enough that this matches the shader.
constexpr int32 LEGEND_STOP_COUNT = 16;
/// Outline around the legend bar so its dark end stays visible on the translucent panel.
constexpr QRgb LEGEND_BAR_OUTLINE = GetViewportArgb(design::ThemeColour::BorderControl);
/// Space between the end labels of a legend, in logical pixels.
constexpr qreal LEGEND_LABEL_GAP = 12;
QLinearGradient MakeLegendGradient(PreviewLegendRamp ramp)
{
    QLinearGradient gradient(0, 0, 1, 0);
    gradient.setCoordinateMode(QGradient::ObjectBoundingMode);
    for (int32 stop = 0; stop < LEGEND_STOP_COUNT; ++stop)
    {
        const float32 position = static_cast<float32>(stop) / static_cast<float32>(LEGEND_STOP_COUNT - 1);
        const math::Vector3 colour = GetPreviewRampColour(ramp, position);
        gradient.setColorAt(static_cast<qreal>(position), QColor::fromRgbF(colour.X, colour.Y, colour.Z));
    }
    return gradient;
}
/// Size of the padded legend panel, in logical pixels.
QSizeF MeasureLegend(const PreviewLegend& legend)
{
    const QFontMetricsF metrics(GetViewportHudFont());
    const qreal labelsWidth =
        metrics.horizontalAdvance(legend.LowLabel) + LEGEND_LABEL_GAP + metrics.horizontalAdvance(legend.HighLabel);
    const qreal contentWidth = std::max({LEGEND_BAR_WIDTH, metrics.horizontalAdvance(legend.Title), labelsWidth});
    const qreal contentHeight = 2 * metrics.height() + LEGEND_BAR_HEIGHT + 2 * LEGEND_GAP;
    return {contentWidth + 2 * STATISTICS_PADDING, contentHeight + 2 * STATISTICS_PADDING};
}
/// Paint a legend panel with its top-left corner at origin: title, colour bar, then the two end labels.
void PaintLegend(QPainter& inoutPainter, const PreviewLegend& legend, QPointF origin)
{
    const QSizeF size = MeasureLegend(legend);
    const QFontMetricsF metrics(GetViewportHudFont());
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    inoutPainter.setPen(Qt::NoPen);
    inoutPainter.setBrush(QColor::fromRgba(STATISTICS_BACKGROUND));
    inoutPainter.drawRoundedRect(QRectF(origin, size), STATISTICS_CORNER_RADIUS, STATISTICS_CORNER_RADIUS);
    inoutPainter.setFont(GetViewportHudFont());
    inoutPainter.setPen(QColor::fromRgb(STATISTICS_TEXT));
    const qreal left = origin.x() + STATISTICS_PADDING;
    const qreal contentWidth = size.width() - 2 * STATISTICS_PADDING;
    qreal top = origin.y() + STATISTICS_PADDING;
    inoutPainter.drawText(QRectF(left, top, contentWidth, metrics.height()),
                          Qt::AlignLeft | Qt::AlignTop,
                          legend.Title);
    top += metrics.height() + LEGEND_GAP;
    const QRectF bar(left, top, contentWidth, LEGEND_BAR_HEIGHT);
    inoutPainter.setBrush(MakeLegendGradient(legend.Ramp));
    inoutPainter.setPen(QColor::fromRgb(LEGEND_BAR_OUTLINE));
    inoutPainter.drawRect(bar);
    inoutPainter.setPen(QColor::fromRgb(STATISTICS_TEXT));
    top += LEGEND_BAR_HEIGHT + LEGEND_GAP;
    const QRectF labels(left, top, contentWidth, metrics.height());
    inoutPainter.drawText(labels, Qt::AlignLeft | Qt::AlignTop, legend.LowLabel);
    inoutPainter.drawText(labels, Qt::AlignRight | Qt::AlignTop, legend.HighLabel);
    inoutPainter.restore();
}
/// Height a shown legend takes from the bottom of the viewport, margin included, so a message sits above it.
qreal GetLegendReservedHeight(const PreviewLegend* legendOrNull)
{
    return legendOrNull == nullptr ? 0 : MeasureLegend(*legendOrNull).height() + STATISTICS_MARGIN;
}
/// Each project event gets at most one line, with the full text available in the inspector.
QString FitDebugEvents(const QString& events, QSizeF viewport)
{
    const QFontMetricsF metrics(GetViewportHudFont());
    const qreal padding = 2 * (STATISTICS_MARGIN + STATISTICS_PADDING);
    if (events.isEmpty() == true || viewport.width() <= padding || viewport.height() < padding + metrics.height())
    {
        return {};
    }
    QStringList lines = events.split(QLatin1Char('\n'));
    if (lines.size() > 1 && viewport.height() < padding + 2 * metrics.lineSpacing())
    {
        lines.removeFirst();
    }
    for (QString& line : lines)
    {
        line = metrics.elidedText(line, Qt::ElideRight, viewport.width() - padding);
    }
    return lines.join(QLatin1Char('\n'));
}

QString GetProjectDisplay(const ViewportOverlayLayout& layout, const QString& project)
{
    if (layout.ProjectForm == ViewportStatisticsForm::Chip)
    {
        return QStringLiteral("Project");
    }
    return layout.ProjectForm == ViewportStatisticsForm::AsChosen ? project : QString();
}

/// Place the overlays of a viewport of viewportSize from what each has to show (see ComputeViewportOverlayLayout).
/// statisticsText is the form the person chose and statisticsChipText the one-line chip it condenses to; message is
/// the already fitted message text. Every presentation and every hit test calls this with the same content, so what
/// is drawn is what answers clicks.
ViewportOverlayLayout ComputeOverlays(QSizeF viewportSize,
                                      const QString& statisticsText,
                                      const QString& statisticsChipText,
                                      const QString& message,
                                      OverlayKind messageKind,
                                      const PreviewLegend* legendOrNull,
                                      bool isOrientationAllowed,
                                      const QString& project)
{
    ViewportOverlayInputs inputs;
    inputs.ViewportSize = viewportSize;
    inputs.StatisticsSize = MeasureStatistics(statisticsText);
    inputs.StatisticsChipSize = MeasureStatistics(statisticsChipText);
    inputs.MessageSize = MeasureStatistics(message, messageKind);
    if (project.isEmpty() == false)
    {
        inputs.ProjectSize = MeasureStatistics(project);
        inputs.ProjectChipSize = MeasureStatistics(QStringLiteral("Project"));
    }
    inputs.LegendSize = legendOrNull != nullptr ? MeasureLegend(*legendOrNull) : QSizeF();
    if (isOrientationAllowed == true)
    {
        inputs.OrientationSize = QSizeF(ORIENTATION_WIDGET_SIZE_PIXEL, ORIENTATION_WIDGET_SIZE_PIXEL);
    }
    return ComputeViewportOverlayLayout(inputs);
}
/// Overlay panel inside the viewport's QQuickWindow. A sibling QWidget would sit under the
/// native window that createWindowContainer embeds on macOS and Linux; a scene-graph item is
/// composited by Qt Quick in the same Metal/Vulkan pass as the frame, so it is always on top.
class StatisticsItem final : public QQuickPaintedItem
{
public:
    /// isMessage: a viewport message, centred at the bottom of the parent item; otherwise the statistics grid at the
    /// top-left corner.
    StatisticsItem(QQuickItem* parent, const QString& name, bool isMessage = false)
        : QQuickPaintedItem(parent), mIsMessage(isMessage)
    {
        setObjectName(name);
        setZ(STATISTICS_Z);
        setPosition({STATISTICS_MARGIN, STATISTICS_MARGIN});
        setAntialiasing(true);
        setVisible(false);
        if (mIsMessage == true)
        {
            connect(parent, &QQuickItem::widthChanged, this, [this]() { place(); });
            connect(parent, &QQuickItem::heightChanged, this, [this]() { place(); });
        }
    }
    void SetText(const QString& text, OverlayKind kind = OverlayKind::Statistics, const ViewportPassBars& bars = {})
    {
        const bool hasSameBars = bars.RowCount == mBars.RowCount && bars.IsSlowestWarning == mBars.IsSlowestWarning;
        mBars = bars;
        if (text == mText && kind == mKind)
        {
            if (hasSameBars == false)
            {
                update();
            }
            return;
        }
        mText = text;
        mKind = kind;
        setSize(MeasureStatistics(text, kind));
        setVisible(text.isEmpty() == false);
        place();
        update();
    }
    /// Keep a message above the bottom reservedHeight of the parent, where the legend is.
    void SetReservedHeight(qreal reservedHeight)
    {
        mReservedHeight = reservedHeight;
        place();
    }
    void paint(QPainter* painter) override
    {
        PaintStatistics(*painter, mText, {0, 0}, mKind, mBars);
    }

private:
    void place()
    {
        if (mIsMessage == true && parentItem() != nullptr)
        {
            setPosition(GetShaderStatusOrigin(parentItem()->size(), size(), mReservedHeight));
        }
    }
    QString mText;
    OverlayKind mKind = OverlayKind::Statistics;
    ViewportPassBars mBars;
    bool mIsMessage = false;
    qreal mReservedHeight = 0;
};
/// Legend key of the current debug view, anchored to the bottom-left corner of the viewport window.
class LegendItem final : public QQuickPaintedItem
{
public:
    explicit LegendItem(QQuickItem* parent) : QQuickPaintedItem(parent)
    {
        setObjectName(QStringLiteral("viewportLegendOverlay"));
        setZ(STATISTICS_Z);
        setAntialiasing(true);
        setVisible(false);
        connect(parent, &QQuickItem::heightChanged, this, [this]() { place(); });
    }
    /// Show the legend, or hide the panel when legendOrNull is null.
    void SetLegend(const PreviewLegend* legendOrNull)
    {
        const bool wasLegendShown = mHasLegend;
        mHasLegend = legendOrNull != nullptr;
        if (mHasLegend == true)
        {
            if (wasLegendShown == true && mLegend.Title == legendOrNull->Title && mLegend.Ramp == legendOrNull->Ramp &&
                mLegend.LowLabel == legendOrNull->LowLabel && mLegend.HighLabel == legendOrNull->HighLabel)
            {
                return;
            }
            mLegend = *legendOrNull;
            setSize(MeasureLegend(mLegend));
            place();
        }
        setVisible(mHasLegend);
        update();
    }
    void paint(QPainter* painter) override
    {
        if (mHasLegend == true)
        {
            PaintLegend(*painter, mLegend, {0, 0});
        }
    }

private:
    void place()
    {
        setPosition({STATISTICS_MARGIN, parentItem()->height() - height() - STATISTICS_MARGIN});
    }
    PreviewLegend mLegend;
    bool mHasLegend = false;
};
/// Plain widget that paints the last complete CPU or offscreen frame, scaled to its rectangle.
/// Axis orientation widget anchored to the top-right corner of the viewport window.
class OrientationItem final : public QQuickPaintedItem
{
public:
    explicit OrientationItem(QQuickItem* parent) : QQuickPaintedItem(parent)
    {
        setObjectName(QStringLiteral("viewportOrientationOverlay"));
        setZ(STATISTICS_Z);
        setVisible(false);
        setSize({ORIENTATION_WIDGET_SIZE_PIXEL, ORIENTATION_WIDGET_SIZE_PIXEL});
        connect(parent, &QQuickItem::widthChanged, this, [this]() { place(); });
    }
    /// Show the widget for this camera, or hide it when isShown is false.
    void SetCamera(const gameplay::camera::CameraSample& sample, bool isShown)
    {
        mSample = sample;
        setVisible(isShown);
        place();
        update();
    }
    /// Quiet hover halo on this axis handle, or none when hasHover is false.
    void SetHoveredView(bool hasHover, EditorAxisView view)
    {
        if (hasHover == mHasHover && view == mHoveredView)
        {
            return;
        }
        mHasHover = hasHover;
        mHoveredView = view;
        update();
    }
    void paint(QPainter* painter) override
    {
        mPainter.Paint(*painter,
                       BuildOrientationLayout(mSample, QRectF(QPointF(0, 0), size())),
                       mSample,
                       mHasHover == true ? &mHoveredView : nullptr);
    }

private:
    void place()
    {
        setPosition(GetOrientationWidgetRect(parentItem()->width()).topLeft());
    }
    gameplay::camera::CameraSample mSample;
    OrientationWidgetPainter mPainter;
    EditorAxisView mHoveredView = EditorAxisView::Front;
    bool mHasHover = false;
};
class FrameCanvas final : public QWidget
{
public:
    FrameCanvas(QWidget* parent, const QString& name) : QWidget(parent)
    {
        setObjectName(name);
        setAttribute(Qt::WA_OpaquePaintEvent);
        // The owning PreviewViewport keeps handling orbit, pan, zoom and framing.
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    void SetInteraction(ViewportObjectInteraction& inoutInteraction)
    {
        mInteractionOrNull = &inoutInteraction;
        connect(&inoutInteraction, &ViewportObjectInteraction::Changed, this, [this]() { update(); });
    }
    void SetImage(const QImage& image)
    {
        mImage = image;
        update();
    }
    /// Overlay text painted over the frame; empty hides the statistics panel. chipText is the one-line form the panel
    /// condenses to when the frame is too small for text beside the other overlays.
    void SetStatisticsText(const QString& text, const QString& chipText, const ViewportPassBars& bars)
    {
        const bool isChanged = text != mStatisticsText || chipText != mStatisticsChipText ||
                               bars.RowCount != mStatisticsBars.RowCount ||
                               bars.IsSlowestWarning != mStatisticsBars.IsSlowestWarning;
        mStatisticsBars = bars;
        mStatisticsText = text;
        mStatisticsChipText = chipText;
        if (isChanged == true)
        {
            update();
        }
    }
    void SetDebugText(const QString& project, const QString& events)
    {
        if (mProject != project || mEvents != events)
        {
            mProject = project;
            mEvents = events;
            update();
        }
    }
    /// Live shader status takes precedence over project events.
    void SetShaderStatusText(const QString& text, bool isError)
    {
        if (text != mShaderStatusText || isError != mHasShaderError)
        {
            mShaderStatusText = text;
            mHasShaderError = isError;
            update();
        }
    }
    /// Orientation widget painted at the top-right; hidden when isShown is false.
    void SetOrientation(const gameplay::camera::CameraSample& sample, bool isShown)
    {
        mOrientationSample = sample;
        mIsOrientationShown = isShown;
        update();
    }
    /// Quiet hover halo on this axis handle, or none when hasHover is false.
    void SetOrientationHover(bool hasHover, EditorAxisView view)
    {
        if (hasHover == mHasOrientationHover && view == mOrientationHover)
        {
            return;
        }
        mHasOrientationHover = hasHover;
        mOrientationHover = view;
        update();
    }
    /// Legend key painted at the bottom-left; null hides it.
    void SetLegend(const PreviewLegend* legendOrNull)
    {
        const bool wasLegendShown = mHasLegend;
        mHasLegend = legendOrNull != nullptr;
        if (mHasLegend == true)
        {
            mLegend = *legendOrNull;
        }
        if (wasLegendShown == true || mHasLegend == true)
        {
            update();
        }
    }
    [[nodiscard]] const QImage& GetImage() const noexcept
    {
        return mImage;
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.fillRect(rect(), QColor::fromRgb(VIEWPORT_BACKGROUND));
        if (mImage.isNull() == false)
        {
            painter.setRenderHint(QPainter::SmoothPixmapTransform);
            painter.drawImage(rect(), mImage);
        }
        if (mInteractionOrNull != nullptr)
        {
            mInteractionOrNull->Paint(painter, rect());
        }
        const QString message = mShaderStatusText.isEmpty() == true ? FitDebugEvents(mEvents, QSizeF(size()))
                                                                    : FitOverlayText(mShaderStatusText, width());
        const OverlayKind messageKind = mHasShaderError == true ? OverlayKind::ErrorMessage : OverlayKind::Message;
        const ViewportOverlayLayout overlays = ComputeOverlays(QSizeF(size()),
                                                               mStatisticsText,
                                                               mStatisticsChipText,
                                                               message,
                                                               messageKind,
                                                               mHasLegend == true ? &mLegend : nullptr,
                                                               mIsOrientationShown,
                                                               mProject);
        if (overlays.StatisticsForm == ViewportStatisticsForm::Chip)
        {
            PaintStatistics(painter, mStatisticsChipText, overlays.Statistics.topLeft(), OverlayKind::Statistics);
        }
        else if (overlays.StatisticsForm == ViewportStatisticsForm::AsChosen)
        {
            PaintStatistics(painter,
                            mStatisticsText,
                            overlays.Statistics.topLeft(),
                            OverlayKind::Statistics,
                            mStatisticsBars);
        }
        PaintStatistics(painter, GetProjectDisplay(overlays, mProject), overlays.Project.topLeft());
        PaintStatistics(painter, message, overlays.Message.topLeft(), messageKind);
        if (overlays.IsOrientationShown == true)
        {
            mOrientationPainter.Paint(painter,
                                      BuildOrientationLayout(mOrientationSample, overlays.Orientation),
                                      mOrientationSample,
                                      mHasOrientationHover == true ? &mOrientationHover : nullptr);
        }
        if (overlays.Legend.isEmpty() == false)
        {
            PaintLegend(painter, mLegend, overlays.Legend.topLeft());
        }
    }

private:
    ViewportObjectInteraction* mInteractionOrNull = nullptr;
    PreviewLegend mLegend;
    bool mHasLegend = false;
    gameplay::camera::CameraSample mOrientationSample;
    OrientationWidgetPainter mOrientationPainter;
    EditorAxisView mOrientationHover = EditorAxisView::Front;
    bool mIsOrientationShown = false;
    bool mHasOrientationHover = false;
    QImage mImage;
    QString mProject;
    QString mEvents;
    QString mStatisticsText;
    QString mStatisticsChipText;
    ViewportPassBars mStatisticsBars;
    QString mShaderStatusText;
    bool mHasShaderError = false;
};
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
/// Service period for frame polling, about one 60 Hz display refresh.
constexpr int32 SERVICE_INTERVAL_MILLISECONDS = 16;
/// Time a taken frame waits for Qt Quick to draw it before the viewport delivers the update request itself, in
/// milliseconds: several 60 Hz refreshes plus a Metal drawable wait.
constexpr int32 PAINT_REDELIVERY_MILLISECONDS = 100;
/// Time a screenshot waits for the viewport to draw the frame it reads back, in milliseconds.
constexpr int32 SCREENSHOT_TIMEOUT_MILLISECONDS = 5000;
/// Reports whether this QtWayland release breaks a hidden then re-shown Vulkan subsurface.
///
/// Thanks to The Qt Company and the QtWayland contributors. Before 6.5.1:
/// - "Client: Cleanup vulkan surfaces on hide" (qtwayland d78e8c0284) is missing, so
///   QWaylandWindow::reset keeps the VkSurfaceKHR of the destroyed wl_surface. The
///   swapchain then attaches to a recycled object id and the compositor disconnects us.
/// - "QWaylandWindow: Init parent wl_surface when creating subsurface" (qtwayland
///   d06d66fad7) is missing, so a child shown before its parent gets no wl_subsurface
///   and is never exposed. QWidget shows children before their own window.
/// https://github.com/qt/qtwayland/commit/d78e8c02846a3634445a808d9845be8613bb1bfe
/// https://github.com/qt/qtwayland/commit/d06d66fad70d7c61559211b6f489b94d1c3a8a05
bool IsHiddenSubsurfaceBroken() noexcept
{
    return QGuiApplication::platformName().startsWith(QStringLiteral("wayland")) == true &&
           QLibraryInfo::version() < QVersionNumber(6, 5, 1);
}
#    endif
} // namespace
#endif
struct PreviewViewport::State final
{
    /// Admits the device and reports its status; the frame source's images live on that device.
    QPointer<RenderPreview> Preview;
    /// Produces the presented frames and owns their leases.
    QPointer<ViewportFrameSource> Source;
    PreviewViewport* Widget = nullptr;
    QVBoxLayout* Layout = nullptr;
    /// Shared frame of the presentation widgets; letterboxed by the size preset.
    ViewportFrameLayout* FrameLayoutOrNull = nullptr;
    QToolBar* ControlsOrNull = nullptr;
    QAction* ObjectToolActionOrNull = nullptr;
    /// Anchors the editing group so mode commands such as Edit Terrain sit beside the object tool
    /// rather than at the overflow end of the row.
    QAction* FrameAllActionOrNull = nullptr;
    QAction* FrameSelectionActionOrNull = nullptr;
    /// Maximize / Restore viewport; hidden unless the host offers Focus Viewport.
    QAction* FocusViewportActionOrNull = nullptr;
    /// The Rendering menu's toolbar command and the separator above Force raster in its menu; a project graph's
    /// display settings and trial features join the menu above that separator (UseProjectGraph).
    QAction* RenderingActionOrNull = nullptr;
    QAction* RenderingFallbackSeparatorOrNull = nullptr;
    /// View menu action that stores the current view as the start view; created with the controls.
    QAction* StartViewSaveActionOrNull = nullptr;
    QAction* FocusPickActionOrNull = nullptr;
    QAction* AddTerrainActionOrNull = nullptr;
    QAction* EditTerrainActionOrNull = nullptr;
    QAction* PaintFoliageActionOrNull = nullptr;
    QLabel* TerrainLabelOrNull = nullptr;
    EmptyWorldView* MessageOrNull = nullptr;
    uint64 Presented = 0;
    WorldLightingFrame PresentedWorldLighting;
    void SetPresentedLighting(const WorldLightingFrame& lighting)
    {
        const bool hasChanged = PresentedWorldLighting.BakeKey != lighting.BakeKey ||
                                PresentedWorldLighting.BakeMode != lighting.BakeMode ||
                                PresentedWorldLighting.ProbeReceiverDraws != lighting.ProbeReceiverDraws ||
                                PresentedWorldLighting.HasProbeLightingOutput != lighting.HasProbeLightingOutput;
        PresentedWorldLighting = lighting;
        if (hasChanged == true)
        {
            Q_EMIT Widget->ProbePresentationChanged();
        }
    }
    /// Count an image handed to Qt and report it at the observation point ImagePresented documents.
    void NotePresentedImage(const WorldLightingFrame& lighting = {})
    {
        SetPresentedLighting(lighting);
        ++Presented;
        Q_EMIT Widget->ImagePresented(time::NowTicks());
    }
    /// Statistics overlay text currently shown (full p95/max wording); empty while the overlay is off.
    QString StatisticsText;
    /// Compact mean-times grid painted on the overlay; the full text stays in StatisticsText.
    QString StatisticsCompactText;
    /// One-line readout for the collapsed statistics chip.
    QString StatisticsSummary;
    /// Bars behind the pass rows that end the compact statistics grid; empty when it has none.
    ViewportPassBars StatisticsBars;
    /// Browser statistics and status above the frame, where the DOM canvas leaves Qt text visible.
    QLabel* StatisticsLabelOrNull = nullptr;
    /// Live shader status shown below the statistics; empty while there is nothing to report.
    QString ShaderStatusText;
    bool HasShaderError = false;
    QString PowerPickText;
    QByteArray PowerPickWorldIdentity;
    PowerPickTarget PickTarget = PowerPickTarget::Receiver;
    bool IsAutomatic = true;
    bool CanShowEditFrames = true;
    bool IsShowingHostedFrames = false;
    [[nodiscard]] LUDUS_INLINE bool CanShowSourceFrames() const noexcept
    {
        return IsShowingHostedFrames == true || CanShowEditFrames == true;
    }
    /// Destination of the screenshot being read back; empty asks with a dialog.
    QString ScreenshotRequestPath;
    /// File the last screenshot was written to.
    QString ScreenshotPath;
    /// Why the last started screenshot failed.
    QString ScreenshotError;
    bool IsTakingScreenshot = false;
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    /// Reference capture window of this viewport, created on first use and owned by the widget.
    QPointer<ReferenceCaptureWindow> ReferenceWindow;
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    QPointer<WorldWorkspace> World;
    QPointer<QDialog> VirtualCamera;
#    endif
#endif
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    BrowserViewport* BrowserOrNull = nullptr;
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // Thanks to The Qt Company: QQuickWindow frame stages and Native Interfaces
    // define wrapping and submission order. We use its basic owner-thread loop,
    // and seal foreign reads afterFrameEnd, never afterRendering (still recording).
    // https://doc.qt.io/qt-6/qquickwindow.html#afterFrameEnd
    // https://doc.qt.io/qt-6/qnativeinterface-qsgmetaltexture.html
    // https://doc.qt.io/qt-6/qnativeinterface-qsgvulkantexture.html
    struct Frame final
    {
        /// The source's read of this slot's image; the source decides how it is opened and closed.
        ViewportFrameRead Read{};
        ViewportTraceIdentity TraceIdentity;
        WorldLightingFrame WorldLighting;
        GraphFrameOrigin GraphOrigin;
        uint64 FrameBeginTicks = 0;
        uint64 ImageReadyTicks = 0;
        QSGTexture* Wrapper = nullptr;
        bool HasLease = false;
        bool IsRetiring = false;
        /// Became the shown frame in this Qt frame; afterFrameEnd reports its presentation.
        bool IsPresentationDue = false;
    };
    class ImageItem final : public QQuickItem
    {
    public:
        explicit ImageItem(State& inoutState, QQuickItem* parent) : QQuickItem(parent), mState(inoutState)
        {
            setFlag(ItemHasContents);
        }

    protected:
        QSGNode* updatePaintNode(QSGNode* oldNodeOrNull, UpdatePaintNodeData*) override
        {
            LUDUS_REQUIRE(QThread::currentThread() == mState.Widget->thread());
            // Qt Quick is drawing: the request to draw a taken frame has been answered.
            mState.PendingPaint.invalidate();
            QSGSimpleTextureNode* node = static_cast<QSGSimpleTextureNode*>(oldNodeOrNull);
            if (mState.ProjectGraph.isNull() == false && mState.Source == &mState.ProjectGraph->GetDisplayFrames() &&
                mState.ProjectGraph->HasGpuFrame() == false && mState.ProjectGraph->GetImage().isNull() == false)
            {
                QSGTexture* wrapperOrNull = window()->createTextureFromImage(mState.ProjectGraph->GetImage());
                if (wrapperOrNull == nullptr)
                {
                    return node;
                }
                if (node == nullptr)
                {
                    node = new QSGSimpleTextureNode;
                    node->setOwnsTexture(false);
                }
                if (mState.Pending >= 0)
                {
                    mState.Frames[mState.Pending].IsRetiring = true;
                    mState.Pending = -1;
                }
                if (mState.Active >= 0)
                {
                    Frame& previous = mState.Frames[mState.Active];
                    previous.IsRetiring = true;
                    delete previous.Wrapper;
                    previous.Wrapper = nullptr;
                    mState.Active = -1;
                }
                delete mState.CpuWrapperOrNull;
                mState.CpuWrapperOrNull = wrapperOrNull;
                node->setTexture(wrapperOrNull);
                const QSizeF size =
                    QSizeF(mState.ProjectGraph->GetImage().size()).scaled(boundingRect().size(), Qt::KeepAspectRatio);
                node->setRect(QRectF(QPointF((width() - size.width()) / 2, (height() - size.height()) / 2), size));
                mState.PresentedCpuImageKey = mState.ProjectGraph->GetImage().cacheKey();
                mState.GraphStatusOrNull->SetPresentedFrame(mState.ProjectGraph->GetImageOrigin());
                mState.NotePresentedImage(mState.ProjectGraph->GetPublishedLighting());
                return node;
            }
            if (mState.Pending >= 0)
            {
                Frame& next = mState.Frames[mState.Pending];
                if (mState.isCurrentWorldLighting(next.WorldLighting) == false)
                {
                    // Keep the active texture when an edit overtakes a leased replacement before paint.
                    next.IsRetiring = true;
                    mState.Pending = -1;
                    return node;
                }
                next.Wrapper = mState.Device->WrapTexture(*window(), next.Read.Image);
                if (next.Wrapper == nullptr)
                {
                    mState.MessageOrNull->ShowProblem(
                        QStringLiteral("Qt cannot import this GPU texture. Editing remains available."));
                    next.IsRetiring = true;
                    mState.Pending = -1;
                    return node;
                }
                next.Wrapper->setFiltering(QSGTexture::Linear);
                if (node == nullptr)
                {
                    node = new QSGSimpleTextureNode;
                    node->setOwnsTexture(false);
                }
                if (mState.Active >= 0)
                {
                    Frame& previous = mState.Frames[mState.Active];
                    previous.IsRetiring = true;
                    delete previous.Wrapper;
                    previous.Wrapper = nullptr;
                }
                mState.Active = mState.Pending;
                mState.Pending = -1;
                next.IsPresentationDue = true;
                delete mState.CpuWrapperOrNull;
                mState.CpuWrapperOrNull = nullptr;
                node->setTexture(next.Wrapper);
                if (mState.ProjectGraph.isNull() == false && mState.Source == &mState.ProjectGraph->GetDisplayFrames())
                {
                    mState.GraphStatusOrNull->SetPresentedFrame(next.GraphOrigin);
                    mState.PaintTrace.Queue(next.TraceIdentity, next.FrameBeginTicks, next.ImageReadyTicks);
                    mState.PaintTrace.BeginPaint();
                }
                mState.NotePresentedImage(next.WorldLighting);
            }
            if (node != nullptr)
            {
                node->setRect(mState.getActiveFrameRectangle());
            }
            return node;
        }

    private:
        State& mState;
    };
    /// Item rectangle the active GPU frame is drawn into: the whole item, or a project graph frame
    /// letterboxed at its own aspect.
    [[nodiscard]] QRectF getActiveFrameRectangle() const
    {
        const QRectF bounds = Item->boundingRect();
        if (ProjectGraph.isNull() == true || Source != &ProjectGraph->GetDisplayFrames() || Active < 0)
        {
            return bounds;
        }
        const rhi::NativeTextureInfo& image = Frames[Active].Read.Image;
        const QSizeF size = QSizeF(image.Width, image.Height).scaled(bounds.size(), Qt::KeepAspectRatio);
        return QRectF(QPointF((bounds.width() - size.width()) / 2, (bounds.height() - size.height()) / 2), size);
    }
    QQuickItem* ObjectOverlayOrNull = nullptr;
    QQuickWindow* Window = nullptr;
    /// Schedules a Qt frame for an armed compositor capture; one per window.
    QMetaObject::Connection CompositorFrameRequest;
    StatisticsItem* StatisticsOrNull = nullptr;
    StatisticsItem* ShaderStatusOrNull = nullptr;
    StatisticsItem* ProjectOrNull = nullptr;
    LegendItem* LegendOrNull = nullptr;
    OrientationItem* OrientationOrNull = nullptr;
    EditorAxisView OrientationHover = EditorAxisView::Front;
    bool HasOrientationHover = false;
    /// Where each overlay sits and which form the statistics take, from the last applyOverlays. Every hit test and
    /// the popup placement read this so that what answers a click is what is drawn.
    ViewportOverlayLayout OverlayLayout;
    /// Debug-view key shown over the frame, valid while HasLegend is true.
    PreviewLegend Legend;
    bool HasLegend = false;
    /// Whether the orientation widget was allowed (not playing, no message) when OverlayLayout was computed.
    bool IsOrientationAllowed = false;
    /// Live shader rebuilds of this viewport's preview; null where unsupported.
    PreviewShaderReload* ShaderReloadOrNull = nullptr;
    QWidget* Container = nullptr;
    FrameCanvas* CanvasOrNull = nullptr;
    RenderingWorkspaceStatus* GraphStatusOrNull = nullptr;
    WorldGraphView* GraphViewOrNull = nullptr;
    QPointer<RenderGraphPreview> ProjectGraph;
    /// Renderer that owns ProjectGraph and the toolbar's configuration choice.
    QPointer<RendererWorkspace> ProjectWorkspace;
    ViewportPaintTrace PaintTrace;
    QSGTexture* CpuWrapperOrNull = nullptr;
    int64 PresentedCpuImageKey = 0;
    OffscreenFrameReader Reader;
    renderer::ViewportFrame ReadLease{};
    WorldLightingFrame ReadWorldLighting;
    bool HasReadLease = false;
    ImageItem* Item = nullptr;
    UniquePtr<QtViewportDevice> Device;
    rhi::NativeDeviceLease DeviceLease{};
    rhi::NativeDeviceInfo DeviceInfo{};
    Frame Frames[2]{};
    int32 Active = -1;
    int32 Pending = -1;
    uint32 SourcePins = 0;
    bool HasDeviceLease = false;
    bool IsDestroyingWindow = false;
    bool IsRecording = false;
    /// Destroy the native window on hide and recreate it under a mapped parent (QtWayland < 6.5.1).
    bool ShouldRecreateHiddenSurface = false;
    /// The window was shown before its parent had a surface; recreate it once the parent is visible.
    bool IsSurfaceRecreationPending = false;
    QTimer Service;
    /// Runs from the request to draw a taken frame (Pending, or a graph CPU image) until Qt Quick draws it.
    QElapsedTimer PendingPaint;
    /// Retry only while a submitted Qt sampling read is awaiting its GPU completion marker.
    QTimer RetirementRetry;
    /// Qt Quick read-back of the presented GPU frame for a pending screenshot; null otherwise.
    QSharedPointer<QQuickItemGrabResult> ScreenshotGrab;
    /// Render size and frame crop of ScreenshotGrab.
    ViewportScreenshotGrab ScreenshotGeometry;
    /// Ends a read-back the viewport never draws, for example while it is hidden.
    QTimer ScreenshotTimeout;
    static bool Retain(void* context) noexcept
    {
        State& state = *static_cast<State*>(context);
        if (state.Window == nullptr || state.IsDestroyingWindow == true)
        {
            return false;
        }
        ++state.SourcePins;
        return true;
    }
    static void Release(void* context) noexcept
    {
        State& state = *static_cast<State*>(context);
        LUDUS_REQUIRE(state.SourcePins > 0);
        --state.SourcePins;
    }

private:
    void applyStatistics()
    {
        applyOverlays();
    }
    /// Show the key of a debug view's ramp over the frame, or hide it for the other modes.
    void applyLegend(PreviewShading shading)
    {
        HasLegend = TryGetPreviewLegend(shading, Legend);
        if (CanvasOrNull != nullptr)
        {
            CanvasOrNull->SetLegend(HasLegend == true ? &Legend : nullptr);
        }
        applyOverlays();
    }
    /// Place the statistics, message, legend and orientation widget together for the current viewport size, and give
    /// each item its place and form: the statistics condense to their one-line chip, or hide, instead of overlapping
    /// another overlay. Call whenever any overlay's content or the viewport size changes.
    void applyOverlays()
    {
        QSizeF viewportSize;
        if (Window != nullptr)
        {
            viewportSize = QSizeF(Window->size());
        }
        else if (CanvasOrNull != nullptr)
        {
            viewportSize = QSizeF(CanvasOrNull->size());
        }
        const bool isPickingPowerInput = PowerPickText.isEmpty() == false;
        const QString& text = isPickingPowerInput == true ? PowerPickText : ShaderStatusText;
        const bool isError = isPickingPowerInput == false && HasShaderError == true;
        const OverlayKind messageKind = isError == true ? OverlayKind::ErrorMessage : OverlayKind::Message;
        const QString display = MakeStatisticsOverlayText(StatisticsCompactText, StatisticsSummary);
        const QString chip = MakeCollapsedStatisticsOverlayText(StatisticsCompactText, StatisticsSummary);
        const QString project = Widget == nullptr ? QString() : Widget->GetDebugText().GetProject();
        const QString events = Widget == nullptr ? QString() : Widget->GetDebugText().GetEvents();
        const QString message =
            text.isEmpty() == true ? FitDebugEvents(events, viewportSize) : FitOverlayText(text, viewportSize.width());
        IsOrientationAllowed = Widget != nullptr && Widget->IsOrientationWidgetAllowed() == true;
        OverlayLayout = ComputeOverlays(viewportSize,
                                        display,
                                        chip,
                                        message,
                                        messageKind,
                                        HasLegend == true ? &Legend : nullptr,
                                        IsOrientationAllowed,
                                        project);
        if (ProjectOrNull != nullptr)
        {
            ProjectOrNull->SetText(GetProjectDisplay(OverlayLayout, project));
            ProjectOrNull->setPosition(OverlayLayout.Project.topLeft());
        }
        if (StatisticsOrNull != nullptr)
        {
            switch (OverlayLayout.StatisticsForm)
            {
                case ViewportStatisticsForm::AsChosen:
                    StatisticsOrNull->SetText(display, OverlayKind::Statistics, StatisticsBars);
                    break;
                case ViewportStatisticsForm::Chip:
                    StatisticsOrNull->SetText(chip, OverlayKind::Statistics, ViewportPassBars{});
                    break;
                case ViewportStatisticsForm::Hidden:
                    StatisticsOrNull->SetText(QString(), OverlayKind::Statistics, ViewportPassBars{});
                    break;
            }
        }
        if (ShaderStatusOrNull != nullptr)
        {
            ShaderStatusOrNull->SetReservedHeight(GetLegendReservedHeight(HasLegend == true ? &Legend : nullptr));
            ShaderStatusOrNull->SetText(message, messageKind);
        }
        if (LegendOrNull != nullptr)
        {
            LegendOrNull->SetLegend(OverlayLayout.Legend.isEmpty() == false ? &Legend : nullptr);
        }
        if (CanvasOrNull != nullptr)
        {
            CanvasOrNull->SetStatisticsText(display, chip, StatisticsBars);
            CanvasOrNull->SetShaderStatusText(text, isError);
            CanvasOrNull->SetDebugText(project, events);
        }
        applyOrientationItems();
    }
    /// Show the axis widget for the current camera while a frame is on screen and the game is not playing.
    void applyOrientation()
    {
        if (Widget == nullptr || Preview == nullptr)
        {
            return;
        }
        if (Widget->IsOrientationWidgetAllowed() != IsOrientationAllowed)
        {
            // The gizmo may now collide with, or be freed from, another overlay: place them all again.
            applyOverlays();
            return;
        }
        applyOrientationItems();
    }
    /// Give the orientation items the camera and whether the layout leaves room for them.
    void applyOrientationItems()
    {
        if (Widget == nullptr || Preview == nullptr)
        {
            return;
        }
        const bool isShown = Widget->IsOrientationWidgetShown();
        const gameplay::camera::CameraSample& sample = Preview->GetVisibleCameraSample();
        if (isShown == false)
        {
            HasOrientationHover = false;
        }
        if (OrientationOrNull != nullptr)
        {
            OrientationOrNull->SetCamera(sample, isShown);
            OrientationOrNull->SetHoveredView(HasOrientationHover, OrientationHover);
        }
        if (CanvasOrNull != nullptr)
        {
            CanvasOrNull->SetOrientation(sample, isShown);
            CanvasOrNull->SetOrientationHover(HasOrientationHover, OrientationHover);
        }
    }
    void createItem()
    {
        Item = new ImageItem(*this, Window->contentItem());
        Item->setSize(QSizeF(Window->size()));
        // Changing frame sources can recreate this item after the gizmo overlay already exists.
        if (ObjectOverlayOrNull != nullptr)
        {
            Item->stackBefore(ObjectOverlayOrNull);
        }
    }
    void createCanvas()
    {
        if (GraphViewOrNull != nullptr)
        {
            ProjectGraph->SetDirectPresentation(false);
            Widget->SetFrameSource(Preview.data());
            if (Preview->AdmitOffscreenDevice() == true)
            {
                // A built-in view (debug view, inspection or an empty World) keeps the graph image hidden.
                GraphViewOrNull->setVisible(Widget->isShowingBuiltInView() == false);
                MessageOrNull->hide();
            }
            else
            {
                MessageOrNull->ShowProblem(Preview->Status());
                MessageOrNull->show();
            }
            return;
        }
        CanvasOrNull = new FrameCanvas(Widget, QStringLiteral("LudusOffscreenViewport"));
        CanvasOrNull->SetInteraction(Widget->GetObjectInteraction());
        CanvasOrNull->SetStatisticsText(MakeStatisticsOverlayText(StatisticsCompactText, StatisticsSummary),
                                        MakeCollapsedStatisticsOverlayText(StatisticsCompactText, StatisticsSummary),
                                        StatisticsBars);
        CanvasOrNull->SetShaderStatusText(ShaderStatusText, HasShaderError);
        applyLegend(Preview->GetShading());
        FrameLayoutOrNull->addWidget(CanvasOrNull);
        MessageOrNull->hide();
        applyOrientation();
        CanvasOrNull->show();
        if (Preview->AdmitOffscreenDevice() == false)
        {
            const QString status = Preview->Status();
            Preview->Stop();
            delete CanvasOrNull;
            CanvasOrNull = nullptr;
            MessageOrNull->ShowProblem(status);
            MessageOrNull->show();
            return;
        }
        static_cast<PreviewViewport*>(Widget)->resizeSurface();
        Service.start(SERVICE_INTERVAL_MILLISECONDS);
    }
    void releaseReadLease() noexcept
    {
        Reader.Cancel();
        if (HasReadLease == true)
        {
            Source->ReleaseFrame(ReadLease);
            ReadLease = {};
            HasReadLease = false;
        }
    }
    [[nodiscard]] WorldLightingFrame getPendingWorldLighting() const
    {
        return Preview.isNull() == false && Source == Preview.data() ? Preview->GetPendingWorldLightingFrame()
                                                                     : WorldLightingFrame{};
    }

    [[nodiscard]] bool isCurrentWorldLighting(const WorldLightingFrame& lighting) const noexcept
    {
        return lighting.WorldRevision == 0 ||
               (Preview.isNull() == false && lighting.WorldRevision == Preview->GetWorldRevision());
    }

    // Two display images alternate: the renderer draws into one while this reads the other back.
    void serviceCanvas()
    {
        if (Reader.IsBusy() == true)
        {
            const OffscreenReadStatus status = Reader.Poll();
            if (status == OffscreenReadStatus::Complete)
            {
                const QImage image = Reader.TakeImage();
                releaseReadLease();
                if (isCurrentWorldLighting(ReadWorldLighting) == true)
                {
                    CanvasOrNull->SetImage(image);
                    NotePresentedImage(ReadWorldLighting);
                }
            }
            else if (status == OffscreenReadStatus::Failed)
            {
                releaseReadLease();
                MessageOrNull->ShowProblem(
                    QStringLiteral("Offscreen viewport copy failed. Editing remains available."));
                MessageOrNull->show();
            }
            return;
        }
        if (CanShowEditFrames == false || Source->HasPendingFrame() == false)
        {
            return;
        }
        ReadWorldLighting = getPendingWorldLighting();
        renderer::ViewportImage image;
        if (Source->TakeFrame(ReadLease, image) == false)
        {
            return;
        }
        HasReadLease = true;
        if (Reader.Begin(Preview->GetDevice(), image.Texture, image.Width, image.Height) == false)
        {
            releaseReadLease();
            MessageOrNull->ShowProblem(
                QStringLiteral("Offscreen viewport copy is unavailable. Editing remains available."));
            MessageOrNull->show();
            return;
        }
        static_cast<void>(Reader.Poll());
    }
    void createWindow()
    {
        if (GraphViewOrNull != nullptr && PreviewViewport::GetPresentation() != ViewportPresentation::SharedDevice)
        {
            if (Preview->HasDevice() == false && Preview->AdmitOffscreenDevice() == false)
            {
                MessageOrNull->ShowProblem(Preview->Status());
                MessageOrNull->show();
            }
            else
            {
                MessageOrNull->hide();
                GraphViewOrNull->setVisible(Widget->isShowingBuiltInView() == false);
            }
            return;
        }
        if (Window != nullptr || CanvasOrNull != nullptr || Preview.isNull() == true)
        {
            return;
        }
        const ViewportPresentation presentation = PreviewViewport::GetPresentation();
        if (ProjectGraph.isNull() == false)
        {
            ProjectGraph->SetDirectPresentation(presentation == ViewportPresentation::SharedDevice);
            GraphViewOrNull->hide();
        }
        if (presentation == ViewportPresentation::OffscreenReadback)
        {
            createCanvas();
            return;
        }
        if (presentation != ViewportPresentation::SharedDevice)
        {
            Preview->Stop();
            MessageOrNull->ShowProblem(
                QStringLiteral("Open the editor on a Windows, macOS, X11 or Wayland desktop to use the GPU viewport."));
            return;
        }
        // Basic rendering keeps all RHI calls and native queue submissions on
        // the GUI/device owner. The editor has no other Qt Quick render loop.
        qputenv("QSG_RENDER_LOOP", QByteArrayLiteral("basic"));
#    if defined(Q_OS_MACOS)
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Metal);
#    elif defined(Q_OS_WIN)
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Direct3D12);
#    else
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
#    endif
        Window = new QQuickWindow;
        Window->setObjectName(QStringLiteral("LudusGpuViewport"));
        Window->installEventFilter(Widget);
        Window->setPersistentGraphics(true);
        Window->setPersistentSceneGraph(true);
        Window->setColor(QColor::fromRgb(VIEWPORT_BACKGROUND));
        Device.Reset(new (std::nothrow) QtViewportDevice);
        if (Device.Get() == nullptr || Device->PrepareWindow(*Window) == false)
        {
            destroyWindow();
#    if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
            Preview->Stop();
            MessageOrNull->ShowProblem(QStringLiteral("Qt GPU initialization failed. Editing remains available."));
#    else
            // No adapter can present to this window with a shareable device; keep an
            // interactive view through the engine-owned offscreen device instead.
            createCanvas();
#    endif
            return;
        }
        // An armed compositor capture needs a Qt frame even while nothing else changes.
        QObject::disconnect(CompositorFrameRequest);
        CompositorFrameRequest =
            QObject::connect(Preview.data(), &RenderPreview::CompositorFrameRequested, Widget, [this]() {
                if (Window != nullptr)
                {
                    Window->update();
                }
            });
        QObject::connect(
            Window,
            &QQuickWindow::sceneGraphInitialized,
            Widget,
            [this]() {
                LUDUS_REQUIRE(QThread::currentThread() == Widget->thread());
                rhi::NativeDeviceDescription description;
                if (Device->GetDescription(*Window, description) == false)
                {
                    MessageOrNull->ShowProblem(
                        QStringLiteral("Qt Quick did not adopt the shared GPU device. Editing remains "
                                       "available."));
                    QTimer::singleShot(0, Widget, [this]() { Preview->Stop(); });
                    return;
                }
                description.Lifetime = { .Context = this, .Retain = Retain, .Release = Release };
                if (Preview->AdmitDevice(description) == false)
                {
                    QTimer::singleShot(0, Widget, [this]() { Preview->Stop(); });
                    return;
                }
                HasDeviceLease = Preview->PinDevice(DeviceLease) == rhi::RasterStatus::Ready;
                if (HasDeviceLease == false ||
                    rhi::GetNativeDeviceInfo(DeviceLease, DeviceInfo) != rhi::RasterStatus::Ready ||
                    Device->IsCompatible(*Window, DeviceInfo.Identity) == false)
                {
                    QTimer::singleShot(0, Widget, [this]() { Preview->Stop(); });
                    return;
                }
                // Qt's compositor now renders on the preview's device, so it can be captured (G4).
                Preview->SetCompositorAttached(true);
            },
            Qt::DirectConnection);
        QObject::connect(
            Window,
            &QQuickWindow::beforeFrameBegin,
            Widget,
            [this]() {
                IsRecording = true;
                // Before Qt creates the frame's command buffers, so a compositor capture covers them.
                if (Preview.isNull() == false)
                {
                    Preview->BeginCompositorFrame();
                }
            },
            Qt::DirectConnection);
        QObject::connect(
            Window,
            &QQuickWindow::afterFrameEnd,
            Widget,
            [this]() {
                IsRecording = false;
                // Qt has committed the frame's command buffers.
                if (Preview.isNull() == false)
                {
                    Preview->EndCompositorFrame(true);
                }
                PaintTrace.EndPaint();
                reportPresentation();
                releaseRetired();
            },
            Qt::DirectConnection);
        QObject::connect(
            Window,
            &QQuickWindow::sceneGraphInvalidated,
            Widget,
            [this]() {
                if (Preview.isNull() == false)
                {
                    Preview->SetCompositorAttached(false);
                }
                if (IsDestroyingWindow == false && Preview.isNull() == false)
                {
                    // The Qt source is still alive here; retire RHI before Qt destroys it.
                    IsDestroyingWindow = true;
                    Preview->Stop();
                }
            },
            Qt::DirectConnection);
        QObject::connect(Window,
                         &QQuickWindow::sceneGraphError,
                         Widget,
                         [this](QQuickWindow::SceneGraphError, const QString& error) {
                             MessageOrNull->ShowProblem(error);
                             QTimer::singleShot(0, Widget, [this]() { Preview->Stop(); });
                         });
        QObject::connect(Window, &QQuickWindow::widthChanged, Widget, [this]() {
            static_cast<PreviewViewport*>(Widget)->resizeSurface();
        });
        QObject::connect(Window, &QQuickWindow::heightChanged, Widget, [this]() {
            static_cast<PreviewViewport*>(Widget)->resizeSurface();
        });
#    if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
        QObject::connect(
            Window,
            &QQuickWindow::screenChanged,
            Widget,
            [this]() { static_cast<PreviewViewport*>(Widget)->resizeSurface(); },
            Qt::QueuedConnection);
#    endif
        createItem();
        ObjectOverlayOrNull = CreateViewportObjectOverlayItem(Widget->GetObjectInteraction(), *Window->contentItem());
        ObjectOverlayOrNull->setSize(Window->size());
        ProjectOrNull = new StatisticsItem(Window->contentItem(), QStringLiteral("viewportProjectOverlay"));
        StatisticsOrNull = new StatisticsItem(Window->contentItem(), QStringLiteral("viewportStatisticsOverlay"));
        StatisticsOrNull->SetText(MakeStatisticsOverlayText(StatisticsCompactText, StatisticsSummary),
                                  OverlayKind::Statistics,
                                  StatisticsBars);
        ShaderStatusOrNull =
            new StatisticsItem(Window->contentItem(), QStringLiteral("viewportShaderStatusOverlay"), true);
        applyShaderStatus();
        LegendOrNull = new LegendItem(Window->contentItem());
        applyLegend(Preview->GetShading());
        OrientationOrNull = new OrientationItem(Window->contentItem());
        applyOrientation();
        Container = QWidget::createWindowContainer(Window, Widget);
        Container->setFocusPolicy(Qt::NoFocus);
        Container->setAttribute(Qt::WA_TransparentForMouseEvents);
        ShouldRecreateHiddenSurface = IsHiddenSubsurfaceBroken();
        if (ShouldRecreateHiddenSurface == true)
        {
            // The filter sees Hide before the container hides the embedded window.
            Container->installEventFilter(Widget);
        }
        Container->setObjectName(QStringLiteral("viewportRenderSurface"));
        Container->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        FrameLayoutOrNull->addWidget(Container);
        MessageOrNull->hide();
        Container->show();
        // The built-in view may have changed while no window existed (a stopped preview has none),
        // so choose the presented frames now instead of keeping the previous World's graph image.
        Widget->applyEditFrameSource();
        Window->update();
        Service.start(SERVICE_INTERVAL_MILLISECONDS);
    }
    // Destroying the native window releases Qt Quick's swapchain and the VkSurfaceKHR
    // of the wl_surface QtWayland just unmapped, so the next show builds both afresh.
    // The scene graph, RHI and frame leases persist; nothing samples while hidden.
    void releaseHiddenSurface()
    {
        if (ShouldRecreateHiddenSurface == false || IsDestroyingWindow == true || Window == nullptr)
        {
            return;
        }
        LUDUS_REQUIRE(IsRecording == false);
        IsSurfaceRecreationPending = false;
        Window->destroy();
    }
    void noteWindowShown()
    {
        // A parent that is still hidden has no wl_surface to attach a subsurface to.
        const QWindow* parentOrNull = Window->parent();
        IsSurfaceRecreationPending =
            ShouldRecreateHiddenSurface == true && (parentOrNull == nullptr || parentOrNull->isVisible() == false);
    }
    void recreatePendingSurface()
    {
        if (IsSurfaceRecreationPending == false || Window == nullptr || IsDestroyingWindow == true)
        {
            return;
        }
        if (Window->isVisible() == false)
        {
            // Hidden again; its next show decides afresh.
            IsSurfaceRecreationPending = false;
            return;
        }
        const QWindow* parentOrNull = Window->parent();
        if (parentOrNull == nullptr || parentOrNull->isVisible() == false || IsRecording == true)
        {
            return;
        }
        releaseHiddenSurface();
        Window->show();
    }
    /// Report the frame this Qt frame started showing, before any release of its image.
    void reportPresentation()
    {
        if (IsRecording == true || Active < 0 || Frames[Active].IsPresentationDue == false)
        {
            return;
        }
        Frames[Active].IsPresentationDue = false;
        if (Frames[Active].HasLease == true && Source.isNull() == false)
        {
            Source->PresentFrameRead(Frames[Active].Read);
        }
    }
    void releaseRetired()
    {
        LUDUS_REQUIRE(QThread::currentThread() == Widget->thread());
        if (IsRecording == true)
        {
            // A nested event loop must not seal reads ahead of Qt's current submission.
            // afterFrameEnd retries them once that submission is actually queued.
            return;
        }
        bool hasPendingReads = false;
        for (Frame& frame : Frames)
        {
            if (frame.HasLease == false || frame.IsRetiring == false)
            {
                continue;
            }
            const rhi::RasterStatus retired = Source->EndFrameRead(frame.Read);
            if (retired == rhi::RasterStatus::Ready)
            {
                frame = {};
            }
            else if (retired == rhi::RasterStatus::Pending)
            {
                hasPendingReads = true;
            }
        }
        if (hasPendingReads == true)
        {
            if (RetirementRetry.isActive() == false)
            {
                RetirementRetry.start();
            }
        }
        else
        {
            RetirementRetry.stop();
        }
    }
    void clearFrames(bool shouldResetEditAdmission = true)
    {
        RetirementRetry.stop();
        if (shouldResetEditAdmission == true)
        {
            CanShowEditFrames = IsAutomatic;
            if (GraphViewOrNull != nullptr)
            {
                GraphViewOrNull->SetCanPresent(IsAutomatic);
            }
        }
        if (CanvasOrNull != nullptr)
        {
            releaseReadLease();
            return;
        }
        bool hasFrames = CpuWrapperOrNull != nullptr;
        for (const Frame& frame : Frames)
        {
            hasFrames = hasFrames || frame.HasLease;
        }
        if (hasFrames == false)
        {
            return;
        }
        LUDUS_REQUIRE(IsRecording == false);
        // Detach the complete item from the scene graph before freeing wrappers.
        // Its obsolete node owns no texture and cannot record further sampling.
        delete Item;
        Item = nullptr;
        SetPresentedLighting({});
        delete CpuWrapperOrNull;
        CpuWrapperOrNull = nullptr;
        PresentedCpuImageKey = 0;
        if (GraphStatusOrNull != nullptr)
        {
            GraphStatusOrNull->SetPresentedFrame({});
        }
        PaintTrace.Cancel();
        Active = Pending = -1;
        PendingPaint.invalidate();
        for (Frame& frame : Frames)
        {
            delete frame.Wrapper;
            frame.Wrapper = nullptr;
            if (frame.HasLease == true)
            {
                Source->DrainFrameRead(frame.Read);
                frame = {};
            }
        }
        if (Window != nullptr && IsDestroyingWindow == false)
        {
            createItem();
        }
    }
    void destroyWindow()
    {
        if (Preview.isNull() == false)
        {
            Preview->SetCompositorAttached(false);
        }
        QObject::disconnect(CompositorFrameRequest);
        RetirementRetry.stop();
        Service.stop();
        PendingPaint.invalidate();
        if (ScreenshotGrab.isNull() == false)
        {
            ScreenshotGrab.reset();
            ScreenshotTimeout.stop();
            IsTakingScreenshot = false;
            ScreenshotError = QStringLiteral("The viewport stopped before its frame was read back.");
        }
        IsDestroyingWindow = true;
        // Source pins must already have been released by RHI shutdown. The
        // device lease keeps the Qt source handshake until the final release.
        if (HasDeviceLease == true)
        {
            static_cast<void>(rhi::ReleaseNativeDevice(DeviceLease));
            HasDeviceLease = false;
        }
        LUDUS_REQUIRE(SourcePins == 0);
        if (CanvasOrNull != nullptr)
        {
            LUDUS_REQUIRE(HasReadLease == false);
            delete CanvasOrNull;
            CanvasOrNull = nullptr;
        }
        if (Container != nullptr)
        {
            ObjectOverlayOrNull = nullptr;
            delete Container;
            Container = nullptr;
        }
        else
        {
            delete Window;
        }
        if (Window != nullptr && Item != nullptr)
        {
            // The container owns and destroys Window and its content items.
            Item = nullptr;
        }
        StatisticsOrNull = nullptr;
        ProjectOrNull = nullptr;
        ShaderStatusOrNull = nullptr;
        LegendOrNull = nullptr;
        OrientationOrNull = nullptr;
        Window = nullptr;
        Device.Reset();
        IsDestroyingWindow = false;
        MessageOrNull->show();
    }
    /// Ask Qt Quick to draw the image item, and time the request until it does (PendingPaint).
    void requestPaint()
    {
        if (PendingPaint.isValid() == false)
        {
            PendingPaint.start();
        }
        Item->update();
        Window->update();
    }
    /// Keep asking Qt Quick to draw a taken frame until it does. Qt coalesces update requests per window, and a
    /// request can be answered without a draw (a frame Qt skips when it cannot begin a Metal frame) or never be
    /// delivered (a lost display-link wakeup). Nothing else redraws an idle viewport, so one dropped request used
    /// to leave a taken frame unpainted with the GPU and CPU idle (issue #2445). Each service repeats the request;
    /// past PAINT_REDELIVERY_MILLISECONDS the viewport delivers the update request itself, as the platform does.
    /// The retained Active frame stays on screen throughout.
    void servicePendingPaint()
    {
        if (PendingPaint.isValid() == false || Window == nullptr || Item == nullptr || IsRecording == true ||
            IsDestroyingWindow == true)
        {
            return;
        }
        // Qt draws a newly exposed window itself; a hidden one has nothing to show.
        if (Window->isExposed() == false || Widget->isVisible() == false)
        {
            return;
        }
        Item->update();
        if (PendingPaint.elapsed() < PAINT_REDELIVERY_MILLISECONDS)
        {
            Window->update();
            return;
        }
        PendingPaint.restart();
        QEvent request(QEvent::UpdateRequest);
        static_cast<void>(QCoreApplication::sendEvent(Window, &request));
    }
    void showFrame()
    {
        if (CanvasOrNull != nullptr && Preview.isNull() == false && Source.isNull() == false)
        {
            serviceCanvas();
            return;
        }
        if (ProjectGraph.isNull() == false && Source == &ProjectGraph->GetDisplayFrames() &&
            ProjectGraph->HasGpuFrame() == false && Window != nullptr && Item != nullptr &&
            ProjectGraph->GetImage().isNull() == false && ProjectGraph->GetImage().cacheKey() != PresentedCpuImageKey &&
            Widget->isVisible() == true)
        {
            requestPaint();
            return;
        }
        if (Preview.isNull() == true || Source.isNull() == true || Window == nullptr || Pending >= 0 ||
            Source->HasPendingFrame() == false)
        {
            return;
        }
        if (ProjectGraph.isNull() == false && Source == &ProjectGraph->GetDisplayFrames() &&
            (Widget->isVisible() == false ||
             (Active >= 0 && Frames[Active].Read.Token == ProjectGraph->GetDisplayFrames().GetLatestSerial())))
        {
            return;
        }
        for (int32 i = 0; i < 2; ++i)
        {
            Frame& frame = Frames[i];
            if (frame.HasLease == true)
            {
                continue;
            }
            frame.WorldLighting = getPendingWorldLighting();
            const rhi::RasterStatus acquired = Source->TakeFrameRead(DeviceLease, DeviceInfo.Identity, frame.Read);
            if (acquired == rhi::RasterStatus::NotReady)
            {
                return;
            }
            if (acquired != rhi::RasterStatus::Ready)
            {
                MessageOrNull->ShowProblem(QStringLiteral("GPU texture sharing failed. Editing remains available."));
                return;
            }
            frame.HasLease = true;
            if (ProjectGraph.isNull() == false && Source == &ProjectGraph->GetDisplayFrames())
            {
                // Capture at acquisition. The producer may publish a newer image before Qt takes this lease.
                frame.GraphOrigin = ProjectGraph->GetPublishedOrigin();
                frame.WorldLighting = frame.Read.Lighting;
                const ViewportFrameTrace& trace = ProjectGraph->GetFrameTrace();
                frame.TraceIdentity = trace.GetPublishedIdentity();
                frame.FrameBeginTicks = trace.GetPublishedBeginTicks();
                frame.ImageReadyTicks = trace.GetPublishedReadyTicks();
            }
            Pending = i;
            requestPaint();
            return;
        }
    }
#endif
    friend class PreviewViewport;

private:
    void applyShaderStatus()
    {
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        applyOverlays();
#elif defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        if (StatisticsLabelOrNull == nullptr)
        {
            return;
        }
        QString text = StatisticsText;
        if (ShaderStatusText.isEmpty() == false)
        {
            if (text.isEmpty() == false)
            {
                text += QLatin1Char('\n');
            }
            text += ShaderStatusText;
        }
        StatisticsLabelOrNull->setText(text);
        StatisticsLabelOrNull->setVisible(text.isEmpty() == false);
#endif
    }
};
namespace
{
/// Menu size to place: its hint, or its current size before it has a hint.
QSize GetOverflowMenuSize(const QMenu& menu)
{
    const QSize size = menu.sizeHint();
    return size.width() < 1 ? menu.size() : size;
}
/// Keep a menu opening at position inside bounds, shortening it when it does not fit below, then show it there.
void MoveOverflowMenuInsideBounds(QMenu& inoutMenu, const QRect& bounds, QPoint position, QSize size)
{
    QRect proposed(position, size);
    if (proposed.right() > bounds.right())
    {
        position.setX(bounds.right() - size.width() + 1);
    }
    if (position.x() < bounds.left())
    {
        position.setX(bounds.left());
    }
    proposed = QRect(position, size);
    if (proposed.bottom() > bounds.bottom())
    {
        const int available = bounds.bottom() - position.y() + 1;
        if (available > 0 && available < size.height())
        {
            inoutMenu.setMaximumHeight(available);
            size.setHeight(available);
        }
        else
        {
            position.setY(std::max(bounds.top(), bounds.bottom() - size.height() + 1));
        }
    }
    else
    {
        inoutMenu.setMaximumHeight(QWIDGETSIZE_MAX);
    }
    if (position.y() < bounds.top())
    {
        position.setY(bounds.top());
    }
    inoutMenu.move(position);
}
} // namespace
void PlaceViewportOverflowMenu(QMenu& inoutMenu,
                               const QWidget& viewport,
                               const QRect& overflowButtonGlobal,
                               const QRect& gizmoGlobal)
{
    const QRect bounds(viewport.mapToGlobal(QPoint()), viewport.size());
    const QSize size = GetOverflowMenuSize(inoutMenu);
    // Below the chevron, right-aligned so the menu opens leftward into the viewport.
    QPoint position(overflowButtonGlobal.right() - size.width() + 1, overflowButtonGlobal.bottom() + 1);
    if (gizmoGlobal.isValid() == true && QRect(position, size).intersects(gizmoGlobal) == true)
    {
        position.setX(gizmoGlobal.left() - size.width());
        if (position.x() < bounds.left())
        {
            // No room beside the gizmo: sit below it, still inside the viewport.
            position.setX(std::max(bounds.left(), bounds.right() - size.width() + 1));
            position.setY(gizmoGlobal.bottom() + 1);
        }
    }
    MoveOverflowMenuInsideBounds(inoutMenu, bounds, position, size);
}
void PlaceViewportOverflowMenu(QMenu& inoutMenu,
                               const QWidget& viewport,
                               const QRect& overflowButtonGlobal,
                               const QList<QRect>& obstaclesGlobal)
{
    const QRect bounds(viewport.mapToGlobal(QPoint()), viewport.size());
    const QSize size = GetOverflowMenuSize(inoutMenu);
    // Below the chevron, right-aligned so the menu opens leftward into the viewport.
    const QPoint preferred(std::max(bounds.left(), overflowButtonGlobal.right() - size.width() + 1),
                           overflowButtonGlobal.bottom() + 1);
    const auto isClear = [&](const QPoint& position) {
        const QRect proposed(position, size);
        return proposed.left() >= bounds.left() && proposed.right() <= bounds.right() &&
               proposed.bottom() <= bounds.bottom() &&
               std::none_of(obstaclesGlobal.begin(), obstaclesGlobal.end(), [&](const QRect& obstacle) {
                   return obstacle.isValid() == true && proposed.intersects(obstacle) == true;
               });
    };
    QPoint position = preferred;
    if (isClear(preferred) == false)
    {
        // Beside an obstacle first, then below it, and keep the first spot that no overlay covers.
        QList<QPoint> candidates;
        for (const QRect& obstacle : obstaclesGlobal)
        {
            if (obstacle.isValid() == true)
            {
                candidates.append(QPoint(obstacle.left() - size.width(), preferred.y()));
                candidates.append(QPoint(preferred.x(), obstacle.bottom() + 1));
                candidates.append(QPoint(obstacle.left() - size.width(), obstacle.bottom() + 1));
            }
        }
        for (const QPoint& candidate : candidates)
        {
            if (isClear(candidate) == true)
            {
                position = candidate;
                break;
            }
        }
    }
    MoveOverflowMenuInsideBounds(inoutMenu, bounds, position, size);
}
namespace
{
/// Keeps the toolbar overflow menu inside the viewport and clear of the axis gizmo.
class ViewportOverflowMenuGuard final : public QObject
{
public:
    ViewportOverflowMenuGuard(QToolBar& inoutToolbar, PreviewViewport& inoutViewport)
        : QObject(&inoutToolbar), mToolbar(inoutToolbar), mViewport(inoutViewport)
    {
        inoutToolbar.installEventFilter(this);
        bind();
    }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        const QEvent::Type type = event->type();
        if (watched == &mToolbar && (type == QEvent::Resize || type == QEvent::LayoutRequest || type == QEvent::Show))
        {
            bind();
        }
        if (watched == mMenuOrNull && type == QEvent::Show)
        {
            place();
        }
        return false;
    }

private:
    void bind()
    {
        QToolButton* chevronOrNull = mToolbar.findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        if (chevronOrNull == nullptr || chevronOrNull->menu() == nullptr)
        {
            return;
        }
        mChevronOrNull = chevronOrNull;
        if (mMenuOrNull != chevronOrNull->menu())
        {
            mMenuOrNull = chevronOrNull->menu();
            // Every switch shows whether it is on, labels line up whether or not an item has an icon, and a
            // hovered item says what it does: the toolbar's buttons give the same text as a tooltip.
            mMenuOrNull->setProperty(MENU_STATE_COLUMN_PROPERTY, true);
            mMenuOrNull->setToolTipsVisible(true);
            mMenuOrNull->installEventFilter(this);
            QObject::connect(mMenuOrNull, &QMenu::aboutToShow, this, [this]() {
                QTimer::singleShot(0, this, [this]() { place(); });
            });
        }
    }
    void place()
    {
        if (mMenuOrNull == nullptr || mChevronOrNull == nullptr)
        {
            return;
        }
        QList<QRect> obstacles = mViewport.GetOverlayGlobalRects();
        obstacles.append(mViewport.GetOrientationWidgetGlobalRect());
        PlaceViewportOverflowMenu(*mMenuOrNull,
                                  mViewport,
                                  QRect(mChevronOrNull->mapToGlobal(QPoint()), mChevronOrNull->size()),
                                  obstacles);
    }
    QToolBar& mToolbar;
    PreviewViewport& mViewport;
    QToolButton* mChevronOrNull = nullptr;
    QMenu* mMenuOrNull = nullptr;
};
} // namespace
PreviewViewport::PreviewViewport(RenderPreview* preview, QWidget* parentOrNull, bool isAutomatic)
    : PreviewViewport(preview, preview, parentOrNull, isAutomatic)
{
}
PreviewViewport::PreviewViewport(RenderPreview* preview,
                                 ViewportFrameSource* frameSource,
                                 QWidget* parentOrNull,
                                 bool isAutomatic)
    : QWidget(parentOrNull), Preview_(preview), mFrameSource(frameSource)
#if defined(Q_OS_MACOS)
      ,
      mRelativeMouse(*this)
#endif
{
    LUDUS_REQUIRE(preview != nullptr);
    LUDUS_REQUIRE(frameSource != nullptr);
    mObjectInteraction = new ViewportObjectInteraction(*preview, this);
    // Without a pressed button Qt delivers no move events, and the transform handles highlight on hover.
    setMouseTracking(true);
    connect(mObjectInteraction, &ViewportObjectInteraction::Changed, this, &PreviewViewport::updateGizmoCursor);
    mState.Reset(new State);
    updateObjectInteractionAvailability();
    setMinimumSize(160, 160);
    setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    setFocusPolicy(Qt::StrongFocus);
    mNavigationTimer.setInterval(16);
    connect(&mNavigationTimer, &QTimer::timeout, this, [this]() { advanceNavigation(); });
    mFlySpeedStatusTimer.setSingleShot(true);
    mFlySpeedStatusTimer.setInterval(FLY_SPEED_STATUS_MILLISECONDS);
    connect(&mFlySpeedStatusTimer, &QTimer::timeout, this, [this]() { clearFlySpeedStatus(); });
    connect(preview, &RenderPreview::Stopped, this, [this]() {
        EndFirstPerson();
        stopNavigation();
    });
#if defined(Q_OS_MACOS)
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state != Qt::ApplicationActive)
        {
            EndFirstPerson();
            stopNavigation();
        }
    });
#endif
    // No tooltip on the viewport itself: it would open over the picture wherever the pointer rests. The
    // navigation help button below carries the same text.
    mState->Preview = preview;
    mState->Source = frameSource;
    mState->IsAutomatic = isAutomatic;
    mState->CanShowEditFrames = isAutomatic;
    mState->Widget = this;
    mState->Layout = new QVBoxLayout(this);
    mState->Layout->setContentsMargins(0, 0, 0, 0);
    QComboBox* shading = new QComboBox(this);
    shading->setObjectName(QStringLiteral("viewportShading"));
    shading->setProperty("visualRole", QStringLiteral("ghost"));
    shading->setAccessibleName(QStringLiteral("Viewport shading"));
    shading->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    shading->setMinimumContentsLength(SHADING_COMBO_CHARACTERS);
    shading->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    // Combo indices equal PreviewShading values; new modes are appended so saved indices stay valid.
    for (foundation::usize i = 0; i < PREVIEW_SHADING_COUNT; ++i)
    {
        shading->addItem(GetPreviewShadingLabel(static_cast<PreviewShading>(i)));
    }
    shading->setToolTip(
        QStringLiteral("Solid uses an editor-only neutral material and preview light; Albedo shows "
                       "base colours without illumination. Lit shows authored lights, emitting surfaces "
                       "as shadowed area lights. Static authored lights can opt into always-on baking in Properties.\n"
                       "Debug views (Normal, Depth, Roughness, Metallic, UV, Light count, Wireframe, Opaque Wireframe) "
                       "replace shading with "
                       "one material, geometry or lighting quantity per pixel so it can be inspected directly."));
    shading->setCurrentIndex(static_cast<foundation::int32>(preview->GetShading()));
    // A toolbar rather than a plain row: controls that do not fit move behind its overflow chevron instead of
    // being squeezed until their text is cut off.
    QToolBar* controls = new QToolBar(this);
    controls->setObjectName(QStringLiteral("viewportControls"));
    controls->setAccessibleName(QStringLiteral("Viewport controls"));
    controls->setMovable(false);
    controls->setFloatable(false);
    controls->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    controls->setIconSize(QSize(VIEWPORT_TOOLBAR_ICON_PIXELS, VIEWPORT_TOOLBAR_ICON_PIXELS));
    // Commands without an icon show their text; those with one choose per button below.
    controls->setToolButtonStyle(Qt::ToolButtonTextOnly);
    mState->ControlsOrNull = controls;
    controls->addWidget(shading);
    QComboBox* viewportSize = new QComboBox(this);
    viewportSize->setObjectName(QStringLiteral("viewportSize"));
    viewportSize->setProperty("visualRole", QStringLiteral("ghost"));
    viewportSize->setAccessibleName(QStringLiteral("Viewport size"));
    viewportSize->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    for (foundation::usize i = 0; i < VIEWPORT_SIZE_PRESET_COUNT; ++i)
    {
        if (IsViewportSizeGroupStart(i) == true)
        {
            viewportSize->insertSeparator(viewportSize->count());
        }
        viewportSize->addItem(GetViewportSizeLabel(i), QVariant::fromValue(i));
        viewportSize->setItemData(viewportSize->count() - 1, GetViewportSizeDescription(i), Qt::ToolTipRole);
    }
    viewportSize->setCurrentIndex(viewportSize->findData(QVariant::fromValue(preview->GetViewportSize())));
    viewportSize->setToolTip(
        QStringLiteral("Shape and resolution of the rendered image. Fill uses the whole viewport. An aspect ratio "
                       "letterboxes the image to that shape at the viewport's own pixel density. A fixed "
                       "resolution renders exactly that many pixels and scales the image to fit, so a project "
                       "graph's Viewport pixels output and Play in the viewport receive that size."));
    controls->addWidget(viewportSize);
    connect(viewportSize, &QComboBox::currentIndexChanged, preview, [preview, viewportSize]() {
        bool isIndex = false;
        const foundation::usize index = viewportSize->currentData().toULongLong(&isIndex);
        if (isIndex == true)
        {
            preview->SetViewportSize(index);
        }
    });
    connect(preview, &RenderPreview::NavigationChanged, this, [this, preview, viewportSize]() {
        const QSignalBlocker blocker(viewportSize);
        viewportSize->setCurrentIndex(viewportSize->findData(QVariant::fromValue(preview->GetViewportSize())));
        applyViewportSize();
    });
    QPushButton* view = new QPushButton(this);
    view->setObjectName(QStringLiteral("viewportView"));
    view->setProperty("visualRole", QStringLiteral("ghost"));
    view->setAccessibleName(QStringLiteral("Viewport projection and view direction"));
    view->setToolTip(QStringLiteral("Perspective, or an orthographic view along a world axis for aligning and "
                                    "measuring. Axis views keep the pivot and the visible size there, and look from "
                                    "outside the scene. With the viewport focused: numpad 7, 1 and 3 for Top, Front "
                                    "and Right (add Ctrl, or Command on macOS, for the opposite side), numpad 5 to "
                                    "switch projection. The menu also sets the perspective field of view and the "
                                    "mouse look sensitivity, returns to an imported scene's start view "
                                    "(Shift+Home) and saves a screenshot of the rendered image."));
    QMenu* viewMenu = new QMenu(view);
    viewMenu->setToolTipsVisible(true);
    // The start view is the World level's camera, which an import sets from the scene's own camera.
    QAction* goToStartView =
        viewMenu->addAction(QStringLiteral("Go to start view\t") +
                            QKeySequence(Qt::SHIFT | Qt::Key_Home).toString(QKeySequence::NativeText));
    goToStartView->setObjectName(QStringLiteral("viewportViewStart"));
    goToStartView->setToolTip(QStringLiteral("Look from the viewpoint the World opens at: the imported scene's own "
                                             "camera, or the view saved with \"Set start view\"."));
    connect(goToStartView, &QAction::triggered, preview, [preview]() { static_cast<void>(preview->GoToStartView()); });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
#    if LUDUS_TARGET_OS == LUDUS_OS_MACOS
    QAction* replay = viewMenu->addAction(QStringLiteral("Virtual Camera…"));
#    else
    QAction* replay = viewMenu->addAction(QStringLiteral("Virtual Camera replay…"));
#    endif
    replay->setObjectName(QStringLiteral("viewportVirtualCamera"));
    replay->setToolTip(
        QStringLiteral("Frame a shot and open a separate looping camera view. Orbit here to see its frustum."));
    connect(viewMenu, &QMenu::aboutToShow, replay, [this, replay]() {
        replay->setVisible(mState->World.isNull() == false);
        replay->setEnabled(mState->ProjectGraph.isNull() == false && Preview_->HasDevice() == true &&
                           Preview_->Scene().Identity.isEmpty() == false);
    });
    connect(replay, &QAction::triggered, this, [this]() {
        if (mState->World.isNull() == true || mState->ProjectGraph.isNull() == true)
        {
            return;
        }
        if (mState->VirtualCamera.isNull() == true)
        {
            mState->VirtualCamera = CreateVirtualCamera(*this, *Preview_, *mState->World, *mState->ProjectGraph);
        }
        mState->VirtualCamera->show();
        mState->VirtualCamera->raise();
        mState->VirtualCamera->activateWindow();
    });
#endif
    QAction* saveStartView = viewMenu->addAction(QStringLiteral("Set start view from this view"));
    saveStartView->setObjectName(QStringLiteral("viewportSaveStartView"));
    saveStartView->setToolTip(QStringLiteral("Open this World at the current perspective view from now on. "
                                             "Undo restores the previous start view; Save World keeps it."));
    saveStartView->setVisible(false);
    mState->StartViewSaveActionOrNull = saveStartView;
    QAction* focusPick = viewMenu->addAction(QStringLiteral("Focus camera on a surface…"));
    focusPick->setObjectName(QStringLiteral("viewportPickFocus"));
    focusPick->setToolTip(QStringLiteral("Click a surface to set the focus distance of the World's camera. The view "
                                         "and its orbit point stay where they are."));
    focusPick->setVisible(false);
    mState->FocusPickActionOrNull = focusPick;
    connect(viewMenu, &QMenu::aboutToShow, goToStartView, [preview, goToStartView]() {
        goToStartView->setEnabled(preview->HasStartView() == true);
    });
    viewMenu->addSeparator();
    QAction* perspective = viewMenu->addAction(QStringLiteral("Perspective"));
    perspective->setObjectName(QStringLiteral("viewportViewPerspective"));
    connect(perspective, &QAction::triggered, preview, [preview]() { preview->SetOrthographic(false); });
    QAction* orthographic = viewMenu->addAction(QStringLiteral("Orthographic"));
    orthographic->setObjectName(QStringLiteral("viewportViewOrthographic"));
    connect(orthographic, &QAction::triggered, preview, [preview]() { preview->SetOrthographic(true); });
    viewMenu->addSeparator();
    for (foundation::usize i = 0; i < EDITOR_AXIS_VIEW_COUNT; ++i)
    {
        const EditorAxisView axis = static_cast<EditorAxisView>(i);
        QAction* action = viewMenu->addAction(QString::fromUtf8(GetEditorAxisViewLabel(axis)));
        action->setObjectName(QStringLiteral("viewportView%1").arg(QString::fromUtf8(GetEditorAxisViewLabel(axis))));
        connect(action, &QAction::triggered, preview, [preview, axis]() { preview->SetAxisView(axis); });
    }
    // The field of view lives in the View menu beside the projection it applies to, which keeps
    // the toolbar row narrow enough for its buttons to show their full text.
    viewMenu->addSeparator();
    QDoubleSpinBox* fieldOfView = new QDoubleSpinBox(viewMenu);
    fieldOfView->setObjectName(QStringLiteral("viewportFieldOfView"));
    fieldOfView->setAccessibleName(QStringLiteral("Vertical field of view in degrees"));
    fieldOfView->setPrefix(QStringLiteral("FOV "));
    fieldOfView->setSuffix(QStringLiteral("°"));
    fieldOfView->setDecimals(0);
    fieldOfView->setRange(static_cast<float64>(MINIMUM_EDITOR_VERTICAL_FOV_DEGREES),
                          static_cast<float64>(MAXIMUM_EDITOR_VERTICAL_FOV_DEGREES));
    fieldOfView->setSingleStep(FIELD_OF_VIEW_STEP_DEGREES);
    fieldOfView->setToolTip(QStringLiteral("Vertical field of view of the editor camera. Wider angles show more "
                                           "of the scene with more perspective distortion. Orthographic views "
                                           "have no field of view."));
    QWidgetAction* fieldOfViewAction = new QWidgetAction(viewMenu);
    fieldOfViewAction->setDefaultWidget(fieldOfView);
    viewMenu->addAction(fieldOfViewAction);
    // Mouse look sensitivity sits beside the field of view for the same reason: with it in the
    // toolbar row, Linux's default fonts left the View button a pixel short at a 1280-pixel window.
    QDoubleSpinBox* lookSensitivity = new QDoubleSpinBox(viewMenu);
    lookSensitivity->setObjectName(QStringLiteral("viewportLookSensitivity"));
    lookSensitivity->setAccessibleName(QStringLiteral("Mouse look sensitivity"));
    lookSensitivity->setPrefix(QStringLiteral("Look "));
    lookSensitivity->setSuffix(QStringLiteral("×"));
    lookSensitivity->setRange(static_cast<float64>(RenderPreview::MINIMUM_LOOK_SENSITIVITY),
                              static_cast<float64>(RenderPreview::MAXIMUM_LOOK_SENSITIVITY));
    lookSensitivity->setSingleStep(static_cast<float64>(RenderPreview::MINIMUM_LOOK_SENSITIVITY));
    lookSensitivity->setDecimals(1);
    lookSensitivity->setValue(static_cast<float64>(preview->GetLookSensitivity()));
    lookSensitivity->setToolTip(QStringLiteral("Mouse sensitivity for right-drag look and Alt/Option orbit. "
                                               "Lower values rotate more slowly; 1× is the default."));
    QWidgetAction* lookSensitivityAction = new QWidgetAction(viewMenu);
    lookSensitivityAction->setDefaultWidget(lookSensitivity);
    viewMenu->addAction(lookSensitivityAction);
    // The fly speed multiplier the wheel adjusts while flying; here it can be read and set exactly.
    QDoubleSpinBox* flySpeed = new QDoubleSpinBox(viewMenu);
    flySpeed->setObjectName(QStringLiteral("viewportFlySpeed"));
    flySpeed->setAccessibleName(QStringLiteral("Keyboard fly speed"));
    flySpeed->setPrefix(QStringLiteral("Fly "));
    flySpeed->setSuffix(QStringLiteral("×"));
    flySpeed->setRange(static_cast<float64>(RenderPreview::MINIMUM_FLY_SPEED),
                       static_cast<float64>(RenderPreview::MAXIMUM_FLY_SPEED));
    flySpeed->setSingleStep(FLY_SPEED_STEP);
    flySpeed->setDecimals(FLY_SPEED_DECIMALS);
    flySpeed->setValue(static_cast<float64>(preview->GetFlySpeed()));
    flySpeed->setToolTip(QStringLiteral("WASD/QE flight while holding the right mouse button. 1× moves at %1 m/s "
                                        "regardless of selection. Scroll to adjust by 1.25× per notch. "
                                        "Hold Shift for four times the speed.")
                             .arg(static_cast<float64>(RenderPreview::FLY_METRES_PER_SECOND)));
    QWidgetAction* flySpeedAction = new QWidgetAction(viewMenu);
    flySpeedAction->setDefaultWidget(flySpeed);
    viewMenu->addAction(flySpeedAction);
    // Edge filtering of the displayed frame (FXAA in the output pass). Fast is the default; Balanced searches farther
    // along each edge for smoother long edges; Off shows the raw rasterized image.
    viewMenu->addSeparator();
    QMenu* antialiasingMenu = viewMenu->addMenu(QStringLiteral("Antialiasing"));
    antialiasingMenu->setObjectName(QStringLiteral("viewportAntialiasing"));
    antialiasingMenu->setToolTipsVisible(true);
    QActionGroup* antialiasingGroup = new QActionGroup(antialiasingMenu);
    QList<QAction*> antialiasingActions;
    for (const graphics::renderer::SpatialAntialiasing choice : {graphics::renderer::SpatialAntialiasing::Off,
                                                                 graphics::renderer::SpatialAntialiasing::Fast,
                                                                 graphics::renderer::SpatialAntialiasing::Balanced})
    {
        QAction* action = antialiasingMenu->addAction(GetViewportAntialiasingLabel(choice));
        action->setObjectName(QStringLiteral("viewportAntialiasing_%1").arg(GetViewportAntialiasingKey(choice)));
        action->setCheckable(true);
        action->setActionGroup(antialiasingGroup);
        action->setChecked(preview->GetAntialiasing() == choice);
        antialiasingActions.append(action);
        connect(action, &QAction::triggered, preview, [preview, choice]() { preview->SetAntialiasing(choice); });
    }
    antialiasingActions[0]->setToolTip(QStringLiteral("No edge filtering: the raw rasterized image."));
    antialiasingActions[1]->setToolTip(
        QStringLiteral("Smooths jagged edges and shimmering thin lines with a short search along each edge."));
    antialiasingActions[2]->setToolTip(
        QStringLiteral("Searches farther along each edge, for smoother long edges at a slightly higher cost."));
    connect(preview, &RenderPreview::NavigationChanged, antialiasingMenu, [preview, antialiasingActions]() {
        for (foundation::usize index = 0; index < VIEWPORT_ANTIALIASING_COUNT; ++index)
        {
            antialiasingActions[static_cast<qsizetype>(index)]->setChecked(
                static_cast<foundation::usize>(preview->GetAntialiasing()) == index);
        }
    });
    viewMenu->addSeparator();
    QAction* composition = viewMenu->addAction(QStringLiteral("Camera composition…"));
    composition->setObjectName(QStringLiteral("viewportCameraComposition"));
    connect(composition, &QAction::triggered, this, [this, preview]() {
        ShowCameraCompositionPreview(*preview, *this);
    });
    QAction* screenshot = viewMenu->addAction(QStringLiteral("Save screenshot…"));
    screenshot->setObjectName(QStringLiteral("viewportSaveScreenshot"));
    screenshot->setToolTip(QStringLiteral("Save the rendered image this viewport shows as a PNG file, at the "
                                          "resolution it was rendered at, without statistics, legends, the axis "
                                          "widget or object handles."));
    connect(screenshot, &QAction::triggered, this, [this]() {
        QString error;
        if (SaveScreenshot({}, error) == false)
        {
            QMessageBox::information(this, QStringLiteral("Save screenshot"), error);
        }
    });
    view->setMenu(viewMenu);
    controls->addWidget(view);
    connect(fieldOfView, &QDoubleSpinBox::valueChanged, preview, [preview](float64 degrees) {
        preview->SetVerticalFovDegrees(static_cast<float32>(degrees));
    });
    const auto updateView = [preview, view, perspective, orthographic, fieldOfView]() {
        const gameplay::camera::CameraSample& sample = preview->GetVisibleCameraSample();
        const bool isOrthographic = sample.Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite;
        EditorAxisView axis = EditorAxisView::Top;
        if (isOrthographic == false)
        {
            view->setText(QStringLiteral("Perspective"));
        }
        else if (TryGetEditorAxisView(sample, axis) == true)
        {
            view->setText(QString::fromUtf8(GetEditorAxisViewLabel(axis)));
        }
        else
        {
            view->setText(QStringLiteral("Orthographic"));
        }
        perspective->setEnabled(isOrthographic == true);
        orthographic->setEnabled(isOrthographic == false);
        fieldOfView->setEnabled(isOrthographic == false);
        const QSignalBlocker blocker(fieldOfView);
        fieldOfView->setValue(static_cast<float64>(math::RadiansToDegrees(sample.Lens.VerticalFov)));
    };
    updateView();
    connect(preview, &RenderPreview::NavigationChanged, view, updateView);
    connect(lookSensitivity, &QDoubleSpinBox::valueChanged, preview, [preview](float64 sensitivity) {
        preview->SetLookSensitivity(static_cast<float32>(sensitivity));
    });
    connect(preview, &RenderPreview::NavigationChanged, lookSensitivity, [preview, lookSensitivity]() {
        const QSignalBlocker blocker(lookSensitivity);
        lookSensitivity->setValue(static_cast<float64>(preview->GetLookSensitivity()));
    });
    connect(flySpeed, &QDoubleSpinBox::valueChanged, preview, [preview](float64 multiplier) {
        preview->SetFlySpeed(static_cast<float32>(multiplier));
    });
    connect(preview, &RenderPreview::NavigationChanged, flySpeed, [preview, flySpeed]() {
        const QSignalBlocker blocker(flySpeed);
        flySpeed->setValue(static_cast<float64>(preview->GetFlySpeed()));
    });
    // Groups read left to right in priority order, because the toolbar overflows from the right end:
    // what the viewport shows, then editing, then display diagnostics, and finally help.
    controls->addSeparator();
    QComboBox* objectTool = new QComboBox(this);
    objectTool->setObjectName(QStringLiteral("viewportObjectTool"));
    objectTool->setProperty("visualRole", QStringLiteral("ghost"));
    objectTool->setAccessibleName(QStringLiteral("Object interaction tool"));
    objectTool->addItems({QStringLiteral("Select (Q)"),
                          QStringLiteral("Move (W)"),
                          QStringLiteral("Rotate (E)"),
                          QStringLiteral("Scale (R)")});
    objectTool->setCurrentIndex(static_cast<int32>(ViewportObjectInteraction::Tool::Move));
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // QComboBox sizes itself by its items' ink bounds, which leave out the glyphs' side bearings. The items are
    // nearly equal in width, so on Windows that size came out 2 pixels narrower than "Move (W)" advances.
    FitComboBoxToCurrentText(*objectTool);
#endif
    objectTool->setToolTip(QStringLiteral("Click an object to select it. Drag an axis handle to transform it. "
                                          "Shift snaps; Escape cancels. Alt-drag or right-drag navigates."));
    mState->ObjectToolActionOrNull = controls->addWidget(objectTool);
    mState->ObjectToolActionOrNull->setObjectName(QStringLiteral("viewportObjectToolAction"));
    mState->ObjectToolActionOrNull->setVisible(false);
    updateObjectInteractionAvailability();
    if (mObjectInteraction->IsActive() == false)
    {
        objectTool->setToolTip(
            QStringLiteral("Object interaction is unavailable in this viewport. "
                           "Select objects in the hierarchy and edit their transforms in Properties."));
    }
    connect(objectTool, &QComboBox::currentIndexChanged, this, [this](int32 index) {
        mObjectInteraction->SetTool(static_cast<ViewportObjectInteraction::Tool>(index));
    });
    connect(mObjectInteraction, &ViewportObjectInteraction::Changed, objectTool, [this, objectTool]() {
        const QSignalBlocker blocker(objectTool);
        objectTool->setCurrentIndex(static_cast<int32>(mObjectInteraction->GetTool()));
    });
    QAction* frameAll = new QAction(GetEditorIcon(EditorIcon::FrameAll), QStringLiteral("Frame all"), this);
    frameAll->setToolTip(QStringLiteral("Frame all: fit all visible geometry in the viewport (Home)."));
    // A known command with a shortcut: its icon is enough on the row, and the overflow menu shows its name too.
    QToolButton& frameAllButton = InsertCommand(*controls, nullptr, *frameAll, QStringLiteral("viewportFrameAll"));
    frameAllButton.setAccessibleName(QStringLiteral("Frame all visible objects"));
    frameAllButton.setToolButtonStyle(Qt::ToolButtonIconOnly);
    mState->FrameAllActionOrNull = frameAll;
    connect(frameAll, &QAction::triggered, preview, &RenderPreview::FrameAll);
    // The F key was the only way to frame the selection; a button beside Frame all makes it discoverable.
    QAction* frameSelection =
        new QAction(GetEditorIcon(EditorIcon::FrameSelection), QStringLiteral("Frame selection"), this);
    frameSelection->setToolTip(QStringLiteral("Frame selection: fit the selected object in the viewport (F)."));
    QToolButton& frameSelectionButton =
        InsertCommand(*controls, nullptr, *frameSelection, QStringLiteral("viewportFrameSelection"));
    frameSelectionButton.setAccessibleName(QStringLiteral("Frame selected object"));
    frameSelectionButton.setToolButtonStyle(Qt::ToolButtonIconOnly);
    mState->FrameSelectionActionOrNull = frameSelection;
    connect(frameSelection, &QAction::triggered, this, [this, &frameSelectionButton]() {
        if (tryFrameSelection() == false)
        {
            ShowEditorToolTip(
                frameSelectionButton.mapToGlobal(QPoint(0, frameSelectionButton.height())),
                QStringLiteral("Select an object in the hierarchy or click it in the viewport to frame it."),
                &frameSelectionButton);
        }
    });
    // Offered only by a host that can maximize the viewport; the on-screen way back from Focus Viewport.
    QAction* focusViewport =
        new QAction(GetEditorIcon(EditorIcon::Maximize), QStringLiteral("Maximize viewport"), this);
    focusViewport->setToolTip(QStringLiteral("Maximize viewport: hide the panels so the scene fills the window "
                                             "(Shift+Alt+Return)."));
    QToolButton& focusViewportButton =
        InsertCommand(*controls, nullptr, *focusViewport, QStringLiteral("viewportFocusViewport"));
    focusViewportButton.setAccessibleName(QStringLiteral("Maximize or restore viewport"));
    focusViewportButton.setToolButtonStyle(Qt::ToolButtonIconOnly);
    focusViewport->setVisible(false);
    mState->FocusViewportActionOrNull = focusViewport;
    connect(focusViewport, &QAction::triggered, this, &PreviewViewport::FocusViewportRequested);
    controls->addSeparator();
    // Renderer choices and trial features share one labelled Rendering menu rather than a run of switches on the
    // row, so the row keeps what is used while editing (what the viewport shows, its size and projection, the object
    // tool, framing) and does not compete with the picture. Each switch keeps its own action, tick and tooltip in
    // the menu, and the Rendering tooltip names the switches that are on.
    QMenu* renderingMenu = new QMenu(this);
    renderingMenu->setObjectName(QStringLiteral("viewportRenderingMenu"));
    renderingMenu->setProperty(MENU_STATE_COLUMN_PROPERTY, true);
    renderingMenu->setToolTipsVisible(true);
    QAction* rendering = new QAction(QStringLiteral("Rendering"), this);
    rendering->setObjectName(QStringLiteral("viewportRenderingAction"));
    rendering->setMenu(renderingMenu);
    QToolButton& renderingButton = InsertCommand(*controls, nullptr, *rendering, QStringLiteral("viewportRendering"));
    renderingButton.setPopupMode(QToolButton::InstantPopup);
    renderingButton.setAccessibleName(QStringLiteral("Rendering settings"));
    mState->RenderingActionOrNull = rendering;
    QAction* forceRaster = new QAction(QStringLiteral("Force raster (local diagnostic)"), this);
    forceRaster->setObjectName(QStringLiteral("viewportForceRasterAction"));
    forceRaster->setCheckable(true);
    forceRaster->setChecked(preview->ShouldForceRaster());
    forceRaster->setToolTip(QStringLiteral("Diagnose this viewport with engine raster. This does not change World "
                                           "bindings. Turn it off before capturing a bound graph."));
    mState->RenderingFallbackSeparatorOrNull = renderingMenu->addSeparator();
    AddRenderingSwitch(*rendering, *renderingMenu, nullptr, *forceRaster);
    connect(forceRaster, &QAction::toggled, preview, &RenderPreview::SetForceRaster);
    connect(preview,
            &RenderPreview::RendererPreferenceChanged,
            forceRaster,
            [forceRaster, rendering, renderingMenu](bool shouldForceRaster) {
                const QSignalBlocker blocker(forceRaster);
                forceRaster->setChecked(shouldForceRaster);
                // The blocked change signal does not reach the summary, so refresh it here.
                RefreshRenderingSummary(*rendering, *renderingMenu);
            });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // RG4b comparison of one saved World: record the graph directly, through the serial ordered-graph control, or
    // with compatible raster passes merged. Stats then show the physical pass groups and the boundary each split
    // pass keeps; the selection is session-local and follows resize and graph reload.
    QAction* orderedGraph = new QAction(QStringLiteral("Ordered graph"), this);
    orderedGraph->setObjectName(QStringLiteral("viewportOrderedGraphAction"));
    orderedGraph->setCheckable(true);
    orderedGraph->setToolTip(QStringLiteral("Record the render graph as one ordered RHI graph per frame: the serial "
                                            "control for pass merging. Graphs outside its profile keep recording "
                                            "directly. Turn on Stats to see the pass groups."));
    QAction* mergePasses = new QAction(QStringLiteral("Merge passes"), this);
    mergePasses->setObjectName(QStringLiteral("viewportMergePassesAction"));
    mergePasses->setCheckable(true);
    mergePasses->setEnabled(false);
    mergePasses->setToolTip(QStringLiteral("With Ordered graph: merge adjacent compatible raster passes into one "
                                           "physical pass. Stats name the operation and resource version that keep "
                                           "any other boundary."));
    AddRenderingSwitch(*rendering, *renderingMenu, nullptr, *orderedGraph);
    AddRenderingSwitch(*rendering, *renderingMenu, nullptr, *mergePasses);
    const auto applyGraphExecution = [preview, orderedGraph, mergePasses]() {
        mergePasses->setEnabled(orderedGraph->isChecked());
        preview->SetGraphExecution(orderedGraph->isChecked() == false ? graphics::renderer::RenderGraphExecution::Direct
                                   : mergePasses->isChecked() == true
                                       ? graphics::renderer::RenderGraphExecution::MergedOrderedGraph
                                       : graphics::renderer::RenderGraphExecution::OrderedGraph);
    };
    connect(orderedGraph, &QAction::toggled, this, applyGraphExecution);
    connect(mergePasses, &QAction::toggled, this, applyGraphExecution);
    QMenu* debugMenu = renderingMenu->addMenu(QStringLiteral("Debug text"));
    debugMenu->menuAction()->setToolTip(
        QStringLiteral("Show project events and watches during Play without enabling Stats."));
    QAction* showDebug = debugMenu->addAction(QStringLiteral("Show debug text"));
    showDebug->setObjectName(QStringLiteral("viewportShowDebugText"));
    showDebug->setCheckable(true);
    showDebug->setChecked(true);
    connect(showDebug, &QAction::toggled, &mDebugText, &ViewportDebugText::SetShown);
    QAction* inspectDebug = debugMenu->addAction(QStringLiteral("Inspect debug text…"));
    inspectDebug->setObjectName(QStringLiteral("viewportInspectDebugText"));
    connect(inspectDebug, &QAction::triggered, this, [this, showDebug]() {
        showDebug->setChecked(true);
        mDebugText.Inspect();
    });
    connect(&mDebugText, &ViewportDebugText::Changed, this, [this]() { mState->applyOverlays(); });
#endif
    QAction* statistics = new QAction(QStringLiteral("Stats"), this);
    statistics->setObjectName(QStringLiteral("viewportStatisticsAction"));
    statistics->setCheckable(true);
    statistics->setChecked(preview->IsStatisticsVisible());
    statistics->setToolTip(QStringLiteral("Overlay GPU and CPU frame time, resolution and draw count, averaged over "
                                          "recent frames. Starts as a one-line chip; click the chip to open the "
                                          "grid."));
    QToolButton& statisticsButton =
        InsertCommand(*controls, nullptr, *statistics, QStringLiteral("viewportStatistics"));
    statisticsButton.setProperty("visualRole", QStringLiteral("toggle"));
    statisticsButton.setAccessibleName(QStringLiteral("Show viewport statistics"));
    connect(statistics, &QAction::toggled, preview, &RenderPreview::SetStatisticsVisible);
#if defined(LUDUS_EDITOR_GPU_PREVIEW)
    QAction* reference = new QAction(GetEditorIcon(EditorIcon::ReferenceRender), QStringLiteral("Reference…"), this);
    reference->setToolTip(QStringLiteral("Render a path-traced reference image of this viewport's current camera "
                                         "with the renderer's RT1 progressive path tracer."));
    QToolButton& referenceButton = InsertCommand(*controls, nullptr, *reference, QStringLiteral("viewportReference"));
    referenceButton.setAccessibleName(QStringLiteral("Open reference capture"));
    referenceButton.setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    connect(reference, &QAction::triggered, this, [this, preview]() {
        if (mState->ReferenceWindow.isNull() == true)
        {
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
            mState->ReferenceWindow = new ReferenceCaptureWindow(preview, this, mState->World.data());
#    else
            mState->ReferenceWindow = new ReferenceCaptureWindow(preview, this);
#    endif
        }
#    if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
        // The project graph may have been adopted after the window was created.
        mState->ReferenceWindow->SetProjectGraph(mState->ProjectWorkspace.data());
#    endif
        mState->ReferenceWindow->show();
        mState->ReferenceWindow->raise();
        mState->ReferenceWindow->activateWindow();
    });
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (PreviewShaderReload::IsSupported() == true)
    {
        mState->ShaderReloadOrNull = new PreviewShaderReload(*preview, this);
        QAction* liveShaders = new QAction(QStringLiteral("Live shaders"), this);
        liveShaders->setCheckable(true);
        liveShaders->setToolTip(GetLiveShadersToolTip());
        QToolButton& liveShadersButton =
            InsertCommand(*controls, nullptr, *liveShaders, QStringLiteral("viewportLiveShaders"));
        liveShadersButton.setProperty("visualRole", QStringLiteral("toggle"));
        liveShadersButton.setAccessibleName(QStringLiteral("Reload renderer shaders when their sources change"));
        PreviewShaderReload* reload = mState->ShaderReloadOrNull;
        connect(liveShaders, &QAction::toggled, reload, &PreviewShaderReload::SetEnabled);
        connect(reload, &PreviewShaderReload::StatusChanged, this, [this]() { updateShaderStatus(); });
    }
#endif
    // Navigation help lives in a tooltip on the controls row instead of a line of its own,
    // so the rendered image keeps the height; clicking shows it without waiting for hover.
    // The overflow menu shows the full text when the button does not fit, where a bare "?" would not say what it is.
    QAction* navigationHint = new QAction(GetEditorIcon(EditorIcon::Help), QStringLiteral("Navigation help"), this);
    navigationHint->setToolTip(GetNavigationHelp());
    controls->addSeparator();
    QToolButton& navigationHintButton =
        InsertCommand(*controls, nullptr, *navigationHint, QStringLiteral("viewportNavigationHint"));
    navigationHintButton.setAccessibleName(QStringLiteral("Viewport navigation help"));
    navigationHintButton.setToolButtonStyle(Qt::ToolButtonIconOnly);
    connect(navigationHint, &QAction::triggered, this, [controls, navigationHint, button = &navigationHintButton]() {
        // From the overflow menu the button is hidden, so the help opens below the toolbar's end instead.
        const QPoint anchor = button->isVisible() == true ? button->mapToGlobal(button->rect().bottomLeft())
                                                          : controls->mapToGlobal(controls->rect().bottomRight());
        ShowEditorToolTip(anchor, navigationHint->toolTip(), controls);
    });
    mState->Layout->addWidget(controls);
    new ViewportFocusStrip(*this, *controls);
    new ViewportOverflowMenuGuard(*controls, *this);
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->StatisticsLabelOrNull = new QLabel(this);
    mState->StatisticsLabelOrNull->setObjectName(QStringLiteral("viewportStatisticsOverlay"));
    mState->StatisticsLabelOrNull->setTextFormat(Qt::PlainText);
    mState->StatisticsLabelOrNull->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    mState->StatisticsLabelOrNull->hide();
    mState->Layout->addWidget(mState->StatisticsLabelOrNull, 0, Qt::AlignTop);
#endif
    connect(shading, &QComboBox::currentIndexChanged, this, [preview](foundation::int32 index) {
        preview->SetShading(static_cast<PreviewShading>(index));
    });
    connect(preview, &RenderPreview::NavigationChanged, shading, [preview, shading]() {
        const QSignalBlocker blocker(shading);
        shading->setCurrentIndex(static_cast<foundation::int32>(preview->GetShading()));
    });
    connect(preview, &RenderPreview::NavigationChanged, statistics, [preview, statistics]() {
        const QSignalBlocker blocker(statistics);
        statistics->setChecked(preview->IsStatisticsVisible());
    });
    connect(preview, &RenderPreview::StatisticsChanged, this, [this]() { updateStatistics(); });
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(preview, &RenderPreview::NavigationChanged, this, [this, preview]() {
        mState->applyLegend(preview->GetShading());
        mState->applyOrientation();
    });
#endif
    mState->MessageOrNull = new EmptyWorldView(*preview, this);
    mState->MessageOrNull->SetPrompt(QStringLiteral("Open or create a World to start authoring."));
    mState->MessageOrNull->setWordWrap(true);
    // The orientation widget follows the message: it shows only while a frame is on screen.
    mState->MessageOrNull->installEventFilter(this);
    mState->FrameLayoutOrNull = new ViewportFrameLayout;
    mState->Layout->addLayout(mState->FrameLayoutOrNull, 1);
    mState->FrameLayoutOrNull->addWidget(mState->MessageOrNull);
    connect(preview, &RenderPreview::Failed, this, [this](const QString& error) {
        mState->MessageOrNull->ShowProblem(error);
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
        mState->MessageOrNull->show();
#endif
    });
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->BrowserOrNull = new BrowserViewport(*preview, this);
    mState->BrowserOrNull->SetObjectInteraction(*mObjectInteraction);
    mState->BrowserOrNull->hide();
    mState->FrameLayoutOrNull->addWidget(mState->BrowserOrNull);
    connect(preview, &RenderPreview::DeviceRequested, this, [this]() {
        mState->MessageOrNull->hide();
        mState->BrowserOrNull->show();
        mState->Layout->activate();
        if (mState->BrowserOrNull->Start() == false)
        {
            // Start reported why through RenderPreview::Failed, whose handler showed it; a waiting
            // operation may since have replaced it with its own failure naming that cause.
            mState->BrowserOrNull->hide();
            mState->MessageOrNull->show();
        }
    });
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    connect(preview, &RenderPreview::DeviceRequested, this, [this]() { mState->createWindow(); });
    connect(preview, &RenderPreview::Stopped, this, [this]() {
        if (mState->IsDestroyingWindow == true)
        {
            if (mState->HasDeviceLease == true)
            {
                static_cast<void>(rhi::ReleaseNativeDevice(mState->DeviceLease));
                mState->HasDeviceLease = false;
            }
            QTimer::singleShot(0, this, [this]() { mState->destroyWindow(); });
        }
        else
        {
            mState->destroyWindow();
        }
    });
    connect(&mState->Service, &QTimer::timeout, this, [this]() {
        if (mState->GraphViewOrNull != nullptr && mState->Window == nullptr)
        {
            return;
        }
        mState->recreatePendingSurface();
        if (mState->Window != nullptr && mState->Preview->HasDevice() == false)
        {
            // The first frame admits Qt's device even before a producer image exists.
            mState->Window->update();
        }
        mState->releaseRetired();
        // Always finish an in-flight offscreen copy; otherwise only present when admitted.
        if (mState->CanShowSourceFrames() == true || mState->Reader.IsBusy() == true)
        {
            mState->showFrame();
        }
        mState->servicePendingPaint();
    });
    mState->RetirementRetry.setInterval(ViewportFramePump::COMPLETION_POLL_MILLISECONDS);
    mState->RetirementRetry.setTimerType(Qt::PreciseTimer);
    mState->RetirementRetry.setSingleShot(true);
    connect(&mState->RetirementRetry, &QTimer::timeout, this, [this]() { mState->releaseRetired(); });
    mState->ScreenshotTimeout.setInterval(SCREENSHOT_TIMEOUT_MILLISECONDS);
    mState->ScreenshotTimeout.setSingleShot(true);
    connect(&mState->ScreenshotTimeout, &QTimer::timeout, this, [this]() {
        mState->ScreenshotGrab.reset();
        mState->IsTakingScreenshot = false;
        failScreenshot(QStringLiteral("The viewport did not draw a frame to read back. Make sure it is visible, "
                                      "then save the screenshot again."));
    });
#endif
    mIsAutomatic = isAutomatic;
    connectFrameSource();
    applyViewportSize();
}
void PreviewViewport::connectFrameSource()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mResettingFramesConnection = connect(mFrameSource, &ViewportFrameSource::ResettingFrames, this, [this]() {
        mState->clearFrames(mState->IsShowingHostedFrames == false);
    });
    if (mState->IsShowingHostedFrames == true)
    {
        mFrameReadyConnection =
            connect(mFrameSource, &ViewportFrameSource::FrameReady, this, [this]() { mState->showFrame(); });
        return;
    }
#endif
    if (mIsAutomatic == true)
    {
        mFrameReadyConnection =
            connect(mFrameSource, &ViewportFrameSource::FrameReady, this, &PreviewViewport::ShowFrame);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    else if (mState->ProjectGraph.isNull() == false && mFrameSource == &mState->ProjectGraph->GetDisplayFrames())
    {
        // An imported World admits its frames explicitly. Once admitted, a ready graph image can request
        // a paint immediately; waiting for the viewport's service timer can miss the next refresh.
        mFrameReadyConnection = connect(mFrameSource, &ViewportFrameSource::FrameReady, this, [this]() {
            if (mState->CanShowEditFrames == true && mState->Window != nullptr)
            {
                mState->showFrame();
            }
        });
    }
#endif
}
void PreviewViewport::SetFrameSource(ViewportFrameSource* frameSourceOrNull)
{
    mState->IsShowingHostedFrames = false;
    setFrameSource(frameSourceOrNull, true);
}
void PreviewViewport::SetHostedFrameSource(ViewportFrameSource* frameSourceOrNull)
{
    mState->IsShowingHostedFrames = frameSourceOrNull != nullptr;
    setFrameSource(frameSourceOrNull, false);
}
void PreviewViewport::setFrameSource(ViewportFrameSource* frameSourceOrNull,
                                     [[maybe_unused]] bool shouldResetEditAdmission)
{
    ViewportFrameSource* next = frameSourceOrNull == nullptr ? Preview_ : frameSourceOrNull;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (frameSourceOrNull == nullptr && mState->ProjectGraph.isNull() == false && mState->Window != nullptr)
    {
        next = &mState->ProjectGraph->GetDisplayFrames();
    }
#endif
    if (next == mFrameSource)
    {
        return;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The current source's reads end through that source before it is replaced.
    mState->clearFrames(shouldResetEditAdmission);
#endif
    // Only the source's own connections: a RenderPreview keeps its device and navigation signals.
    disconnect(mResettingFramesConnection);
    disconnect(mFrameReadyConnection);
    mFrameSource = next;
    mState->Source = next;
    connectFrameSource();
    resizeSurface();
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // Hosted output is ready independently of the edit frame's admission.
    if (mState->CanShowSourceFrames() == true)
    {
        mState->showFrame();
    }
#endif
}
ViewportFrameSource& PreviewViewport::GetFrameSource() const noexcept
{
    return *mFrameSource;
}
bool PreviewViewport::CanImportHostedImages() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mState->Window != nullptr && mState->Device.Get() != nullptr && mState->Device->CanImportHostedImages();
#else
    return false;
#endif
}
PreviewViewport::~PreviewViewport()
{
    CloseCameraCompositionPreview(*this);
    stopNavigation();
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    delete mState->BrowserOrNull;
    mState->BrowserOrNull = nullptr;
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->Preview.isNull() == false)
    {
        mState->Preview->Stop();
    }
    mState->destroyWindow();
#endif
}
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
void PreviewViewport::SetWorldWorkspace(WorldWorkspace& inoutWorkspace)
{
    mState->World = &inoutWorkspace;
}
#endif

void PreviewViewport::UseProjectGraph(RendererWorkspace& inoutWorkspace)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull != nullptr || inoutWorkspace.GetPreviewOrNull() == nullptr)
    {
        return;
    }
    const bool wasRunning = Preview_->Running();
    if (wasRunning == true)
    {
        Preview_->Stop();
    }
    Preview_->UseProjectGraph();
    const auto synchronizeProblem = [this, &inoutWorkspace]() {
        Preview_->SetProjectGraphProblem(inoutWorkspace.GetScenePreparationProblem());
    };
    // A failure can originate inside activation polling. Rollback may detach that activation,
    // so deliver the current diagnostic only after the producer has left its stack.
    connect(&inoutWorkspace, &RendererWorkspace::RenderProblemChanged, this, synchronizeProblem, Qt::QueuedConnection);
    connect(&inoutWorkspace, &RendererWorkspace::DocumentChanged, this, synchronizeProblem);
    connect(inoutWorkspace.GetPreviewOrNull(),
            &RenderGraphPreview::Changed,
            this,
            synchronizeProblem,
            Qt::QueuedConnection);
    synchronizeProblem();
    mState->ProjectGraph = inoutWorkspace.GetPreviewOrNull();
    mState->ProjectWorkspace = &inoutWorkspace;
    // Both World viewports present this graph; the first visible one claims the suggestion and asks once.
    connect(inoutWorkspace.GetPreviewOrNull(),
            &RenderGraphPreview::SlowFramesDetected,
            this,
            [this](float64 frameMilliseconds) {
                if (isVisible() == false || mState->ProjectGraph->TakeSlowFrameSuggestion() == false)
                {
                    return;
                }
                static_cast<void>(SuggestRasterFallback(*this, *Preview_, frameMilliseconds));
            });
    mState->GraphViewOrNull = new WorldGraphView(inoutWorkspace, this);
    mState->GraphStatusOrNull = new RenderingWorkspaceStatus(inoutWorkspace, this);
    mState->Layout->addWidget(mState->GraphStatusOrNull);
    connect(mState->GraphViewOrNull, &WorldGraphView::ImageChanged, this, [this]() {
        if (mState->Window == nullptr && mState->ProjectGraph.isNull() == false && isShowingBuiltInView() == false)
        {
            mState->GraphStatusOrNull->SetPresentedFrame(mState->GraphViewOrNull->GetImage().isNull() == true
                                                             ? GraphFrameOrigin{}
                                                             : mState->ProjectGraph->GetImageOrigin());
        }
    });
    mState->GraphViewOrNull->installEventFilter(this);
    mState->GraphViewOrNull->SetObjectInteraction(*mObjectInteraction);
    mState->GraphViewOrNull->setVisible(Preview_->Scene().Identity.isEmpty() == false);
    mState->GraphViewOrNull->SetCanPresent(mState->IsAutomatic);
    mState->FrameLayoutOrNull->addWidget(mState->GraphViewOrNull);
    // Reserve a strip inside the viewport because QWidget controls cannot cover the native frame window.
    ViewportRenderRecoveryNotice* recovery = new ViewportRenderRecoveryNotice(inoutWorkspace, this);
    mState->Layout->addWidget(recovery);
    connect(recovery,
            &ViewportRenderRecoveryNotice::ProblemVisibilityChanged,
            mState->GraphViewOrNull,
            &WorldGraphView::SetHasRecoveryNotice);
    mState->GraphViewOrNull->SetHasRecoveryNotice(recovery->HasProblem());
    connect(mState->GraphViewOrNull, &WorldGraphView::DebugViewChanged, this, &PreviewViewport::updateGraphDebugView);
    // Use the built-in view for a new World with no geometry or Atmosphere to draw.
    connect(Preview_, &RenderPreview::Changed, this, &PreviewViewport::updateEmptyWorldView);
    updateEmptyWorldView();
    // The project graph keeps its device and last image; return to it rather than an empty viewport.
    connect(Preview_, &RenderPreview::BuiltInViewFailed, this, [this](const QString& error) {
        if (mIsShowingGraphDebugView == true)
        {
            mState->GraphViewOrNull->RejectDebugView(error);
            return;
        }
        mState->ShaderStatusText = error;
        mState->HasShaderError = true;
        mState->applyShaderStatus();
    });
    const WorldGraphControls graphControls = mState->GraphViewOrNull->TakeControls(this, *Preview_);
    mState->ControlsOrNull->insertWidget(mState->ControlsOrNull->actions().value(0), graphControls.OutputOrNull);
    // The graph's display settings lead the Rendering menu: Exposure (a submenu with its modes and compensation)
    // and the Work Light switch. The trial features follow under their own heading, then Force raster.
    QAction& rendering = *mState->RenderingActionOrNull;
    QMenu* renderingMenu = rendering.menu<QMenu*>();
    LUDUS_REQUIRE(renderingMenu != nullptr);
    QAction* fallback = mState->RenderingFallbackSeparatorOrNull;
    inoutWorkspace.GetDebugPanelOrNull()->AddActions(*renderingMenu);
    renderingMenu->insertAction(fallback, graphControls.ExposureOrNull);
    AddRenderingSwitch(rendering, *renderingMenu, fallback, *graphControls.WorkLightOrNull);
    QAction* trials = renderingMenu->insertSection(fallback, QStringLiteral("Trial features"));
    trials->setObjectName(QStringLiteral("viewportRenderingTrials"));
    AddRenderingSwitch(rendering, *renderingMenu, fallback, *graphControls.ScreenSpaceGiOrNull);
    AddRenderingSwitch(rendering, *renderingMenu, fallback, *graphControls.DynamicGiOrNull);
    AddRenderingSwitch(rendering, *renderingMenu, fallback, *graphControls.ClearGlassOrNull);
    // Tab follows the toolbar left to right: the graph controls take their places in it, though they
    // are created after the rest.
    QWidget* previousInTabOrder = this;
    for (QWidget* control : graphControls.OutputOrNull->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
    {
        if ((control->focusPolicy() & Qt::TabFocus) != 0)
        {
            QWidget::setTabOrder(previousInTabOrder, control);
            previousInTabOrder = control;
        }
    }
    SetControlVisible(*mState->ControlsOrNull, findChild<QComboBox*>(QStringLiteral("viewportShading")), false);
    SetControlVisible(*mState->ControlsOrNull, findChild<QToolButton*>(QStringLiteral("viewportLiveShaders")), false);
    QAction* statistics = findChild<QAction*>(QStringLiteral("viewportStatisticsAction"));
    LUDUS_REQUIRE(statistics != nullptr);
    statistics->setToolTip(QStringLiteral("Show delivered-image FPS, CPU work, GPU time and readback latency, "
                                          "averaged over the last 30 samples."));
    if (GetPresentation() == ViewportPresentation::SharedDevice)
    {
        SetFrameSource(&mState->ProjectGraph->GetDisplayFrames());
        mState->GraphViewOrNull->hide();
        connect(mState->GraphViewOrNull, &WorldGraphView::StatusChanged, this, [this](const QString& text) {
            if (mFrameSource == &mState->ProjectGraph->GetDisplayFrames())
            {
                mState->ShaderStatusText = text;
                mState->HasShaderError = mState->GraphViewOrNull->HasProblemChip();
                mState->applyShaderStatus();
            }
        });
        connect(mState->GraphViewOrNull, &WorldGraphView::StatisticsChanged, this, [this]() {
            const foundation::uint64 nowNanoseconds = foundation::time::Now().Nanoseconds;
            mState->StatisticsText = mState->GraphViewOrNull->GetStatisticsText();
            mState->StatisticsCompactText =
                Preview_->IsStatisticsVisible() == true
                    ? FormatCompactGraphViewportStatistics(mState->ProjectGraph->GetStatistics(),
                                                           Preview_->GetStatistics(),
                                                           nowNanoseconds)
                    : QString();
            mState->StatisticsSummary =
                Preview_->IsStatisticsVisible() == true
                    ? FormatGraphViewportStatisticsSummary(mState->ProjectGraph->GetStatistics(),
                                                           Preview_->GetStatistics(),
                                                           nowNanoseconds)
                    : QString();
            mState->StatisticsBars = Preview_->IsStatisticsVisible() == true
                                         ? MakeViewportPassBars(Preview_->GetStatistics())
                                         : ViewportPassBars{};
            mState->applyStatistics();
        });
    }
    connect(mObjectInteraction,
            &ViewportObjectInteraction::GpuOutlineChanged,
            this,
            &PreviewViewport::updateGpuSelectionOutline,
            Qt::QueuedConnection);
    connect(&mState->ProjectGraph->GetDisplayFrames(),
            &GraphDisplayFrames::SelectionOutlineAvailabilityChanged,
            this,
            &PreviewViewport::updateGpuSelectionOutline);
    connect(mState->ProjectGraph, &RenderGraphPreview::FramePresented, this, [this]() {
        if (isShowingBuiltInView() == false)
        {
            mObjectInteraction->SetImageSize(mState->ProjectGraph->GetTargetSize());
            applyPresentedView();
            if (mState->Window == nullptr && mState->GraphViewOrNull->isVisible() == true &&
                mState->ProjectGraph->HasGpuFrame() == false && mState->GraphViewOrNull->GetImage().isNull() == false &&
                mState->GraphViewOrNull->GetImage().cacheKey() == mState->ProjectGraph->GetImage().cacheKey())
            {
                mState->SetPresentedLighting(mState->ProjectGraph->GetPublishedLighting());
            }
        }
    });
    updateStatistics();
    mRayPaths = inoutWorkspace.GetRayPathInspectionOrNull();
    mRayPathWorkspaceOrNull = &inoutWorkspace;
    if (mRayPaths.isNull() == false)
    {
        connect(mRayPaths, &RayPathInspection::Changed, this, &PreviewViewport::updateRayPathInspection);
        connect(mRayPaths, &RayPathInspection::OverlayChanged, this, &PreviewViewport::updateRayPathOverlay);
    }
    if (wasRunning == true)
    {
        static_cast<void>(Preview_->Start());
    }
#else
    static_cast<void>(inoutWorkspace);
#endif
}
void PreviewViewport::updateRayPathInspection()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRayPaths.isNull() == true || mRayPathWorkspaceOrNull == nullptr)
    {
        return;
    }
    // Only the viewport whose preview feeds the graph presents its inspection.
    const bool isSource = mRayPathWorkspaceOrNull->GetPreviewSourceOrNull() == Preview_;
    const RayPathInspectionStage stage = mRayPaths->GetStage();
    const bool shouldInspect = isSource == true && stage == RayPathInspectionStage::Inspecting;
    if (isSource == true && stage == RayPathInspectionStage::PickingPixel)
    {
        setCursor(Qt::CrossCursor);
    }
    else
    {
        unsetCursor();
    }
    const QString status = isSource == true ? mRayPaths->GetStatus() : QString{};
    if (status.isEmpty() == false || mIsShowingRayPathStatus == true)
    {
        mState->ShaderStatusText = status;
        mState->HasShaderError = false;
        mState->applyShaderStatus();
        mIsShowingRayPathStatus = status.isEmpty() == false;
    }
    if (shouldInspect == mIsInspectingRayPaths)
    {
        return;
    }
    const bool wasShowingBuiltInView = isShowingBuiltInView();
    mIsInspectingRayPaths = shouldInspect;
    updateObjectInteractionAvailability();
    // The inspection view is the built-in raster preview from the free camera; never the frozen graph image.
    Preview_->SetRayPathInspection(shouldInspect);
    applyBuiltInPresentation(wasShowingBuiltInView);
    updateRayPathOverlay();
#endif
}
void PreviewViewport::updateGraphDebugView()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull == nullptr)
    {
        return;
    }
    PreviewShading shading = PreviewShading::Lit;
    const bool shouldShow = mState->GraphViewOrNull->TryGetDebugView(shading);
    if (shouldShow == false && mIsShowingGraphDebugView == false)
    {
        return;
    }
    const bool wasShowingBuiltInView = isShowingBuiltInView();
    mIsShowingGraphDebugView = shouldShow;
    // The debug view is the built-in raster preview from the live camera, as in ray path inspection.
    if (shouldShow == true)
    {
        Preview_->ShowBuiltInView(shading);
    }
    else
    {
        Preview_->HideBuiltInView();
        if (mIsShowingEmptyWorld == true)
        {
            // An empty World stays on the built-in view, now in the restored shading.
            Preview_->ShowBuiltInView(Preview_->GetShading());
        }
    }
    applyBuiltInPresentation(wasShowingBuiltInView);
#endif
}
void PreviewViewport::updateEmptyWorldView()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull == nullptr)
    {
        return;
    }
    const bool isEmptyWorld = Preview_->Scene().ShouldUseEmptyWorldView();
    if (isEmptyWorld == mIsShowingEmptyWorld)
    {
        return;
    }
    const bool wasShowingBuiltInView = isShowingBuiltInView();
    mIsShowingEmptyWorld = isEmptyWorld;
    // A debug view already shows the built-in view in its own shading; leave it in charge.
    if (mIsShowingGraphDebugView == false)
    {
        if (isEmptyWorld == true)
        {
            Preview_->ShowBuiltInView(Preview_->GetShading());
        }
        else
        {
            Preview_->HideBuiltInView();
        }
    }
    applyBuiltInPresentation(wasShowingBuiltInView);
#endif
}
void PreviewViewport::applyBuiltInPresentation(bool wasShowing)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const bool isShowing = isShowingBuiltInView();
    if (mState->GraphStatusOrNull != nullptr)
    {
        mState->GraphStatusOrNull->SetBuiltInView(isShowing, mIsShowingEmptyWorld);
    }
    mObjectInteraction->SetImageSize(isShowing == true ? QSize{} : mState->ProjectGraph->GetTargetSize());
    applyPresentedView();
    if (isShowing == wasShowing)
    {
        return;
    }
    if (mState->Window != nullptr)
    {
        SetFrameSource(isShowing == true ? Preview_ : nullptr);
    }
    else if (mState->GraphViewOrNull != nullptr)
    {
        mState->GraphViewOrNull->setVisible(isShowing == false && Preview_->Scene().Identity.isEmpty() == false);
        mState->GraphStatusOrNull->SetPresentedFrame(isShowing == true ||
                                                             mState->GraphViewOrNull->GetImage().isNull() == true
                                                         ? GraphFrameOrigin{}
                                                         : mState->ProjectGraph->GetImageOrigin());
    }
#else
    static_cast<void>(wasShowing);
#endif
}
void PreviewViewport::applyEditFrameSource()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->ProjectGraph.isNull() == true || mState->Window == nullptr)
    {
        return;
    }
    const bool isEditSource = mFrameSource == Preview_ || mFrameSource == &mState->ProjectGraph->GetDisplayFrames();
    if (isEditSource == false)
    {
        return;
    }
    SetFrameSource(isShowingBuiltInView() == true ? Preview_ : nullptr);
#endif
}
void PreviewViewport::updateRayPathOverlay()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRayPaths.isNull() == true || mIsInspectingRayPaths == false)
    {
        return;
    }
    math::Aabb3 boundsWorld;
    const bool hasBounds = Preview_->TryGetSceneBounds(boundsWorld);
    Preview_->SetRayPathOverlay(mRayPaths->BuildOverlay(hasBounds == true ? &boundsWorld : nullptr));
#endif
}
void PreviewViewport::applyPresentedView()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // The graph image trails navigation by its render latency; selection follows the image.
    // Ray path inspection and debug views rasterize the live camera synchronously instead.
    graphics::renderer::ViewDescription view;
    if (isShowingBuiltInView() == false && mState->ProjectGraph.isNull() == false &&
        mState->ProjectGraph->TryGetPresentedView(view) == true)
    {
        mObjectInteraction->SetPresentedView(view.WorldToClip, view.CameraPosition);
    }
    else
    {
        mObjectInteraction->ClearPresentedView();
    }
    // Clicks select what the shown image draws: the built-in views and raster graphs omit analytic surfaces.
    graphics::renderer::WorldFeatureSupport voxelSupport = graphics::renderer::WorldFeatureSupport::NotRendered;
    mObjectInteraction->SetVoxelsShown(
        isShowingBuiltInView() == false && mState->ProjectGraph.isNull() == false &&
        mState->ProjectGraph->GetWorldFeatureSupport(graphics::renderer::WorldFeature::VoxelGrids, voxelSupport) ==
            true &&
        voxelSupport != graphics::renderer::WorldFeatureSupport::NotRendered);
    graphics::renderer::WorldFeatureSupport fieldSupport = graphics::renderer::WorldFeatureSupport::NotRendered;
    mObjectInteraction->SetFieldsShown(
        isShowingBuiltInView() == false && mState->ProjectGraph.isNull() == false &&
        mState->ProjectGraph->GetWorldFeatureSupport(graphics::renderer::WorldFeature::DistanceFields, fieldSupport) ==
            true &&
        fieldSupport != graphics::renderer::WorldFeatureSupport::NotRendered);
    graphics::renderer::WorldFeatureSupport analyticSupport = graphics::renderer::WorldFeatureSupport::NotRendered;
    mObjectInteraction->SetAnalyticSurfacesShown(
        isShowingBuiltInView() == false && mState->ProjectGraph.isNull() == false &&
        mState->ProjectGraph->GetWorldFeatureSupport(graphics::renderer::WorldFeature::AnalyticSurfaces,
                                                     analyticSupport) == true &&
        analyticSupport != graphics::renderer::WorldFeatureSupport::NotRendered);
    updateGpuSelectionOutline();
#endif
}
void PreviewViewport::updateGpuSelectionOutline()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->ProjectGraph.isNull() == true)
    {
        return;
    }
    GraphDisplayFrames& display = mState->ProjectGraph->GetDisplayFrames();
    // The GPU outline needs the camera of the shown GPU frame and a frame source that is that graph's own images;
    // the readback and built-in views keep the CPU silhouette.
    graphics::renderer::ViewDescription presentedView;
    const bool canUseGpu = isShowingBuiltInView() == false && mFrameSource == &display &&
                           display.CanDrawSelectionOutline() == true && mState->ProjectGraph->HasGpuFrame() == true &&
                           mState->ProjectGraph->TryGetPresentedView(presentedView) == true;
    mObjectInteraction->SetGpuOutlineEnabled(canUseGpu);
    SelectionOutlineRequest request;
    if (canUseGpu == true && mObjectInteraction->TryGetGpuOutlineRequest(request) == true)
    {
        // A mesh the GPU rejects has no usable triangle, which the CPU silhouette would not mark either.
        static_cast<void>(display.SetSelectionOutline(request));
    }
    else
    {
        display.ClearSelectionOutline();
    }
#endif
}
void PreviewViewport::ShowObjectTools()
{
    LUDUS_REQUIRE(mState->ObjectToolActionOrNull != nullptr);
    mState->ObjectToolActionOrNull->setVisible(true);
}
void PreviewViewport::updateObjectInteractionAvailability()
{
    const ViewportPresentation presentation = GetPresentation();
    // The browser draws the overlay on a canvas above its engine canvas (BrowserViewport).
    const bool canShowOverlay = presentation == ViewportPresentation::SharedDevice ||
                                presentation == ViewportPresentation::OffscreenReadback ||
                                presentation == ViewportPresentation::BrowserCanvas;
    const bool canInteract = canShowOverlay == true && mPlayEndpointOrNull == nullptr &&
                             mIsInspectingRayPaths == false && Preview_->IsExploringFirstPerson() == false;
    mObjectInteraction->SetActive(canInteract);
    if (canInteract == false && isPickingPowerInput() == true)
    {
        finishPowerPick(0, {}, {}, QStringLiteral("Return to the World edit viewport to pick again."));
    }
    QComboBox* toolOrNull = findChild<QComboBox*>(QStringLiteral("viewportObjectTool"));
    if (toolOrNull != nullptr)
    {
        toolOrNull->setEnabled(canInteract);
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mState->applyOrientation();
#endif
}
void PreviewViewport::SetFocusViewportAvailable(bool isAvailable)
{
    mState->FocusViewportActionOrNull->setVisible(isAvailable);
}
void PreviewViewport::SetViewportFocused(bool isFocused)
{
    QAction& action = *mState->FocusViewportActionOrNull;
    action.setIcon(GetEditorIcon(isFocused == true ? EditorIcon::Minimize : EditorIcon::Maximize));
    action.setText(isFocused == true ? QStringLiteral("Restore panels") : QStringLiteral("Maximize viewport"));
    action.setToolTip(isFocused == true ? QStringLiteral("Restore panels: bring back the docks and toolbars "
                                                         "(Shift+Alt+Return).")
                                        : QStringLiteral("Maximize viewport: hide the panels so the scene fills the "
                                                         "window (Shift+Alt+Return)."));
}
bool PreviewViewport::tryFrameSelection()
{
    if (mObjectInteraction->FrameProbeVolume() == true || mObjectInteraction->TryRequestFramePlayer() == true)
    {
        return true;
    }
    return Preview_->FrameSelection();
}
bool PreviewViewport::IsOrientationWidgetAllowed() const noexcept
{
    return mPlayEndpointOrNull == nullptr && mIsInspectingRayPaths == false && mState->MessageOrNull != nullptr &&
           mState->MessageOrNull->isHidden() == true;
}
bool PreviewViewport::IsOrientationWidgetShown() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return IsOrientationWidgetAllowed() == true && mState->OverlayLayout.IsOrientationShown == true;
#else
    return IsOrientationWidgetAllowed();
#endif
}
QList<QRect> PreviewViewport::GetOverlayGlobalRects() const
{
    QList<QRect> rectangles;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->FrameLayoutOrNull == nullptr)
    {
        return rectangles;
    }
    const QPoint frameOrigin = mState->FrameLayoutOrNull->GetFrameRectangle().topLeft();
    const ViewportOverlayLayout& layout = mState->OverlayLayout;
    const QList<QRectF> placed = {layout.Orientation, layout.Statistics, layout.Project, layout.Message, layout.Legend};
    for (const QRectF& rectangle : placed)
    {
        if (rectangle.isEmpty() == false)
        {
            rectangles.append(
                QRect(mapToGlobal(rectangle.toRect().topLeft() + frameOrigin), rectangle.toRect().size()));
        }
    }
#endif
    return rectangles;
}
QRect PreviewViewport::GetOrientationWidgetGlobalRect() const
{
    if (mState->FrameLayoutOrNull == nullptr)
    {
        return {};
    }
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QRect gizmo =
        GetOrientationWidgetRect(static_cast<qreal>(frame.width())).toRect().translated(frame.topLeft());
    return QRect(mapToGlobal(gizmo.topLeft()), gizmo.size());
}
bool PreviewViewport::tryHitOrientationWidget(QPointF globalPosition, EditorAxisView& outView) const
{
    if (IsOrientationWidgetShown() == false || mState->FrameLayoutOrNull == nullptr)
    {
        return false;
    }
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QPointF local = getInteractionPosition(globalPosition) - QPointF(frame.topLeft());
    return TryHitOrientationHandle(BuildOrientationLayout(Preview_->GetVisibleCameraSample(),
                                                          GetOrientationWidgetRect(static_cast<qreal>(frame.width()))),
                                   local,
                                   outView);
}
bool PreviewViewport::tryPickOrientationWidget(QPointF globalPosition)
{
    EditorAxisView view = EditorAxisView::Front;
    if (tryHitOrientationWidget(globalPosition, view) == false)
    {
        return false;
    }
    Preview_->SetAxisView(view);
    return true;
}
void PreviewViewport::updateOrientationHover(QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    EditorAxisView view = EditorAxisView::Front;
    const bool hasHover = tryHitOrientationWidget(globalPosition, view);
    if (hasHover == mState->HasOrientationHover && (hasHover == false || view == mState->OrientationHover))
    {
        return;
    }
    mState->HasOrientationHover = hasHover;
    mState->OrientationHover = view;
    mState->applyOrientation();
    if (hasHover == true)
    {
        setCursor(Qt::PointingHandCursor);
        mHasGizmoCursor = true;
    }
    else
    {
        updateGizmoCursor();
    }
#else
    static_cast<void>(globalPosition);
#endif
}
bool PreviewViewport::tryInspectDebugText([[maybe_unused]] QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->FrameLayoutOrNull != nullptr && mState->OverlayLayout.Project.isEmpty() == false)
    {
        const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
        const QPointF local = getInteractionPosition(globalPosition) - QPointF(frame.topLeft());
        if (mState->OverlayLayout.Project.contains(local) == true)
        {
            mDebugText.Inspect();
            return true;
        }
    }
#endif
    return false;
}

bool PreviewViewport::tryToggleStatisticsOverlay(QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (Preview_->IsStatisticsVisible() == false || mState->FrameLayoutOrNull == nullptr ||
        mState->StatisticsCompactText.isEmpty() == true)
    {
        return false;
    }
    // The graph view's own label handles the click when it is the painted overlay.
    if (mState->GraphViewOrNull != nullptr && mState->Window == nullptr)
    {
        return false;
    }
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QPointF local = getInteractionPosition(globalPosition) - QPointF(frame.topLeft());
    // The panel the layout drew: the chip while it condensed, nothing while it is hidden.
    if (mState->OverlayLayout.Statistics.contains(local) == false)
    {
        return false;
    }
    SetViewportStatisticsOverlayCollapsed(IsViewportStatisticsOverlayCollapsed() == false);
    mState->applyStatistics();
    return true;
#else
    static_cast<void>(globalPosition);
    return false;
#endif
}
bool PreviewViewport::tryActivateProblemChip(QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull == nullptr || mState->GraphViewOrNull->HasStatusLink() == false ||
        mState->FrameLayoutOrNull == nullptr || mState->ProjectWorkspace == nullptr ||
        mState->ShaderStatusText.isEmpty() == true)
    {
        return false;
    }
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QPointF local = getInteractionPosition(globalPosition) - QPointF(frame.topLeft());
    const QString fitted = FitOverlayText(mState->ShaderStatusText, static_cast<qreal>(frame.width()));
    const QSizeF chipSize =
        MeasureStatistics(fitted, mState->HasShaderError == true ? OverlayKind::ErrorMessage : OverlayKind::Message);
    PreviewLegend legend;
    const bool hasLegend = TryGetPreviewLegend(Preview_->GetShading(), legend);
    const QRectF chip(GetShaderStatusOrigin(QSizeF(frame.size()),
                                            chipSize,
                                            GetLegendReservedHeight(hasLegend == true ? &legend : nullptr)),
                      chipSize);
    if (chip.contains(local) == false)
    {
        return false;
    }
    mState->GraphViewOrNull->ActivateStatusLink();
    return true;
#else
    static_cast<void>(globalPosition);
    return false;
#endif
}
QRectF PreviewViewport::GetInteractionFrame() const
{
    return mState->FrameLayoutOrNull != nullptr ? mState->FrameLayoutOrNull->GetFrameRectangle() : QRectF{};
}
QPointF PreviewViewport::getInteractionPosition(QPointF globalPosition) const
{
    return mapFromGlobal(globalPosition);
}
bool PreviewViewport::BeginReceiverPick(QString& outError)
{
    return beginPowerPick(PowerPickTarget::Receiver, outError);
}
bool PreviewViewport::BeginMaskPick(QString& outError)
{
    return beginPowerPick(PowerPickTarget::Mask, outError);
}
bool PreviewViewport::BeginFocusPick(QString& outError)
{
    if (Preview_->GetVisibleCameraSample().Lens.Projection == gameplay::camera::CameraProjection::OrthographicFinite)
    {
        outError =
            QStringLiteral("Switch the viewport to Perspective to pick a focus distance; orthographic views have "
                           "no lens.");
        return false;
    }
    return beginPowerPick(PowerPickTarget::Focus, outError);
}
bool PreviewViewport::beginPowerPick(PowerPickTarget target, QString& outError)
{
    if (isPickingPowerInput() == true)
    {
        outError = QStringLiteral("Finish the current pick, or press Esc to cancel it.");
        return false;
    }
    const ViewportPresentation presentation = GetPresentation();
    const RenderScene& scene = Preview_->Scene();
    const bool hasAnalyticSurface =
        scene.AnalyticSurfaces.isEmpty() == false || scene.DistanceFields.isEmpty() == false;
    const bool hasSurface =
        scene.Objects.isEmpty() == false || (target == PowerPickTarget::Focus && hasAnalyticSurface == true);
    if (isVisible() == false || PresentedFrames() == 0 || GetInteractionFrame().isEmpty() == true ||
        hasSurface == false ||
        (presentation != ViewportPresentation::SharedDevice && presentation != ViewportPresentation::OffscreenReadback))
    {
        outError = QStringLiteral("Open a World and wait for the viewport to draw its objects.");
        return false;
    }
    if (mPlayEndpointOrNull != nullptr || mIsInspectingRayPaths == true || Preview_->IsExploringFirstPerson() == true)
    {
        outError = QStringLiteral("Return to the World edit viewport before picking.");
        return false;
    }
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRayPaths.isNull() == false && mRayPaths->GetStage() == RayPathInspectionStage::PickingPixel)
    {
        outError = QStringLiteral("Cancel the ray-path pick before starting another pick.");
        return false;
    }
#endif
    stopNavigation();
    mObjectInteraction->Cancel();
    mState->PowerPickWorldIdentity = Preview_->Scene().Identity;
    mState->PickTarget = target;
    switch (target)
    {
        case PowerPickTarget::Receiver:
            mState->PowerPickText = QStringLiteral("Click the flat receiving face. Esc cancels.");
            break;
        case PowerPickTarget::Mask:
            mState->PowerPickText = QStringLiteral("Click the mesh to omit from the second render. Esc cancels.");
            break;
        case PowerPickTarget::Focus:
            mState->PowerPickText = QStringLiteral("Click the surface to focus on. Esc cancels.");
            break;
    }
    mState->applyShaderStatus();
    setCursor(Qt::CrossCursor);
    return true;
}
bool PreviewViewport::isPickingPowerInput() const noexcept
{
    return mState->PowerPickText.isEmpty() == false;
}
bool PreviewViewport::tryPickPowerInput(QPointF globalPosition)
{
    if (isPickingPowerInput() == false)
    {
        return false;
    }
    if (mState->PowerPickWorldIdentity != Preview_->Scene().Identity)
    {
        finishPowerPick(0, {}, {}, QStringLiteral("The World changed. Pick again from the current World."));
        return true;
    }
    const QPointF position = getInteractionPosition(globalPosition);
    const QRectF frame = GetInteractionFrame();
    QString objectId;
    float32 zWorld = 0;
    if (mState->PickTarget == PowerPickTarget::Focus)
    {
        pickFocus(position, frame);
        return true;
    }
    if (mState->PickTarget == PowerPickTarget::Mask)
    {
        objectId = mObjectInteraction->PickMesh(position, frame);
        mState->PowerPickText = QStringLiteral("No mesh here. Click the mesh to omit, or press Esc.");
    }
    else
    {
        switch (mObjectInteraction->PickReceiver(position, frame, objectId, zWorld))
        {
            case ViewportObjectInteraction::ReceiverHit::Miss:
                mState->PowerPickText = QStringLiteral("No surface here. Click a receiving face, or press Esc.");
                break;
            case ViewportObjectInteraction::ReceiverHit::Tilted:
                mState->PowerPickText = QStringLiteral("Choose a flat surface with a constant world Z. Esc cancels.");
                break;
            case ViewportObjectInteraction::ReceiverHit::Hit:
                break;
        }
    }
    if (objectId.isEmpty() == false)
    {
        for (const PreviewObject& object : Preview_->Scene().Objects)
        {
            if (object.Id == objectId)
            {
                finishPowerPick(zWorld, objectId, object.Name.isEmpty() ? objectId : object.Name, {});
                return true;
            }
        }
        finishPowerPick(0,
                        {},
                        {},
                        QStringLiteral("The picked mesh is unavailable. Pick again from the current World."));
        return true;
    }
    mState->applyShaderStatus();
    return true;
}
void PreviewViewport::pickFocus(QPointF position, const QRectF& frame)
{
    const gameplay::camera::CameraSample& camera = Preview_->GetVisibleCameraSample();
    math::Vector3d positionWorld;
    float32 focusDistance = 0;
    if (mObjectInteraction->TryPickSurfacePoint(position, frame, positionWorld) == true)
    {
        // The plane of focus is perpendicular to the view, so the distance is measured along the view axis.
        const math::Vector3 forward = math::Rotate(camera.Pose.Orientation, math::Vector3{0, 0, -1});
        focusDistance = static_cast<float32>(math::Dot(positionWorld - camera.Pose.Position,
                                                       math::Vector3d{static_cast<float64>(forward.X),
                                                                      static_cast<float64>(forward.Y),
                                                                      static_cast<float64>(forward.Z)}));
    }
    if (focusDistance > 0)
    {
        finishPowerPick(focusDistance, {}, {}, {});
        return;
    }
    mState->PowerPickText = QStringLiteral("No surface here. Click the surface to focus on, or press Esc.");
    mState->applyShaderStatus();
}
void PreviewViewport::finishPowerPick(float32 value, const QString& objectId, const QString& name, const QString& error)
{
    mState->PowerPickText.clear();
    unsetCursor();
    updateGizmoCursor();
    mState->applyShaderStatus();
    if (mState->PickTarget == PowerPickTarget::Mask)
    {
        const QByteArray worldIdentity = mState->PowerPickWorldIdentity;
        Q_EMIT MaskPickFinished(objectId, name, worldIdentity, error);
    }
    else if (mState->PickTarget == PowerPickTarget::Focus)
    {
        Q_EMIT FocusPickFinished(value, error);
    }
    else
    {
        Q_EMIT ReceiverPickFinished(value, name, error);
    }
}
bool PreviewViewport::pickGraphPixel(QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->ProjectGraph.isNull() == true || mState->ProjectGraph->IsPaused() == false ||
        mState->ProjectWorkspace == nullptr || isShowingBuiltInView() == true || mState->IsShowingHostedFrames == true)
    {
        return false;
    }
    RenderGraphPreview& preview = *mState->ProjectGraph;
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QPointF local = mapFromGlobal(globalPosition) - QPointF(frame.topLeft());
    QRectF image;
    if (preview.HasGpuFrame() == true)
    {
        if (mState->Item != nullptr && GetPresentedGraphFrameSerial() == preview.GetDisplayFrames().GetLatestSerial())
        {
            image = mState->getActiveFrameRectangle();
        }
    }
    else if (mState->Window != nullptr && mState->PresentedCpuImageKey == preview.GetImage().cacheKey())
    {
        const QSizeF size = QSizeF(preview.GetImage().size()).scaled(frame.size(), Qt::KeepAspectRatio);
        image = QRectF(QPointF((frame.width() - size.width()) / 2, (frame.height() - size.height()) / 2), size);
    }
    else if (mState->Window == nullptr &&
             mState->GraphViewOrNull->GetImage().cacheKey() == preview.GetImage().cacheKey())
    {
        const QSize size = preview.GetImage().size().scaled(frame.size(), Qt::KeepAspectRatio);
        image = QRect(QPoint((frame.width() - size.width()) / 2, (frame.height() - size.height()) / 2), size);
    }
    const QPointF position = image.isEmpty() == true ? QPointF(-1, -1)
                                                     : QPointF((local.x() - image.left()) / image.width(),
                                                               (local.y() - image.top()) / image.height());
    mState->ProjectWorkspace->GetDebugPanelOrNull()->InspectPixel(position);
    return true;
#else
    static_cast<void>(globalPosition);
    return false;
#endif
}
bool PreviewViewport::pickRayPathPixel(QPointF globalPosition)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mRayPaths.isNull() == true || mRayPathWorkspaceOrNull == nullptr ||
        mRayPaths->GetStage() != RayPathInspectionStage::PickingPixel ||
        mRayPathWorkspaceOrNull->GetPreviewSourceOrNull() != Preview_)
    {
        return false;
    }
    // The graph output fills the letterboxed frame, as both presentation paths show it.
    const QRect frame = mState->FrameLayoutOrNull->GetFrameRectangle();
    const QPointF local = QPointF(mapFromGlobal(globalPosition.toPoint())) - QPointF(frame.topLeft());
    if (frame.isEmpty() == true || local.x() < 0 || local.y() < 0 || local.x() >= frame.width() ||
        local.y() >= frame.height())
    {
        return true;
    }
    static_cast<void>(mRayPaths->PickPixel(
        {static_cast<float32>(local.x() / frame.width()), static_cast<float32>(local.y() / frame.height())}));
    return true;
#else
    static_cast<void>(globalPosition);
    return false;
#endif
}
QAction& PreviewViewport::GetFocusPickAction() noexcept
{
    LUDUS_ASSERT(mState->FocusPickActionOrNull != nullptr);
    return *mState->FocusPickActionOrNull;
}
QAction& PreviewViewport::GetStartViewSaveAction() noexcept
{
    LUDUS_ASSERT(mState->StartViewSaveActionOrNull != nullptr);
    return *mState->StartViewSaveActionOrNull;
}
void PreviewViewport::SetTerrainActions()
{
    LUDUS_REQUIRE(mState->AddTerrainActionOrNull == nullptr);
    mState->AddTerrainActionOrNull = new QAction(QStringLiteral("Add Terrain…"), this);
    mState->AddTerrainActionOrNull->setObjectName(QStringLiteral("viewportAddTerrain"));
    mState->EditTerrainActionOrNull = new QAction(QStringLiteral("Edit Terrain…"), this);
    mState->EditTerrainActionOrNull->setObjectName(QStringLiteral("viewportEditTerrain"));
    mState->EditTerrainActionOrNull->setToolTip(
        QStringLiteral("Open the selected terrain as a draft to change and apply."));
    // An editing command: it stays beside the object tool instead of being the first to overflow.
    InsertCommand(*mState->ControlsOrNull,
                  mState->FrameAllActionOrNull,
                  *mState->EditTerrainActionOrNull,
                  QStringLiteral("viewportEditTerrainButton"));
    mState->PaintFoliageActionOrNull = new QAction(QStringLiteral("Paint Foliage…"), this);
    mState->PaintFoliageActionOrNull->setObjectName(QStringLiteral("viewportPaintFoliage"));
    mState->PaintFoliageActionOrNull->setToolTip(
        QStringLiteral("Paint, erase and inspect plants on the selected terrain."));
    InsertCommand(*mState->ControlsOrNull,
                  mState->FrameAllActionOrNull,
                  *mState->PaintFoliageActionOrNull,
                  QStringLiteral("viewportPaintFoliageButton"));
    mState->TerrainLabelOrNull = new QLabel(this);
    mState->TerrainLabelOrNull->setObjectName(QStringLiteral("viewportTerrainLabel"));
    mState->Layout->insertWidget(1, mState->TerrainLabelOrNull);
    mState->TerrainLabelOrNull->hide();
}
QAction& PreviewViewport::GetAddTerrainAction() noexcept
{
    LUDUS_REQUIRE(mState->AddTerrainActionOrNull != nullptr);
    return *mState->AddTerrainActionOrNull;
}
QAction& PreviewViewport::GetEditTerrainAction() noexcept
{
    LUDUS_REQUIRE(mState->EditTerrainActionOrNull != nullptr);
    return *mState->EditTerrainActionOrNull;
}
QAction& PreviewViewport::GetPaintFoliageAction() noexcept
{
    LUDUS_REQUIRE(mState->PaintFoliageActionOrNull != nullptr);
    return *mState->PaintFoliageActionOrNull;
}
void PreviewViewport::SetTerrainLabel(const QString& text)
{
    if (mState->TerrainLabelOrNull != nullptr)
    {
        mState->TerrainLabelOrNull->setText(text);
        mState->TerrainLabelOrNull->setVisible(text.isEmpty() == false);
    }
}
bool PreviewViewport::SaveScreenshot(const QString& path, QString& outError)
{
    if (mState->IsTakingScreenshot == true)
    {
        outError = QStringLiteral("The previous screenshot is still being read from the viewport.");
        return false;
    }
    const QString noFrame = QStringLiteral("The viewport shows no rendered image yet. Open a World with a scene, "
                                           "wait for its first frame, then save the screenshot again.");
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    static_cast<void>(path);
    static_cast<void>(noFrame);
    outError = QStringLiteral("The browser editor cannot read its viewport canvas back, so it cannot save "
                              "screenshots. Use the native editor.");
    return false;
#elif defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->MessageOrNull != nullptr && mState->MessageOrNull->isHidden() == false)
    {
        outError = noFrame;
        return false;
    }
    QImage image;
    if (mState->Window != nullptr)
    {
        if (mState->CpuWrapperOrNull != nullptr && mState->ProjectGraph.isNull() == false)
        {
            image = mState->ProjectGraph->GetImage();
        }
        else if (mState->Active >= 0 && mState->Item != nullptr)
        {
            const rhi::NativeTextureInfo& frame = mState->Frames[mState->Active].Read.Image;
            ViewportScreenshotGrab grab;
            if (ComputeViewportScreenshotGrab(mState->Item->size(),
                                              mState->getActiveFrameRectangle(),
                                              QSize(static_cast<int32>(frame.Width), static_cast<int32>(frame.Height)),
                                              grab) == false)
            {
                outError = noFrame;
                return false;
            }
            QSharedPointer<QQuickItemGrabResult> result = mState->Item->grabToImage(
                GetViewportScreenshotGrabSize(grab, mState->Window->effectiveDevicePixelRatio()));
            if (result.isNull() == true)
            {
                outError = QStringLiteral("The viewport is hidden, so its frame cannot be read back. Show the "
                                          "viewport, then save the screenshot again.");
                return false;
            }
            const QQuickItemGrabResult* pending = result.data();
            connect(result.data(), &QQuickItemGrabResult::ready, this, [this, pending]() {
                if (mState->ScreenshotGrab.data() != pending)
                {
                    return;
                }
                const QImage frameImage =
                    CropViewportScreenshot(mState->ScreenshotGrab->image(), mState->ScreenshotGeometry);
                mState->ScreenshotGrab.reset();
                mState->ScreenshotTimeout.stop();
                mState->IsTakingScreenshot = false;
                if (frameImage.isNull() == true)
                {
                    failScreenshot(QStringLiteral("Qt Quick could not read the viewport's frame back."));
                    return;
                }
                finishScreenshot(frameImage);
            });
            mState->ScreenshotGrab = Move(result);
            mState->ScreenshotGeometry = grab;
            mState->ScreenshotRequestPath = path;
            mState->ScreenshotError.clear();
            mState->IsTakingScreenshot = true;
            mState->ScreenshotTimeout.start();
            return true;
        }
    }
    else if (mState->CanvasOrNull != nullptr)
    {
        image = mState->CanvasOrNull->GetImage();
    }
    else if (mState->GraphViewOrNull != nullptr && mState->GraphViewOrNull->isHidden() == false)
    {
        image = mState->GraphViewOrNull->GetImage();
    }
    if (image.isNull() == true)
    {
        outError = noFrame;
        return false;
    }
    mState->ScreenshotRequestPath = path;
    mState->ScreenshotError.clear();
    finishScreenshot(image);
    return true;
#else
    static_cast<void>(path);
    outError = noFrame;
    return false;
#endif
}
bool PreviewViewport::IsTakingScreenshot() const noexcept
{
    return mState->IsTakingScreenshot;
}
const QString& PreviewViewport::GetScreenshotPath() const noexcept
{
    return mState->ScreenshotPath;
}
const QString& PreviewViewport::GetScreenshotError() const noexcept
{
    return mState->ScreenshotError;
}
void PreviewViewport::finishScreenshot(const QImage& image)
{
    const QImage opaque = MakeOpaqueViewportImage(image, VIEWPORT_BACKGROUND);
    const bool isInteractive = mState->ScreenshotRequestPath.isEmpty() == true;
    QString path = isInteractive == true ? askScreenshotPath() : mState->ScreenshotRequestPath;
    while (path.isEmpty() == false)
    {
        QString error;
        if (WriteViewportScreenshot(path, opaque, error) == true)
        {
            mState->ScreenshotPath = path;
            if (isInteractive == true)
            {
                QSettings().setValue(QStringLiteral("viewport/screenshotDirectory"), QFileInfo(path).absolutePath());
            }
            return;
        }
        mState->ScreenshotError = error;
        if (isInteractive == false)
        {
            return;
        }
        QMessageBox problem(QMessageBox::Warning, QStringLiteral("Save screenshot"), error, QMessageBox::Cancel, this);
        QPushButton* chooseAnother =
            problem.addButton(QStringLiteral("Choose another location…"), QMessageBox::AcceptRole);
        problem.setDefaultButton(QMessageBox::Cancel);
        static_cast<void>(problem.exec());
        if (problem.clickedButton() != chooseAnother)
        {
            return;
        }
        mState->ScreenshotError.clear();
        path = askScreenshotPath();
    }
}
void PreviewViewport::failScreenshot(const QString& error)
{
    mState->ScreenshotError = error;
    if (mState->ScreenshotRequestPath.isEmpty() == true)
    {
        QMessageBox::warning(this, QStringLiteral("Save screenshot"), error);
    }
}
QString PreviewViewport::askScreenshotPath()
{
    QString directory = QSettings().value(QStringLiteral("viewport/screenshotDirectory")).toString();
    if (directory.isEmpty() == true || QFileInfo(directory).isDir() == false)
    {
        directory = QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    }
    QString path = QFileDialog::getSaveFileName(
        this,
        QStringLiteral("Save viewport screenshot"),
        QDir(directory).filePath(MakeViewportScreenshotFileName(QDateTime::currentDateTime())),
        QStringLiteral("PNG image (*.png)"));
    if (path.isEmpty() == false && QFileInfo(path).suffix().isEmpty() == true)
    {
        path += QStringLiteral(".png");
    }
    return path;
}
void PreviewViewport::HoldFrame()
{
    mState->CanShowEditFrames = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull != nullptr)
    {
        mState->GraphViewOrNull->SetCanPresent(false);
    }
#endif
}
void PreviewViewport::ShowFrame()
{
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->MessageOrNull->hide();
    mState->BrowserOrNull->ShowFrame();
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    // A manually gated import may present only after its catalog is committed.
    // Once admitted, also retry frames that arrived while both slots were leased.
    mState->CanShowEditFrames = true;
    if (mState->GraphViewOrNull == nullptr || mState->Window != nullptr)
    {
        mState->showFrame();
    }
    else
    {
        mState->GraphViewOrNull->SetCanPresent(true);
    }
#endif
}
bool PreviewViewport::HasRetainedGraphFrame() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mState->GraphViewOrNull != nullptr &&
           ((mState->Window != nullptr && (mState->Active >= 0 || mState->CpuWrapperOrNull != nullptr)) ||
            mState->GraphViewOrNull->GetImage().isNull() == false);
#else
    return false;
#endif
}
uint64 PreviewViewport::GetPresentedGraphFrameSerial() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->ProjectGraph.isNull() == false && mState->Source == &mState->ProjectGraph->GetDisplayFrames() &&
        mState->Active >= 0)
    {
        return mState->Frames[mState->Active].Read.Token;
    }
#endif
    return 0;
}
void PreviewViewport::ClearFrame(const QString& text)
{
    mState->SetPresentedLighting({});
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->BrowserOrNull->ClearFrame();
    mState->BrowserOrNull->hide();
    mState->BrowserOrNull->PublishPrompt(text);
    mState->MessageOrNull->show();
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mState->clearFrames();
    if (mState->GraphViewOrNull != nullptr)
    {
        mState->GraphViewOrNull->ClearFrame();
        if (Preview_->Scene().Identity.isEmpty() == true)
        {
            mState->GraphViewOrNull->hide();
        }
    }
#endif
    mState->MessageOrNull->SetPrompt(text);
    if (Preview_->Scene().Identity.isEmpty() == true)
    {
        mState->MessageOrNull->show();
        mState->MessageOrNull->update();
    }
}
QString PreviewViewport::GetStatisticsText() const
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull != nullptr && mState->Window == nullptr)
    {
        return mState->GraphViewOrNull->GetStatisticsText();
    }
#endif
    return mState->StatisticsText;
}
QString PreviewViewport::GetShaderStatusText() const
{
    return mState->ShaderStatusText;
}
PreviewShaderReload* PreviewViewport::GetShaderReloadOrNull() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mState->ShaderReloadOrNull;
#else
    return nullptr;
#endif
}
void PreviewViewport::showFlySpeedStatus()
{
    mState->ShaderStatusText = FormatFlySpeedStatus(Preview_->GetFlySpeed());
    mState->HasShaderError = false;
    mState->applyShaderStatus();
    mIsShowingFlySpeedStatus = true;
    mFlySpeedStatusTimer.start();
}
void PreviewViewport::clearFlySpeedStatus()
{
    mFlySpeedStatusTimer.stop();
    if (mIsShowingFlySpeedStatus == false)
    {
        return;
    }
    mIsShowingFlySpeedStatus = false;
    mState->ShaderStatusText.clear();
    mState->HasShaderError = false;
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mIsShowingRayPathStatus == true && mRayPaths.isNull() == false)
    {
        mState->ShaderStatusText = mRayPaths->GetStatus();
    }
    else if (mState->ShaderReloadOrNull != nullptr)
    {
        updateShaderStatus();
        return;
    }
#endif
    mState->applyShaderStatus();
}
void PreviewViewport::updateShaderStatus()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const PreviewShaderReload* reload = mState->ShaderReloadOrNull;
    mState->ShaderStatusText = reload->GetStatusText();
    mState->HasShaderError = reload->HasError();
    mState->applyShaderStatus();
    // The overlay shortens long lines to the viewport; the toggle's tooltip keeps the whole error.
    QToolButton* liveShaders = findChild<QToolButton*>(QStringLiteral("viewportLiveShaders"));
    if (liveShaders != nullptr && liveShaders->defaultAction() != nullptr)
    {
        liveShaders->defaultAction()->setToolTip(mState->HasShaderError == true ? mState->ShaderStatusText
                                                                                : GetLiveShadersToolTip());
    }
#endif
}
void PreviewViewport::updateStatistics()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull != nullptr)
    {
        mState->GraphViewOrNull->SetStatisticsVisible(Preview_->IsStatisticsVisible());
        if (GetPresentation() == ViewportPresentation::SharedDevice)
        {
            const foundation::uint64 nowNanoseconds = foundation::time::Now().Nanoseconds;
            const bool isVisible = Preview_->IsStatisticsVisible();
            mState->StatisticsText = isVisible == true
                                         ? FormatGraphViewportStatistics(mState->ProjectGraph->GetStatistics(),
                                                                         Preview_->GetStatistics(),
                                                                         nowNanoseconds)
                                         : QString();
            mState->StatisticsCompactText =
                isVisible == true ? FormatCompactGraphViewportStatistics(mState->ProjectGraph->GetStatistics(),
                                                                         Preview_->GetStatistics(),
                                                                         nowNanoseconds)
                                  : QString();
            mState->StatisticsSummary =
                isVisible == true ? FormatGraphViewportStatisticsSummary(mState->ProjectGraph->GetStatistics(),
                                                                         Preview_->GetStatistics(),
                                                                         nowNanoseconds)
                                  : QString();
            mState->StatisticsBars =
                isVisible == true ? MakeViewportPassBars(Preview_->GetStatistics()) : ViewportPassBars{};
            mState->applyStatistics();
        }
        return;
    }
#endif
    const bool isVisible = Preview_->IsStatisticsVisible();
    const QString text = isVisible == true ? FormatViewportStatistics(Preview_->GetStatistics()) : QString();
    if (text == mState->StatisticsText)
    {
        return;
    }
    mState->StatisticsText = text;
    mState->StatisticsCompactText =
        isVisible == true ? FormatCompactViewportStatistics(Preview_->GetStatistics()) : QString();
    mState->StatisticsSummary =
        isVisible == true ? FormatViewportStatisticsSummary(Preview_->GetStatistics()) : QString();
    mState->StatisticsBars = isVisible == true ? MakeViewportPassBars(Preview_->GetStatistics()) : ViewportPassBars{};
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->applyShaderStatus();
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    mState->applyStatistics();
#endif
}
bool PreviewViewport::eventFilter(QObject* watched, QEvent* event)
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (watched == mState->GraphViewOrNull && event->type() == QEvent::Resize)
    {
        mObjectInteraction->Cancel();
        resizeSurface();
    }
    if (watched == mState->MessageOrNull && (event->type() == QEvent::Show || event->type() == QEvent::Hide))
    {
        mState->applyOrientation();
    }
    if (watched == mState->Window)
    {
        switch (event->type())
        {
            case QEvent::ContextMenu:
                contextMenuEvent(static_cast<QContextMenuEvent*>(event));
                return event->isAccepted();
            case QEvent::MouseButtonPress:
                mousePressEvent(static_cast<QMouseEvent*>(event));
                return true;
            case QEvent::MouseButtonRelease:
                mouseReleaseEvent(static_cast<QMouseEvent*>(event));
                return true;
            case QEvent::KeyPress:
                keyPressEvent(static_cast<QKeyEvent*>(event));
                return event->isAccepted();
            case QEvent::KeyRelease:
                keyReleaseEvent(static_cast<QKeyEvent*>(event));
                return event->isAccepted();
            case QEvent::FocusOut:
                if (QApplication::focusWidget() != this)
                {
                    stopNavigation();
                }
                break;
            case QEvent::UngrabMouse:
            case QEvent::Hide:
                stopNavigation();
                break;
            case QEvent::Resize:
                mObjectInteraction->Cancel();
                break;
            case QEvent::MouseMove:
                mouseMoveEvent(static_cast<QMouseEvent*>(event));
                return true;
            case QEvent::Leave:
                leaveEvent(event);
                break;
            case QEvent::MouseButtonDblClick: {
                // QWidget routes double-clicks to mousePressEvent. The embedded QQuickWindow needs forwarding.
                QMouseEvent* mouseEvent = static_cast<QMouseEvent*>(event);
                if (mouseEvent->button() == Qt::LeftButton && mouseEvent->buttons() == Qt::LeftButton &&
                    mouseEvent->modifiers() == Qt::NoModifier)
                {
                    mousePressEvent(mouseEvent);
                    return true;
                }
                event->ignore();
                return false;
            }
            case QEvent::Wheel:
                wheelEvent(static_cast<QWheelEvent*>(event));
                return true;
            case QEvent::Show:
                mState->noteWindowShown();
                break;
#    if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
            case QEvent::DevicePixelRatioChange:
                // Thanks to Tobias Persson, "DPI-aware IMGUI", Our Machinery, "Windows API":
                // refresh per-window scale even when the viewport keeps its logical size.
                // https://ruby0x1.github.io/machinery_blog_archive/post/dpi-aware-imgui/index.html#windows-api
                mObjectInteraction->Cancel();
                resizeSurface();
                break;
#    endif
            default:
                break;
        }
    }
    if (watched == mState->Container && event->type() == QEvent::Hide)
    {
        mState->releaseHiddenSurface();
    }
#endif
    if (event->type() == QEvent::WindowDeactivate)
    {
        stopNavigation();
    }
    return QWidget::eventFilter(watched, event);
}
foundation::float32 PreviewViewport::getDrawableHeight() const noexcept
{
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    return static_cast<foundation::float32>(mState->BrowserOrNull->height());
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->GraphViewOrNull != nullptr && mState->Window == nullptr)
    {
        return static_cast<foundation::float32>(mState->GraphViewOrNull->height());
    }
    if (mState->Window != nullptr)
    {
        return static_cast<foundation::float32>(mState->Window->height());
    }
    if (mState->CanvasOrNull != nullptr)
    {
        return static_cast<foundation::float32>(mState->CanvasOrNull->height());
    }
#endif
    return static_cast<foundation::float32>(height());
}
QSize PreviewViewport::GetDrawableSize() const noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const ViewportSize size = GetViewportSizePreset(Preview_->GetViewportSize());
    if (mState->CanvasOrNull != nullptr)
    {
        return ComputeViewportDrawableSize(size,
                                           mState->CanvasOrNull->size(),
                                           mState->CanvasOrNull->devicePixelRatioF());
    }
    if (mState->Window != nullptr)
    {
        return ComputeViewportDrawableSize(size, mState->Window->size(), mState->Window->devicePixelRatio());
    }
#endif
    return {};
}
void PreviewViewport::resizeSurface()
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->CanvasOrNull != nullptr)
    {
        // RenderPreview recreates the offscreen targets when the requested size changes.
        const float64 pixelRatio = mState->CanvasOrNull->devicePixelRatioF();
        const QSize drawable = GetDrawableSize();
        mFrameSource->Resize(drawable.width(), drawable.height(), static_cast<float32>(pixelRatio));
        mState->applyOverlays();
        return;
    }
    if (mState->Window != nullptr && mState->Item != nullptr)
    {
        const float64 pixelRatio = mState->Window->devicePixelRatio();
        const QSize drawable = GetDrawableSize();
        if (mState->ProjectGraph.isNull() == false && mFrameSource == &mState->ProjectGraph->GetDisplayFrames())
        {
            Preview_->Resize(drawable.width(), drawable.height());
        }
        mFrameSource->Resize(drawable.width(), drawable.height(), static_cast<float32>(pixelRatio));
        mState->Item->setSize(QSizeF(mState->Window->size()));
        if (mState->ObjectOverlayOrNull != nullptr)
        {
            mState->ObjectOverlayOrNull->setSize(mState->Window->size());
            mState->ObjectOverlayOrNull->update();
        }
        mState->Item->update();
        mState->applyShaderStatus();
    }
    else if (mState->GraphViewOrNull != nullptr)
    {
        const ViewportSize size = GetViewportSizePreset(Preview_->GetViewportSize());
        const QSize drawable = ComputeViewportDrawableSize(size,
                                                           mState->GraphViewOrNull->size(),
                                                           mState->GraphViewOrNull->devicePixelRatioF());
        Preview_->Resize(drawable.width(), drawable.height());
    }
#endif
}
void PreviewViewport::setRenderPresentationVisible(bool isVisible) noexcept
{
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    if (mState->Preview.isNull() == false)
    {
        mState->Preview->SetPresentationVisible(isVisible);
    }
#else
    static_cast<void>(isVisible);
#endif
}

void PreviewViewport::applyViewportSize()
{
    const foundation::usize index = Preview_->GetViewportSize();
    if (index == mAppliedViewportSize || mState->FrameLayoutOrNull == nullptr)
    {
        return;
    }
    mAppliedViewportSize = index;
    mObjectInteraction->Cancel();
    const ViewportSize size = GetViewportSizePreset(index);
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    mState->BrowserOrNull->SetFixedDrawableSize(
        size.Kind == ViewportSizeKind::Fixed ? ComputeViewportDrawableSize(size, {}, 1) : QSize());
#endif
    mState->FrameLayoutOrNull->SetSize(size);
    // A fixed size may keep the frame's shape, so its drawable changes without a resize.
    resizeSurface();
    update();
}
void PreviewViewport::paintEvent(QPaintEvent*)
{
    const ViewportSizeKind kind = GetViewportSizePreset(mAppliedViewportSize).Kind;
    if (kind == ViewportSizeKind::Fill || kind == ViewportSizeKind::Logical || mState->FrameLayoutOrNull == nullptr)
    {
        return;
    }
    // The bars beside a letterboxed frame belong to the viewport, not to the surrounding panel.
    QPainter painter(this);
    painter.fillRect(mState->FrameLayoutOrNull->geometry(), QColor::fromRgb(VIEWPORT_BACKGROUND));
    painter.setPen(QColor::fromRgb(FRAME_OUTLINE));
    painter.drawRect(mState->FrameLayoutOrNull->GetFrameRectangle().adjusted(-1, -1, 0, 0));
}
bool PreviewViewport::CanPresent() noexcept
{
    return GetPresentation() != ViewportPresentation::Unavailable;
}
ViewportPresentation PreviewViewport::GetPresentation() noexcept
{
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    return ViewportPresentation::BrowserCanvas;
#endif
#if defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    const QString viewportMode = qEnvironmentVariable("LUDUS_EDITOR_VIEWPORT");
    if (viewportMode == QStringLiteral("disabled"))
    {
        return ViewportPresentation::Unavailable;
    }
    const QString platform = QGuiApplication::platformName();
#    if defined(Q_OS_MACOS)
    return platform == QStringLiteral("cocoa") ? ViewportPresentation::SharedDevice : ViewportPresentation::Unavailable;
#    elif defined(Q_OS_WIN)
    return platform == QStringLiteral("windows") ? ViewportPresentation::SharedDevice
                                                 : ViewportPresentation::Unavailable;
#    else
    if (viewportMode == QStringLiteral("offscreen"))
    {
        return ViewportPresentation::OffscreenReadback;
    }
    const bool isDesktopDisplay = platform == QStringLiteral("xcb") || platform.startsWith(QStringLiteral("wayland"));
    if (isDesktopDisplay == false)
    {
        return ViewportPresentation::Unavailable;
    }
    // The editor creates the Vulkan device and Qt Quick adopts it, so every Qt 6
    // release shares GPU textures; readback remains the fallback when that fails.
    return ViewportPresentation::SharedDevice;
#    endif
#else
    return ViewportPresentation::Unavailable;
#endif
}
WorldLightingFrame PreviewViewport::GetPresentedWorldLightingFrame() const
{
    return mState->PresentedWorldLighting;
}

uint64 PreviewViewport::PresentedFrames() const noexcept
{
#if defined(LUDUS_EDITOR_BROWSER_PREVIEW)
    return mState->BrowserOrNull->GetPresentedFrames();
#elif defined(LUDUS_EDITOR_NATIVE_PREVIEW)
    return mState->GraphViewOrNull != nullptr && mState->Window == nullptr
               ? mState->GraphViewOrNull->GetPresentedFrames()
               : mState->Presented;
#else
    return mState->Presented;
#endif
}
} // namespace ludus::editor
