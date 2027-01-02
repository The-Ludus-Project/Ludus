#include "internal/editor_style.h"
#include "design_tokens.h"
#include "internal/editor_icons.h"
#include "internal/path_text.h"
#include "internal/tab_modified.h"
#include "internal/theme_fonts.h"
#include "internal/theme_preferences.h"
#include "internal/tooltip_text.h"

#include <ludus/foundation/base/types.h>

#include <algorithm>
#include <cmath>

#include <QAbstractItemView>
#include <QAbstractScrollArea>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDockWidget>
#include <QFontMetrics>
#include <QFontMetricsF>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QList>
#include <QMainWindow>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QStyleFactory>
#include <QStyleOption>
#include <QTabBar>
#include <QTabWidget>
#include <QTextEdit>
#include <QToolBar>
#include <QToolButton>

namespace ludus::editor
{
namespace
{
/// Control edge and focus ring widths, in logical pixels; high contrast thickens both.
constexpr int CONTROL_EDGE_WIDTH = 1;
constexpr int HIGH_CONTRAST_CONTROL_EDGE_WIDTH = 2;
constexpr int FOCUS_RING_WIDTH = 2;
constexpr int HIGH_CONTRAST_FOCUS_RING_WIDTH = 3;
/// Padding between a control's edge and its content, in logical pixels.
/// Push buttons and fields share their vertical padding, so a button and a field in one row are the same height.
constexpr int BUTTON_PADDING_VERTICAL = 4;
constexpr int BUTTON_PADDING_HORIZONTAL = 12;
/// Half the extra-small step above and below a compact button's label: with the edge, a compact button is the label
/// height plus the extra-small step plus both edges, on every platform.
constexpr int COMPACT_BUTTON_PADDING_VERTICAL = design::SPACING_EXTRA_SMALL / 2;
constexpr int COMPACT_BUTTON_PADDING_HORIZONTAL = 8;
constexpr int INPUT_PADDING = 4;
constexpr int COMBO_ARROW_PADDING = 20;

/// Drop-down and branch chevron: the width of its two strokes and the pen weight, in logical pixels. The platform
/// style would size its own arrow, which comes out oversized on macOS, so every arrow is drawn from these.
constexpr qreal CHEVRON_SPAN = 8.0;
constexpr qreal CHEVRON_STROKE = 1.5;
constexpr int CHEVRON_POINT_COUNT = 3;
/// Quarter turns that rotate a downward chevron to each direction, in degrees.
constexpr qreal CHEVRON_UP_DEGREES = 180.0;
constexpr qreal CHEVRON_LEFT_DEGREES = 90.0;
constexpr qreal CHEVRON_RIGHT_DEGREES = -90.0;
constexpr int TAB_PADDING_VERTICAL = 6;
constexpr int TAB_PADDING_HORIZONTAL = 12;
constexpr int TAB_UNDERLINE_WIDTH = 2;
/// The square a tab's close button takes, the cross drawn in it and the unsaved-changes dot that stands in for it, in
/// logical pixels.
constexpr int TAB_CLOSE_BUTTON_SIZE = design::SPACING_LARGE;
constexpr qreal TAB_CLOSE_CROSS_SPAN = 7.0;
constexpr qreal TAB_CLOSE_CROSS_STROKE = 1.5;
constexpr qreal TAB_MODIFIED_DOT_DIAMETER = 8.0;
constexpr int DOCK_TITLE_PADDING = 6;
/// Space between a dock tab's icon and its text, and around an icon-only tab's icon.
constexpr int TAB_ICON_GAP = 6;
constexpr int ICON_ONLY_TAB_PADDING = 8;
constexpr int TOOL_BUTTON_PADDING = 4;
/// Room a menu button reserves at its right edge for the drop-down chevron, in logical pixels: the label is centred in
/// what remains, so the chevron never lands on the last letters.
constexpr int TOOL_BUTTON_MENU_INDICATOR_WIDTH = 16;
constexpr int HEADER_PADDING = 4;
constexpr int TOOL_BAR_SPACING = design::SPACING_EXTRA_SMALL;
constexpr int SEPARATOR_EXTENT = 4;
/// Height of the rule a toolbar separator draws between groups, in logical pixels.
constexpr int TOOL_BAR_SEPARATOR_LENGTH = design::SPACING_LARGE;
constexpr qreal HALF = 0.5;
/// Window lightness (of 255) below which the application palette counts as dark.
constexpr int DARK_LIGHTNESS_LIMIT = 128;
/// Gap between a check box and its label, in logical pixels.
constexpr int CHECK_LABEL_SPACING = design::SPACING_SMALL;
/// The tick of a checked box, as fractions of the box: the short stroke down from the left, then the long one up.
constexpr qreal TICK_START_X = 0.27;
constexpr qreal TICK_START_Y = 0.52;
constexpr qreal TICK_CORNER_X = 0.43;
constexpr qreal TICK_CORNER_Y = 0.68;
constexpr qreal TICK_END_X = 0.74;
constexpr qreal TICK_END_Y = 0.34;
/// The bar of a partially checked box runs between these fractions of the box width.
constexpr qreal PARTIAL_BAR_START = 0.28;
constexpr qreal PARTIAL_BAR_END = 0.72;
/// A group box is a flat section: a rule, then this space above its title and this space below it.
constexpr int GROUP_TITLE_SPACE_ABOVE = design::SPACING_MEDIUM;
constexpr int GROUP_TITLE_SPACE_BELOW = design::SPACING_SMALL;
const char* const STYLE_OBJECT_NAME = "LudusEditorStyle";
const char* const VISUAL_ROLE_PROPERTY = "visualRole";
const char* const SEGMENT_POSITION_PROPERTY = "segmentPosition";
const char* const DENSITY_PROPERTY = "density";
const char* const SECONDARY_LABEL_MARKER = "ludusSecondaryLabel";
/// A menu with a state column: the room around and between its columns, in logical pixels. The state mark is a check
/// box's size, so a switch in a menu looks like a switch anywhere else.
constexpr int MENU_ITEM_PADDING_HORIZONTAL = design::SPACING_SMALL;
constexpr int MENU_ITEM_PADDING_VERTICAL = design::SPACING_EXTRA_SMALL;
constexpr int MENU_COLUMN_GAP = design::SPACING_SMALL;
constexpr int MENU_SEPARATOR_HEIGHT = design::SPACING_SMALL;
/// Gap between a thin scroll bar's handle and the long edges of the bar, in logical pixels.
constexpr qreal SCROLL_HANDLE_INSET = 2.0;

foundation::int32 ComputeTextAdvancePaddingPixels(const QFontMetrics& fontMetrics, const QString& text) noexcept
{
    const foundation::int32 inkWidthPixels = fontMetrics.boundingRect(text).width();
    const foundation::int32 advanceWidthPixels = fontMetrics.horizontalAdvance(text);
    return advanceWidthPixels > inkWidthPixels ? advanceWidthPixels - inkWidthPixels : 0;
}

/// One part of a thin scroll bar: the groove is the whole bar, the arrow buttons take no room, and the handle's
/// length follows the visible share of the content, never shorter than minimumLength.
QRect ComputeThinScrollBarPart(const QStyleOptionSlider& bar, QStyle::SubControl part, int minimumLength)
{
    const bool isHorizontal = bar.orientation == Qt::Horizontal;
    const QRect& groove = bar.rect;
    const int grooveLength = isHorizontal == true ? groove.width() : groove.height();
    const foundation::int64 range = static_cast<foundation::int64>(bar.maximum) - bar.minimum;
    int handleLength = grooveLength;
    if (range > 0)
    {
        const foundation::int64 total = range + bar.pageStep;
        handleLength = total > 0 ? static_cast<int>(static_cast<foundation::int64>(grooveLength) * bar.pageStep / total)
                                 : grooveLength;
    }
    handleLength = std::clamp(handleLength, std::min(minimumLength, grooveLength), grooveLength);
    const int handleStart = QStyle::sliderPositionFromValue(bar.minimum,
                                                            bar.maximum,
                                                            bar.sliderPosition,
                                                            grooveLength - handleLength,
                                                            bar.upsideDown);
    const auto span = [&](int start, int length) {
        return isHorizontal == true ? QRect(groove.left() + start, groove.top(), length, groove.height())
                                    : QRect(groove.left(), groove.top() + start, groove.width(), length);
    };
    switch (part)
    {
        case QStyle::SC_ScrollBarGroove:
            return groove;
        case QStyle::SC_ScrollBarSlider:
            return QStyle::visualRect(bar.direction, groove, span(handleStart, handleLength));
        case QStyle::SC_ScrollBarSubPage:
            return QStyle::visualRect(bar.direction, groove, span(0, handleStart));
        case QStyle::SC_ScrollBarAddPage:
            return QStyle::visualRect(bar.direction,
                                      groove,
                                      span(handleStart + handleLength, grooveLength - handleStart - handleLength));
        default:
            return {};
    }
}

QColor Token(design::ThemeColour role, bool isDark, bool isHighContrast)
{
    return QColor::fromRgb(design::GetThemeArgb(role, isDark, isHighContrast));
}

bool IsDarkPalette(const QPalette& palette)
{
    return palette.color(QPalette::Window).lightness() < DARK_LIGHTNESS_LIMIT;
}

/// Whether the editor paints this push button's bevel and label itself: every framed push button. Flat buttons and
/// command links keep the platform look.
bool IsStyledPushButton(const QStyleOptionButton* buttonOrNull)
{
    return buttonOrNull != nullptr && buttonOrNull->features.testFlag(QStyleOptionButton::Flat) == false &&
           buttonOrNull->features.testFlag(QStyleOptionButton::CommandLinkButton) == false;
}

bool HasProperty(const QWidget* widgetOrNull, const char* name, const char* value)
{
    return widgetOrNull != nullptr && widgetOrNull->property(name).toString() == QLatin1String(value);
}

/// Whether the button is the default of a dialog, the one Return presses.
bool IsDefaultButton(const QStyleOptionButton* buttonOrNull)
{
    return buttonOrNull != nullptr && buttonOrNull->features.testFlag(QStyleOptionButton::DefaultButton);
}

/// Whether a button takes the accent fill: the declared primary action, or the default button of a dialog that shows
/// none. Qt moves the default to the button with keyboard focus, so filling both would light up two buttons.
// Thanks to Rune Madsen, "Figure and ground", Programming Design Systems: an interface that fails to emphasize its
// important button is a figure and ground problem. https://programmingdesignsystems.com/shape/figure-and-ground/
// Ludus applies it as one filled button per dialog.
bool IsPrimaryAction(const QStyleOptionButton* buttonOrNull, const QWidget* widgetOrNull)
{
    if (HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "primary") == true)
    {
        return true;
    }
    if (IsDefaultButton(buttonOrNull) == false)
    {
        return false;
    }
    const QDialog* dialogOrNull =
        widgetOrNull == nullptr ? nullptr : qobject_cast<const QDialog*>(widgetOrNull->window());
    if (dialogOrNull == nullptr)
    {
        return true;
    }
    const QList<QPushButton*> buttons = dialogOrNull->findChildren<QPushButton*>();
    for (const QPushButton* button : buttons)
    {
        if (HasProperty(button, VISUAL_ROLE_PROPERTY, "primary") == true && button->isVisibleTo(dialogOrNull) == true)
        {
            return false;
        }
    }
    return true;
}

/// Whether tab is the north or south tab of a tab bar or tab widget, the ones the editor draws itself.
bool IsHorizontalTab(const QStyleOptionTab* tabOrNull)
{
    return tabOrNull != nullptr &&
           (tabOrNull->shape == QTabBar::RoundedNorth || tabOrNull->shape == QTabBar::TriangularNorth ||
            tabOrNull->shape == QTabBar::RoundedSouth || tabOrNull->shape == QTabBar::TriangularSouth);
}

/// The tab widget that frames its pages when widget is it, or is its tab bar: tabs above a bordered pane, not the
/// document mode strip that has no frame of its own. Null for any other widget.
const QTabWidget* FindFramedTabWidgetOrNull(const QWidget* widgetOrNull)
{
    const QTabWidget* tabsOrNull = qobject_cast<const QTabWidget*>(widgetOrNull);
    if (tabsOrNull == nullptr && widgetOrNull != nullptr && qobject_cast<const QTabBar*>(widgetOrNull) != nullptr)
    {
        tabsOrNull = qobject_cast<const QTabWidget*>(widgetOrNull->parentWidget());
    }
    return tabsOrNull != nullptr && tabsOrNull->documentMode() == false &&
                   tabsOrNull->tabPosition() == QTabWidget::North
               ? tabsOrNull
               : nullptr;
}

/// The index of the tab whose close button is button, or -1 when button is not a tab bar's close button.
int FindCloseButtonTab(const QWidget* buttonOrNull)
{
    const QTabBar* tabBarOrNull =
        buttonOrNull != nullptr ? qobject_cast<const QTabBar*>(buttonOrNull->parentWidget()) : nullptr;
    if (tabBarOrNull == nullptr)
    {
        return -1;
    }
    for (int index = 0; index < tabBarOrNull->count(); ++index)
    {
        if (tabBarOrNull->tabButton(index, QTabBar::RightSide) == buttonOrNull ||
            tabBarOrNull->tabButton(index, QTabBar::LeftSide) == buttonOrNull)
        {
            return index;
        }
    }
    return -1;
}

/// Whether the pointer rests on tab index of tabBar.
bool IsTabUnderPointer(const QTabBar& tabBar, int index)
{
    return tabBar.underMouse() == true && tabBar.tabAt(tabBar.mapFromGlobal(QCursor::pos())) == index;
}

/// Whether the control speaks the toolbar's "ghost" language (visual role "ghost"): no fill or edge at rest, the
/// raised surface and control edge on hover or while open, so a row of menus and commands reads as one bar.
bool IsGhostControl(const QWidget* widgetOrNull)
{
    return HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "ghost");
}

/// True when a control inside container takes focus with Tab.
bool HasTabFocusableDescendant(const QWidget& container)
{
    const QList<QWidget*> children = container.findChildren<QWidget*>();
    return std::any_of(children.begin(), children.end(), [](const QWidget* child) {
        return (child->focusPolicy() & Qt::TabFocus) != 0;
    });
}

/// True for the controls whose edge becomes the focus ring (see drawPrimitive and drawComplexControl).
bool HasOwnFocusRing(const QWidget* widgetOrNull)
{
    return qobject_cast<const QPushButton*>(widgetOrNull) != nullptr ||
           qobject_cast<const QToolButton*>(widgetOrNull) != nullptr ||
           qobject_cast<const QComboBox*>(widgetOrNull) != nullptr ||
           qobject_cast<const QAbstractSpinBox*>(widgetOrNull) != nullptr ||
           qobject_cast<const QLineEdit*>(widgetOrNull) != nullptr ||
           qobject_cast<const QTabBar*>(widgetOrNull) != nullptr;
}

struct ControlBodyColours final
{
    QColor Fill;
    QColor Edge;
};

/// Rounded control body with an edge drawn inside rect.
void DrawControlBody(QPainter* painter, const QRect& rect, const ControlBodyColours& colours, int edgeWidth)
{
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(colours.Edge, edgeWidth));
    painter->setBrush(colours.Fill);
    const qreal inset = static_cast<qreal>(edgeWidth) * HALF;
    painter->drawRoundedRect(QRectF(rect).adjusted(inset, inset, -inset, -inset),
                             design::RADIUS_CONTROL,
                             design::RADIUS_CONTROL);
    painter->restore();
}

/// A thin chevron pointing the given way, centred in rect and never larger than it.
void DrawChevron(QPainter* painter, const QRect& rect, QStyle::PrimitiveElement element, const QColor& colour)
{
    const qreal span = std::min(CHEVRON_SPAN, static_cast<qreal>(std::min(rect.width(), rect.height())));
    const qreal half = span * HALF;
    const qreal quarter = half * HALF;
    qreal degrees = 0.0;
    if (element == QStyle::PE_IndicatorArrowUp)
    {
        degrees = CHEVRON_UP_DEGREES;
    }
    else if (element == QStyle::PE_IndicatorArrowLeft)
    {
        degrees = CHEVRON_LEFT_DEGREES;
    }
    else if (element == QStyle::PE_IndicatorArrowRight)
    {
        degrees = CHEVRON_RIGHT_DEGREES;
    }
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing);
    painter->setPen(QPen(colour, CHEVRON_STROKE, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    painter->setBrush(Qt::NoBrush);
    painter->translate(QRectF(rect).center());
    painter->rotate(degrees);
    const QPointF points[CHEVRON_POINT_COUNT] = {{-half, -quarter}, {0.0, quarter}, {half, -quarter}};
    painter->drawPolyline(points, CHEVRON_POINT_COUNT);
    painter->restore();
}

/// One button of a segmented control: the rounded outline belongs to the whole row, so only the outer
/// corners of the first and last segments are rounded and neighbours share a divider.
void DrawSegmentBody(QPainter* painter,
                     const QRect& rect,
                     const ControlBodyColours& colours,
                     int edgeWidth,
                     bool isFirst,
                     bool isLast)
{
    painter->save();
    painter->setClipRect(rect);
    const int overhang = static_cast<int>(design::RADIUS_CONTROL) * 2;
    const QRect body = rect.adjusted(isFirst == true ? 0 : -overhang, 0, isLast == true ? 0 : overhang, 0);
    DrawControlBody(painter, body, colours, edgeWidth);
    if (isFirst == false)
    {
        painter->fillRect(QRect(rect.left(), rect.top(), edgeWidth, rect.height()), colours.Edge);
    }
    painter->restore();
}

/// Section titles use the Title type role of the group box's own font, so they follow the system text size.
QFont MakeGroupTitleFont(const QWidget* widgetOrNull)
{
    return MakeTypeFont(widgetOrNull != nullptr ? widgetOrNull->font() : QApplication::font("QGroupBox"),
                        TypeRole::Title);
}

/// Where a flat section puts its parts: a rule along the top edge, the title (after its check box, when it has one)
/// below it, and the contents under the title, full width so a section lines up with the dock around it.
struct GroupBoxLayout final
{
    QRect CheckBox;
    QRect Label;
    QRect Contents;
    QSize Minimum;
};

GroupBoxLayout
ComputeGroupBoxLayout(const QStyleOptionGroupBox& groupBox, const QFont& titleFont, int indicatorSize, int labelSpacing)
{
    const QRect& rect = groupBox.rect;
    // The contents always end at the box's bottom edge, even while the box is shorter than its title: QGroupBox
    // turns this rectangle into its contents margins once, possibly at its default height, and keeps them after
    // later resizes. A height clamped to zero would leave a negative bottom margin; Qt's common style does not clamp.
    // Thanks to The Qt Company, Qt 6.8 QGroupBoxPrivate::calculateFrame and QCommonStyle SC_GroupBoxContents:
    // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/widgets/qgroupbox.cpp
    const bool isCheckable = groupBox.subControls.testFlag(QStyle::SC_GroupBoxCheckBox);
    const int titleTop = rect.top() + CONTROL_EDGE_WIDTH + GROUP_TITLE_SPACE_ABOVE;
    GroupBoxLayout layout;
    if (groupBox.text.isEmpty() == true && isCheckable == false)
    {
        // An untitled section keeps only its rule, with the space a title would leave below it.
        const int contentsTop = rect.top() + CONTROL_EDGE_WIDTH + GROUP_TITLE_SPACE_BELOW;
        layout.Contents = QRect(rect.left(), contentsTop, rect.width(), rect.bottom() + 1 - contentsTop);
        layout.Minimum = QSize(0, contentsTop - rect.top());
        return layout;
    }
    const QFontMetrics metrics(titleFont);
    const int titleHeight = std::max(metrics.height(), isCheckable == true ? indicatorSize : 0);
    int labelLeft = rect.left();
    if (isCheckable == true)
    {
        layout.CheckBox =
            QRect(rect.left(), titleTop + (titleHeight - indicatorSize) / 2, indicatorSize, indicatorSize);
        labelLeft += indicatorSize + labelSpacing;
    }
    // The title is elided against this width, and elidedText measures in fractions of a pixel, so a width rounded down
    // (or to the nearest pixel) cut the last letter of a title such as "Recording" into an ellipsis.
    const int textWidth = static_cast<int>(std::ceil(QFontMetricsF(titleFont).horizontalAdvance(groupBox.text)));
    layout.Label =
        QRect(labelLeft, titleTop, std::max(0, std::min(textWidth, rect.right() + 1 - labelLeft)), titleHeight);
    const int contentsTop = titleTop + titleHeight + GROUP_TITLE_SPACE_BELOW;
    layout.Contents = QRect(rect.left(), contentsTop, rect.width(), rect.bottom() + 1 - contentsTop);
    layout.Minimum = QSize(labelLeft - rect.left() + textWidth, contentsTop - rect.top());
    return layout;
}

/// Whether a menu lays its items out in columns of state marks, icons and text.
bool HasMenuStateColumn(const QWidget* menuOrNull)
{
    return menuOrNull != nullptr && menuOrNull->property(MENU_STATE_COLUMN_PROPERTY).toBool() == true;
}

/// The label of a menu item, without the shortcut that follows a tab.
QString GetMenuItemLabel(const QStyleOptionMenuItem& item)
{
    return item.text.section(QLatin1Char('\t'), 0, 0);
}

/// The shortcut of a menu item, which follows its label after a tab; empty when it has none.
QString GetMenuItemShortcut(const QStyleOptionMenuItem& item)
{
    return item.text.section(QLatin1Char('\t'), 1);
}

/// Whether an item opens a submenu or a command, as against a separator or the menu's scroll and margin parts.
bool IsMenuEntry(const QStyleOptionMenuItem& item)
{
    return item.menuItemType == QStyleOptionMenuItem::Normal || item.menuItemType == QStyleOptionMenuItem::SubMenu;
}

/// The columns of a menu item with a state column, left to right in the item's rectangle: the state mark, the icon,
/// the label, then the shortcut or the submenu chevron at the trailing edge.
struct MenuItemColumns final
{
    QRect State;
    QRect Icon;
    QRect Label;
    QRect Trailing;
};

MenuItemColumns
LayoutMenuItem(const QStyle& style, const QStyleOptionMenuItem& item, int edgeWidth, const QWidget* menuOrNull)
{
    const int stateSize = static_cast<int>(design::SIZE_CHECKBOX);
    const int iconSize = style.pixelMetric(QStyle::PM_SmallIconSize, &item, menuOrNull);
    const int iconColumn = item.maxIconWidth > 0 ? std::max(item.maxIconWidth, iconSize) : 0;
    const QRect inner =
        item.rect.adjusted(MENU_ITEM_PADDING_HORIZONTAL + edgeWidth, 0, -MENU_ITEM_PADDING_HORIZONTAL - edgeWidth, 0);
    MenuItemColumns columns;
    int left = inner.left();
    columns.State = QRect(left, inner.top(), stateSize, inner.height());
    left += stateSize + MENU_COLUMN_GAP;
    if (iconColumn > 0)
    {
        columns.Icon = QRect(left, inner.top(), iconColumn, inner.height());
        left += iconColumn + MENU_COLUMN_GAP;
    }
    int right = inner.right() + 1;
    if (item.menuItemType == QStyleOptionMenuItem::SubMenu)
    {
        columns.Trailing = QRect(right - TOOL_BUTTON_MENU_INDICATOR_WIDTH,
                                 inner.top(),
                                 TOOL_BUTTON_MENU_INDICATOR_WIDTH,
                                 inner.height());
        right -= TOOL_BUTTON_MENU_INDICATOR_WIDTH;
    }
    else if (GetMenuItemShortcut(item).isEmpty() == false)
    {
        const int shortcutWidth = item.fontMetrics.horizontalAdvance(GetMenuItemShortcut(item));
        columns.Trailing = QRect(right - shortcutWidth, inner.top(), shortcutWidth, inner.height());
        right -= shortcutWidth + MENU_COLUMN_GAP;
    }
    columns.Label = QRect(left, inner.top(), std::max(0, right - left), inner.height());
    return columns;
}

/// Colours of a check box indicator.
struct CheckIndicatorColours final
{
    QColor Panel;
    QColor Border;
    QColor Accent;
    QColor Mark;
    QColor Disabled;
};

void DrawCheckIndicator(const QStyleOption& option,
                        const CheckIndicatorColours& colours,
                        int edgeWidth,
                        QPainter& inoutPainter)
{
    // A box of the token size with a control edge on the panel, so an unchecked box is as visible as a checked one;
    // checked and partly checked boxes fill with the accent and carry a tick or a bar in the accent's text colour.
    const int size = std::min({static_cast<int>(design::SIZE_CHECKBOX), option.rect.width(), option.rect.height()});
    QRect box(QPoint(0, 0), QSize(size, size));
    box.moveCenter(option.rect.center());
    const bool isEnabled = option.state.testFlag(QStyle::State_Enabled);
    const bool isOn = option.state.testFlag(QStyle::State_On);
    const bool isPartial = option.state.testFlag(QStyle::State_NoChange);
    const bool isHovered = option.state.testFlag(QStyle::State_MouseOver) && isEnabled == true;
    QColor fill = colours.Panel;
    QColor edge = isHovered == true ? colours.Accent : colours.Border;
    QColor mark = colours.Mark;
    if (isEnabled == false)
    {
        edge = colours.Disabled;
        mark = colours.Disabled;
    }
    else if (isOn == true || isPartial == true)
    {
        fill = colours.Accent;
        edge = colours.Accent;
    }
    DrawControlBody(&inoutPainter, box, { .Fill = fill, .Edge = edge }, edgeWidth);
    if (isOn == false && isPartial == false)
    {
        return;
    }
    const QRectF area(box);
    const auto at = [&area](qreal x, qreal y) {
        return QPointF(area.left() + area.width() * x, area.top() + area.height() * y);
    };
    inoutPainter.save();
    inoutPainter.setRenderHint(QPainter::Antialiasing);
    inoutPainter.setPen(QPen(mark, CHEVRON_STROKE, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    inoutPainter.setBrush(Qt::NoBrush);
    if (isOn == true)
    {
        const QPointF tick[CHEVRON_POINT_COUNT] = {at(TICK_START_X, TICK_START_Y),
                                                   at(TICK_CORNER_X, TICK_CORNER_Y),
                                                   at(TICK_END_X, TICK_END_Y)};
        inoutPainter.drawPolyline(tick, CHEVRON_POINT_COUNT);
    }
    else
    {
        inoutPainter.drawLine(at(PARTIAL_BAR_START, HALF), at(PARTIAL_BAR_END, HALF));
    }
    inoutPainter.restore();
}

/// Colours of a flat section.
struct SectionColours final
{
    QColor Rule;
    QColor Title;
    QColor DisabledTitle;
};

void DrawGroupBox(const QStyle& style,
                  const QStyleOptionGroupBox& groupBox,
                  const SectionColours& colours,
                  QPainter& inoutPainter,
                  const QWidget* widgetOrNull)
{
    // A flat section, as docs/architecture/editor-art-direction.md asks: a quiet rule and a clear title instead of
    // the rounded card macOS draws around every group.
    const QFont titleFont = MakeGroupTitleFont(widgetOrNull);
    const GroupBoxLayout layout =
        ComputeGroupBoxLayout(groupBox,
                              titleFont,
                              style.pixelMetric(QStyle::PM_IndicatorWidth, &groupBox, widgetOrNull),
                              style.pixelMetric(QStyle::PM_CheckBoxLabelSpacing, &groupBox, widgetOrNull));
    inoutPainter.fillRect(QRect(groupBox.rect.left(), groupBox.rect.top(), groupBox.rect.width(), CONTROL_EDGE_WIDTH),
                          colours.Rule);
    const bool isEnabled = groupBox.state.testFlag(QStyle::State_Enabled);
    if (groupBox.subControls.testFlag(QStyle::SC_GroupBoxCheckBox) == true)
    {
        QStyleOption check(groupBox);
        check.rect = layout.CheckBox;
        check.state.setFlag(QStyle::State_HasFocus, false);
        check.state.setFlag(
            QStyle::State_MouseOver,
            groupBox.state.testFlag(QStyle::State_MouseOver) == true &&
                (groupBox.activeSubControls & (QStyle::SC_GroupBoxCheckBox | QStyle::SC_GroupBoxLabel)) != 0);
        style.drawPrimitive(QStyle::PE_IndicatorCheckBox, &check, &inoutPainter, widgetOrNull);
    }
    if (groupBox.text.isEmpty() == false)
    {
        inoutPainter.save();
        inoutPainter.setFont(titleFont);
        inoutPainter.setPen(isEnabled == true ? colours.Title : colours.DisabledTitle);
        const QString title = QFontMetrics(titleFont).elidedText(groupBox.text, Qt::ElideRight, layout.Label.width());
        inoutPainter.drawText(layout.Label, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextShowMnemonic, title);
        inoutPainter.restore();
    }
    if (groupBox.state.testFlag(QStyle::State_HasFocus) == true && isEnabled == true)
    {
        QStyleOptionFocusRect focus;
        focus.QStyleOption::operator=(groupBox);
        focus.rect = layout.CheckBox.isNull() == true ? layout.Label : layout.CheckBox.united(layout.Label);
        style.drawPrimitive(QStyle::PE_FrameFocusRect, &focus, &inoutPainter, widgetOrNull);
    }
}
} // namespace

QPalette MakeEditorPalette(const QPalette& platform, bool isDark, bool isHighContrast)
{
    const auto token = [isDark, isHighContrast](design::ThemeColour role) {
        return Token(role, isDark, isHighContrast);
    };
    const QColor workspace = token(design::ThemeColour::SurfaceWorkspace);
    const QColor panel = token(design::ThemeColour::SurfacePanel);
    const QColor raised = token(design::ThemeColour::SurfaceRaised);
    const QColor text = token(design::ThemeColour::TextPrimary);
    const QColor secondary = token(design::ThemeColour::TextSecondary);
    const QColor disabled = token(design::ThemeColour::TextDisabled);
    const QColor border = token(design::ThemeColour::BorderControl);
    const QColor subtleBorder = token(design::ThemeColour::BorderSubtle);
    const QColor accent = token(design::ThemeColour::AccentPrimary);
    const QColor accentText = token(design::ThemeColour::AccentOnPrimary);
    const QColor selected = token(design::ThemeColour::AccentSurface);
    QPalette palette = platform;
    palette.setColor(QPalette::Window, workspace);
    palette.setColor(QPalette::Base, panel);
    palette.setColor(QPalette::AlternateBase, raised);
    palette.setColor(QPalette::Button, raised);
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::BrightText, accentText);
    palette.setColor(QPalette::PlaceholderText, secondary);
    palette.setColor(QPalette::Mid, border);
    palette.setColor(QPalette::Midlight, subtleBorder);
    palette.setColor(QPalette::Light, raised);
    palette.setColor(QPalette::Dark, border);
    palette.setColor(QPalette::Shadow, subtleBorder);
    palette.setColor(QPalette::ToolTipBase, raised);
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Highlight, selected);
    palette.setColor(QPalette::HighlightedText, text);
    palette.setColor(QPalette::Link, accent);
    // Disabled text is quieter than secondary text, so a disabled command no longer reads like a label beside it, and
    // still holds 3:1 on every surface (see the disabled pairs in config/design-tokens.json).
    for (const QPalette::ColorRole role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
    {
        palette.setColor(QPalette::Disabled, role, disabled);
    }
    return palette;
}

EditorStyle::EditorStyle() : EditorStyle(QStyleFactory::create(QApplication::style()->name())) {}

EditorStyle::EditorStyle(QStyle* baseStyle) : QProxyStyle(baseStyle)
{
    setObjectName(QString::fromLatin1(STYLE_OBJECT_NAME));
}

void EditorStyle::Refresh()
{
    const bool isDark = IsDarkPalette(QApplication::palette());
    mIsHighContrast = GetThemePreferences().IsHighContrast;
    const bool isHighContrast = mIsHighContrast;
    mColours.Workspace = Token(design::ThemeColour::SurfaceWorkspace, isDark, isHighContrast);
    mColours.Panel = Token(design::ThemeColour::SurfacePanel, isDark, isHighContrast);
    mColours.Raised = Token(design::ThemeColour::SurfaceRaised, isDark, isHighContrast);
    mColours.Input = Token(design::ThemeColour::SurfaceInput, isDark, isHighContrast);
    mColours.Hover = Token(design::ThemeColour::SurfaceHover, isDark, isHighContrast);
    mColours.Pressed = Token(design::ThemeColour::SurfacePressed, isDark, isHighContrast);
    mColours.ScrollThumb = Token(design::ThemeColour::ScrollThumb, isDark, isHighContrast);
    mColours.ScrollThumbActive = Token(design::ThemeColour::ScrollThumbActive, isDark, isHighContrast);
    mColours.Text = Token(design::ThemeColour::TextPrimary, isDark, isHighContrast);
    mColours.Secondary = Token(design::ThemeColour::TextSecondary, isDark, isHighContrast);
    mColours.Border = Token(design::ThemeColour::BorderControl, isDark, isHighContrast);
    mColours.SubtleBorder = Token(design::ThemeColour::BorderSubtle, isDark, isHighContrast);
    mColours.Accent = Token(design::ThemeColour::AccentPrimary, isDark, isHighContrast);
    mColours.AccentActive = Token(design::ThemeColour::AccentPrimaryActive, isDark, isHighContrast);
    mColours.AccentText = Token(design::ThemeColour::AccentOnPrimary, isDark, isHighContrast);
    mColours.Selected = Token(design::ThemeColour::AccentSurface, isDark, isHighContrast);
    mColours.Disabled = Token(design::ThemeColour::TextDisabled, isDark, isHighContrast);
}

int EditorStyle::GetEdgeWidth() const noexcept
{
    return mIsHighContrast == true ? HIGH_CONTRAST_CONTROL_EDGE_WIDTH : CONTROL_EDGE_WIDTH;
}

int EditorStyle::GetFocusRingWidth() const noexcept
{
    return mIsHighContrast == true ? HIGH_CONTRAST_FOCUS_RING_WIDTH : FOCUS_RING_WIDTH;
}

QColor EditorStyle::getRestingEdge(bool isHovered) const
{
    // At rest a field or button shows only a quiet edge: its fill already sets it apart from the panel. The control
    // edge returns under the pointer, and always in high contrast, where every control keeps its full outline.
    return mIsHighContrast == true || isHovered == true ? mColours.Border : mColours.SubtleBorder;
}

bool EditorStyle::isThinScrollBar(const QStyleOption* optionOrNull, const QWidget* widgetOrNull) const
{
    // Platforms whose scroll bars float over the content and fade (macOS by default) keep their own.
    return baseStyle()->styleHint(SH_ScrollBar_Transient, optionOrNull, widgetOrNull) == 0;
}

QColor EditorStyle::GetFieldFill(const QPalette& palette) const
{
    // A field keeps a fill its owner chose on purpose (a validation tint, say); otherwise it takes the input
    // surface, which sets it apart from the panel around it without an outline.
    const QColor base = palette.color(QPalette::Base);
    return base == mColours.Panel ? mColours.Input : base;
}

void EditorStyle::polish(QWidget* widget)
{
    QProxyStyle::polish(widget);
    if (QLabel* label = qobject_cast<QLabel*>(widget);
        label != nullptr && HasProperty(label, VISUAL_ROLE_PROPERTY, "secondary") == true)
    {
        // PlaceholderText carries the secondary text colour in MakeEditorPalette, so palette changes follow.
        label->setForegroundRole(QPalette::PlaceholderText);
        label->setProperty(SECONDARY_LABEL_MARKER, true);
    }
    // A scroll area that wraps a panel of controls is not a Tab stop of its own: it would take focus without showing
    // it, and the controls inside already scroll into view as Tab reaches them. One with nothing focusable inside
    // keeps focus so the keyboard can still scroll it.
    if (QScrollArea* scroll = qobject_cast<QScrollArea*>(widget);
        scroll != nullptr && scroll->widget() != nullptr && HasTabFocusableDescendant(*scroll->widget()) == true)
    {
        scroll->setFocusPolicy(Qt::NoFocus);
    }
    // Item views ring their own frame and current row, so macOS must not add its native focus halo around the whole
    // view as a third marker, in its own colour and corner radius.
    if (qobject_cast<QAbstractItemView*>(widget) != nullptr)
    {
        widget->setAttribute(Qt::WA_MacShowFocusRect, false);
    }
    // Hover repaints for the controls drawn here that the platform style does not already track.
    if (qobject_cast<QTabBar*>(widget) != nullptr || qobject_cast<QToolButton*>(widget) != nullptr ||
        qobject_cast<QScrollBar*>(widget) != nullptr)
    {
        widget->setAttribute(Qt::WA_Hover, true);
    }
}

void EditorStyle::unpolish(QWidget* widget)
{
    if (widget->property(SECONDARY_LABEL_MARKER).toBool() == true)
    {
        widget->setForegroundRole(QPalette::WindowText);
        widget->setProperty(SECONDARY_LABEL_MARKER, QVariant());
    }
    if (qobject_cast<QTabBar*>(widget) != nullptr || qobject_cast<QToolButton*>(widget) != nullptr ||
        qobject_cast<QScrollBar*>(widget) != nullptr)
    {
        widget->setAttribute(Qt::WA_Hover, false);
    }
    QProxyStyle::unpolish(widget);
}

int EditorStyle::pixelMetric(PixelMetric metric, const QStyleOption* optionOrNull, const QWidget* widgetOrNull) const
{
    switch (metric)
    {
        case PM_DockWidgetSeparatorExtent:
            return SEPARATOR_EXTENT;
        case PM_DockWidgetTitleMargin: {
            // Dock headers are the header token tall, the same as the tab strips beside them, whatever the font.
            const int textHeight = widgetOrNull != nullptr ? widgetOrNull->fontMetrics().height() : 0;
            return std::max(DOCK_TITLE_PADDING, (design::SIZE_HEADER - textHeight) / 2);
        }
        case PM_SmallIconSize:
        case PM_ButtonIconSize:
        case PM_TabBarIconSize:
        case PM_ListViewIconSize:
            return design::SIZE_ICON;
        case PM_ToolBarIconSize:
            return design::SIZE_TOOL_BAR_ICON;
        case PM_ScrollBarExtent:
            if (isThinScrollBar(optionOrNull, widgetOrNull) == true)
            {
                return design::SIZE_SCROLL_BAR;
            }
            break;
        case PM_ScrollBarSliderMin:
            if (isThinScrollBar(optionOrNull, widgetOrNull) == true)
            {
                return design::SIZE_SCROLL_BAR_HANDLE_MINIMUM;
            }
            break;
        case PM_DefaultFrameWidth:
            // Item views and text editors draw their own edge, so reserve its full width.
            if (qobject_cast<const QAbstractItemView*>(widgetOrNull) != nullptr ||
                qobject_cast<const QTextEdit*>(widgetOrNull) != nullptr ||
                qobject_cast<const QPlainTextEdit*>(widgetOrNull) != nullptr)
            {
                return GetEdgeWidth();
            }
            break;
        case PM_TabBarBaseOverlap:
            // The pane's top edge is the tab strip's bottom edge: one line shared by both, the width of any other
            // control edge, on every platform (macOS reserves a different overlap, which left a second line).
            if (FindFramedTabWidgetOrNull(widgetOrNull) != nullptr)
            {
                return GetEdgeWidth();
            }
            break;
        case PM_TabBarTabHSpace:
            return 2 * TAB_PADDING_HORIZONTAL;
        case PM_TabBarTabVSpace:
            return 2 * TAB_PADDING_VERTICAL + TAB_UNDERLINE_WIDTH;
        case PM_TabCloseIndicatorWidth:
        case PM_TabCloseIndicatorHeight:
            return TAB_CLOSE_BUTTON_SIZE;
        case PM_MenuButtonIndicator:
            return TOOL_BUTTON_MENU_INDICATOR_WIDTH;
        case PM_ToolBarItemSpacing:
        case PM_ToolBarFrameWidth:
            return TOOL_BAR_SPACING;
        case PM_IndicatorWidth:
        case PM_IndicatorHeight:
            return design::SIZE_CHECKBOX;
        case PM_CheckBoxLabelSpacing:
            return CHECK_LABEL_SPACING;
        default:
            break;
    }
    return QProxyStyle::pixelMetric(metric, optionOrNull, widgetOrNull);
}

int EditorStyle::styleHint(StyleHint hint,
                           const QStyleOption* optionOrNull,
                           const QWidget* widgetOrNull,
                           QStyleHintReturn* outReturnDataOrNull) const
{
    // Tabs start at the leading edge like the document tabs, on every platform; macOS would centre them.
    if (hint == SH_TabBar_Alignment)
    {
        return Qt::AlignLeft;
    }
    // Close buttons sit after the label on every platform, where the unsaved-changes dot stands in for them; macOS
    // would put them before it.
    if (hint == SH_TabBar_CloseButtonPosition)
    {
        return QTabBar::RightSide;
    }
    // A combo box that asks for it opens as a list under its field, not as a menu over it (see LIST_POPUP_PROPERTY).
    if (hint == SH_ComboBox_Popup && widgetOrNull != nullptr &&
        widgetOrNull->property(LIST_POPUP_PROPERTY).toBool() == true)
    {
        return 0;
    }
    return QProxyStyle::styleHint(hint, optionOrNull, widgetOrNull, outReturnDataOrNull);
}

void EditorStyle::drawPrimitive(PrimitiveElement element,
                                const QStyleOption* option,
                                QPainter* painter,
                                const QWidget* widgetOrNull) const
{
    const bool isEnabled = option->state.testFlag(State_Enabled);
    const bool isFocused = option->state.testFlag(State_HasFocus);
    const bool isHovered = option->state.testFlag(State_MouseOver) && isEnabled == true;
    const int edgeWidth = GetEdgeWidth();
    const int ringWidth = GetFocusRingWidth();
    switch (element)
    {
#if defined(Q_OS_WIN)
        case PE_PanelItemViewItem:
            // Thanks to the Qt Company for QWindowsVistaStyle and QAbstractItemView (Qt 6.8.3).
            // A view without focus clears State_Active, and QWindowsVistaStyle then paints a selected row with the
            // native LISS_SELECTEDNOTFOCUS theme part instead of LISS_SELECTED, so taking focus repainted the whole
            // row in another native colour. The common style fills the selected-row token from the palette, the
            // same colour in every group, so focus adds only the ring, as on Linux and macOS.
            // https://github.com/qt/qtbase/blob/v6.8.3/src/plugins/styles/modernwindows/qwindowsvistastyle.cpp#L2061-L2125
            // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/itemviews/qabstractitemview.cpp#L3901-L3913
            QCommonStyle::drawPrimitive(element, option, painter, widgetOrNull);
            return;
#endif
        case PE_PanelButtonCommand: {
            const QStyleOptionButton* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            // A held button changes its fill before the release acts, also when it is already on or already filled
            // with the accent. Thanks to Design Spells, "Animation when liking videos on YouTube" (Spell 027, 1.44 to
            // 1.58 s, https://designspells.com/spells/animation-when-liking-videos-on-youtube), whose button darkens
            // before its icon reacts. The icon's burst and color cycle are left out.
            const bool isHeld = isEnabled == true && option->state.testFlag(State_Sunken) == true;
            const bool isOn = option->state.testFlag(State_On) == true;
            if (IsGhostControl(widgetOrNull) == true)
            {
                const bool isPressed = isHeld == true || isOn == true;
                const QColor pressedFill = isHeld == true && isOn == true ? mColours.Pressed : mColours.Selected;
                if (isFocused == true && isEnabled == true)
                {
                    DrawControlBody(painter,
                                    option->rect,
                                    {
                                        .Fill = isPressed == true ? pressedFill : mColours.Raised,
                                        .Edge = mColours.Accent,
                                    },
                                    ringWidth);
                }
                else if (isPressed == true || isHovered == true)
                {
                    DrawControlBody(painter,
                                    option->rect,
                                    {
                                        .Fill = isPressed == true ? pressedFill : mColours.Hover,
                                        .Edge = mColours.Border,
                                    },
                                    edgeWidth);
                }
                return;
            }
            if (HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "segment") == true)
            {
                const QColor fill = isEnabled == false               ? mColours.Workspace
                                    : isOn == true && isHeld == true ? mColours.AccentActive
                                    : isOn == true                   ? mColours.Accent
                                    : isHeld == true                 ? mColours.Pressed
                                    : isHovered == true              ? mColours.Hover
                                                                     : mColours.Raised;
                const QColor edge = isFocused == true && isEnabled == true ? mColours.Accent : mColours.Border;
                DrawSegmentBody(painter,
                                option->rect,
                                { .Fill = fill, .Edge = edge },
                                isFocused == true && isEnabled == true ? ringWidth : edgeWidth,
                                HasProperty(widgetOrNull, SEGMENT_POSITION_PROPERTY, "middle") == false &&
                                    HasProperty(widgetOrNull, SEGMENT_POSITION_PROPERTY, "last") == false,
                                HasProperty(widgetOrNull, SEGMENT_POSITION_PROPERTY, "middle") == false &&
                                    HasProperty(widgetOrNull, SEGMENT_POSITION_PROPERTY, "first") == false);
                return;
            }
            const bool isPrimary = isEnabled == true && IsPrimaryAction(button, widgetOrNull) == true;
            QColor fill = mColours.Raised;
            QColor edge = getRestingEdge(isHovered);
            if (isEnabled == false)
            {
                fill = mColours.Workspace;
            }
            else if (isPrimary == true)
            {
                fill = isHeld == true ? mColours.AccentActive : mColours.Accent;
                edge = fill;
            }
            else if (isHeld == true)
            {
                fill = mColours.Pressed;
            }
            else if (isOn == true)
            {
                fill = mColours.Selected;
            }
            else if (isHovered == true)
            {
                fill = mColours.Hover;
            }
            if (isEnabled == true && IsDefaultButton(button) == true)
            {
                // Return presses this button even when another one is the primary action.
                edge = mColours.Accent;
            }
            // Hover lifts the fill and strengthens the edge (getRestingEdge); the accent stays for focus, selection
            // and the primary action, so a row of buttons does not light up as the pointer crosses it.
            int width = edgeWidth;
            if (isFocused == true && isEnabled == true)
            {
                edge = mColours.Accent;
                width = ringWidth;
            }
            DrawControlBody(painter, option->rect, { .Fill = fill, .Edge = edge }, width);
            return;
        }
        case PE_PanelLineEdit: {
            const QStyleOptionFrame* frame = qstyleoption_cast<const QStyleOptionFrame*>(option);
            if (frame == nullptr || frame->lineWidth <= 0)
            {
                break;
            }
            const bool isRingShown = isFocused == true && isEnabled == true;
            DrawControlBody(painter,
                            option->rect,
                            {
                                .Fill = GetFieldFill(option->palette),
                                .Edge = isRingShown == true ? mColours.Accent : getRestingEdge(isHovered),
                            },
                            isRingShown == true ? ringWidth : edgeWidth);
            return;
        }
        case PE_Frame: {
            const bool isFramedView = qobject_cast<const QAbstractItemView*>(widgetOrNull) != nullptr ||
                                      qobject_cast<const QTextEdit*>(widgetOrNull) != nullptr ||
                                      qobject_cast<const QPlainTextEdit*>(widgetOrNull) != nullptr;
            if (isFramedView == false)
            {
                break;
            }
            const bool isRingShown = isFocused == true && isEnabled == true;
            DrawControlBody(painter,
                            option->rect,
                            {
                                .Fill = Qt::transparent,
                                .Edge = isRingShown == true ? mColours.Accent : getRestingEdge(false),
                            },
                            isRingShown == true ? ringWidth : edgeWidth);
            return;
        }
        case PE_FrameTabBarBase: {
            const QStyleOptionTabBarBase* baseOrNull = qstyleoption_cast<const QStyleOptionTabBarBase*>(option);
            if (baseOrNull == nullptr)
            {
                break;
            }
            const bool isHorizontalBase =
                baseOrNull->shape == QTabBar::RoundedNorth || baseOrNull->shape == QTabBar::TriangularNorth ||
                baseOrNull->shape == QTabBar::RoundedSouth || baseOrNull->shape == QTabBar::TriangularSouth;
            if (isHorizontalBase == false)
            {
                break;
            }
            // A framed tab widget already paints the whole strip and its frame behind the tab bar.
            if (FindFramedTabWidgetOrNull(widgetOrNull) != nullptr)
            {
                return;
            }
            // The room after the last tab continues the strip in the editor's colours. The native base (macOS fills
            // document strips with its own grey and rules; for dock tabs it calls back with a bordered panel) would
            // leave a different strip there.
            const QTabBar* barOrNull = qobject_cast<const QTabBar*>(widgetOrNull);
            painter->fillRect(barOrNull != nullptr ? barOrNull->rect() : baseOrNull->rect, mColours.Workspace);
            return;
        }
        case PE_FrameTabWidget: {
            // The frame round a tab widget groups its pages; like a divider it stays quiet outside high contrast.
            const QColor frameEdge = getRestingEdge(false);
            const QStyleOptionTabWidgetFrame* frame = qstyleoption_cast<const QStyleOptionTabWidgetFrame*>(option);
            const QTabWidget* framedOrNull = FindFramedTabWidgetOrNull(widgetOrNull);
            if (frame != nullptr && framedOrNull != nullptr &&
                framedOrNull->tabBar()->isVisibleTo(framedOrNull) == true && frame->tabBarRect.isValid() == true)
            {
                // One surface: the strip behind the tabs, the pane under it and a single edge around both, with a
                // rule between them that the open tab (see CE_TabBarTabShape) covers, so it joins the pane.
                const QRect surface = widgetOrNull->rect();
                const QRect strip(surface.left(), surface.top(), surface.width(), option->rect.top());
                painter->fillRect(strip, mColours.Workspace);
                painter->fillRect(option->rect, mColours.Panel);
                painter->fillRect(QRect(surface.left(), option->rect.top(), surface.width(), edgeWidth), frameEdge);
                painter->save();
                painter->setPen(QPen(frameEdge, edgeWidth));
                painter->setBrush(Qt::NoBrush);
                const qreal surfaceInset = static_cast<qreal>(edgeWidth) * HALF;
                painter->drawRect(QRectF(surface).adjusted(surfaceInset, surfaceInset, -surfaceInset, -surfaceInset));
                painter->restore();
                return;
            }
            painter->fillRect(option->rect, mColours.Panel);
            painter->save();
            painter->setPen(QPen(frameEdge, edgeWidth));
            painter->setBrush(Qt::NoBrush);
            const qreal inset = static_cast<qreal>(edgeWidth) * HALF;
            painter->drawRect(QRectF(option->rect).adjusted(inset, inset, -inset, -inset));
            painter->restore();
            return;
        }
        case PE_FrameFocusRect: {
            // Buttons, fields, combo and spin boxes and tabs draw the ring on their own edge, so the platform's
            // inner rectangle would be a second, differently coloured marker.
            if (HasOwnFocusRing(widgetOrNull) == true)
            {
                return;
            }
            // Everything else (check boxes, radio buttons, the current row of a focused list or tree, group box
            // titles) gets the same accent ring, whether or not the row is also selected: selection is a tinted
            // fill, keyboard focus an outline (docs/architecture/editor-art-direction.md).
            if (isEnabled == true)
            {
                DrawControlBody(painter, option->rect, { .Fill = Qt::transparent, .Edge = mColours.Accent }, ringWidth);
            }
            return;
        }
        case PE_PanelButtonTool: {
            // A switch that is on (visual role "toggle", such as Force raster) fills with the accent like a selected
            // segment, so its state reads at a glance. Disclosure buttons (Advanced, Details) keep the edge only:
            // being open is not a mode that changes what the editor does.
            const bool isSwitch = HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "toggle") == true;
            const bool isHeld = isEnabled == true && option->state.testFlag(State_Sunken) == true;
            if (isEnabled == true && option->state.testFlag(State_On) == true && isSwitch == true)
            {
                const QColor fill = isHeld == true ? mColours.AccentActive : mColours.Accent;
                DrawControlBody(painter, option->rect, { .Fill = fill, .Edge = fill }, edgeWidth);
            }
            // A switch that is off keeps the control edge, so it reads as something to press rather than as a
            // label beside the switches that are on (Work Light next to a lit Stats).
            else if (isSwitch == true && option->state.testFlag(State_On) == false)
            {
                const QColor fill = isHeld == true                           ? mColours.Pressed
                                    : isHovered == true && isEnabled == true ? mColours.Hover
                                                                             : QColor(Qt::transparent);
                DrawControlBody(painter,
                                option->rect,
                                {
                                    .Fill = fill,
                                    .Edge = isEnabled == true ? mColours.Border : mColours.SubtleBorder,
                                },
                                edgeWidth);
            }
            // A checked toggle (Live Preview) keeps an accent edge so its state reads without hovering.
            else if (option->state.testFlag(State_On) == true)
            {
                DrawControlBody(painter,
                                option->rect,
                                {
                                    .Fill = isHeld == true ? mColours.Pressed : mColours.Raised,
                                    .Edge = mColours.Accent,
                                },
                                CONTROL_EDGE_WIDTH);
            }
            else if (isHeld == true)
            {
                DrawControlBody(painter, option->rect, { .Fill = mColours.Pressed, .Edge = Qt::transparent }, 0);
            }
            else if (isHovered == true)
            {
                DrawControlBody(painter, option->rect, { .Fill = mColours.Hover, .Edge = Qt::transparent }, 0);
            }
            if (isFocused == true && isEnabled == true)
            {
                DrawControlBody(painter, option->rect, { .Fill = Qt::transparent, .Edge = mColours.Accent }, ringWidth);
            }
            return;
        }
        case PE_IndicatorToolBarSeparator: {
            // A short quiet rule between groups: visible on the workspace surface without competing with controls.
            const bool isHorizontalBar = option->state.testFlag(State_Horizontal) == true;
            const QRect& area = option->rect;
            const int length =
                std::min(TOOL_BAR_SEPARATOR_LENGTH, isHorizontalBar == true ? area.height() : area.width());
            const QRect rule =
                isHorizontalBar == true
                    ? QRect(area.center().x(), area.center().y() - length / 2, CONTROL_EDGE_WIDTH, length)
                    : QRect(area.center().x() - length / 2, area.center().y(), length, CONTROL_EDGE_WIDTH);
            painter->fillRect(rule, mColours.SubtleBorder);
            return;
        }
        case PE_IndicatorCheckBox:
        case PE_IndicatorItemViewItemCheck:
            DrawCheckIndicator(*option,
                               {
                                   .Panel = mColours.Panel,
                                   .Border = mColours.Border,
                                   .Accent = mColours.Accent,
                                   .Mark = mColours.AccentText,
                                   .Disabled = mColours.Disabled,
                               },
                               edgeWidth,
                               *painter);
            return;
        case PE_IndicatorTabClose: {
            const int index = FindCloseButtonTab(widgetOrNull);
            if (index < 0)
            {
                break;
            }
            const QTabBar& tabBar = *qobject_cast<const QTabBar*>(widgetOrNull->parentWidget());
            const bool isButtonHovered = isEnabled == true && option->state.testFlag(State_Raised) == true;
            const bool isPressed = option->state.testFlag(State_Sunken) == true;
            const bool isCurrent = tabBar.currentIndex() == index;
            const bool isTabHovered = IsTabUnderPointer(tabBar, index);
            const bool isShown = isCurrent == true || isTabHovered == true || isButtonHovered == true;
            QColor colour = mColours.Secondary;
            if (isEnabled == false)
            {
                colour = mColours.Disabled;
            }
            else if (isShown == true)
            {
                colour = mColours.Text;
            }
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            const QRectF bounds = QRectF(option->rect).adjusted(HALF, HALF, -HALF, -HALF);
            if (isButtonHovered == true || isPressed == true)
            {
                painter->setPen(Qt::NoPen);
                painter->setBrush(isPressed == true ? mColours.Border : mColours.SubtleBorder);
                painter->drawRoundedRect(bounds, design::RADIUS_CONTROL, design::RADIUS_CONTROL);
            }
            if (IsTabModified(tabBar, index) == true && isButtonHovered == false && isPressed == false)
            {
                // Unsaved changes: a dot until the pointer reaches the button, then the cross.
                QRectF dot(QPointF(0.0, 0.0), QSizeF(TAB_MODIFIED_DOT_DIAMETER, TAB_MODIFIED_DOT_DIAMETER));
                dot.moveCenter(bounds.center());
                painter->setPen(Qt::NoPen);
                painter->setBrush(colour);
                painter->drawEllipse(dot);
            }
            else if (isShown == true || isPressed == true)
            {
                // The cross shows on the open and pointed-at tabs only, so a row of tabs reads as names.
                QRectF cross(QPointF(0.0, 0.0), QSizeF(TAB_CLOSE_CROSS_SPAN, TAB_CLOSE_CROSS_SPAN));
                cross.moveCenter(bounds.center());
                painter->setPen(QPen(colour, TAB_CLOSE_CROSS_STROKE, Qt::SolidLine, Qt::RoundCap));
                painter->drawLine(cross.topLeft(), cross.bottomRight());
                painter->drawLine(cross.topRight(), cross.bottomLeft());
            }
            painter->restore();
            return;
        }
        case PE_PanelStatusBar:
            painter->fillRect(option->rect, mColours.Workspace);
            painter->fillRect(QRect(option->rect.topLeft(), QSize(option->rect.width(), CONTROL_EDGE_WIDTH)),
                              mColours.SubtleBorder);
            return;
        case PE_IndicatorDockWidgetResizeHandle:
            // The gap between docks is workspace, not a second bright line beside each dock's own edge.
            painter->fillRect(option->rect, mColours.Workspace);
            return;
        case PE_IndicatorSpinUp:
        case PE_IndicatorSpinDown:
            // Spin box steps use the same thin chevron as combo boxes and menu buttons.
            DrawChevron(
                painter,
                option->rect,
                element == PE_IndicatorSpinUp ? PE_IndicatorArrowUp : PE_IndicatorArrowDown,
                option->palette.color(isEnabled == true ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText));
            return;
#if !defined(Q_OS_MACOS)
        case PE_PanelMenu:
        case PE_PanelTipLabel:
            // Menus, popups and tooltips are elevated surfaces with a quiet edge (macOS keeps its native menus).
            // Square corners: the popup window itself is rectangular, so rounded ones would leave unpainted corners.
            painter->fillRect(option->rect, mColours.Raised);
            painter->save();
            // High contrast keeps the control edge here too, as on every other outline.
            painter->setPen(QPen(getRestingEdge(false), edgeWidth));
            painter->setBrush(Qt::NoBrush);
            painter->drawRect(QRectF(option->rect)
                                  .adjusted(edgeWidth * HALF, edgeWidth * HALF, -edgeWidth * HALF, -edgeWidth * HALF));
            painter->restore();
            return;
        case PE_FrameMenu:
            return;
#endif
        case PE_IndicatorArrowDown:
        case PE_IndicatorArrowUp:
        case PE_IndicatorArrowLeft:
        case PE_IndicatorArrowRight: {
            // A menu button's chevron sits in the column its label leaves, centred on the button's height; the
            // common style would put it in the bottom corner, level with the last letters.
            const QToolButton* menuButtonOrNull = qobject_cast<const QToolButton*>(widgetOrNull);
            QRect chevronRect = option->rect;
            if (menuButtonOrNull != nullptr && element == PE_IndicatorArrowDown &&
                menuButtonOrNull->arrowType() == Qt::NoArrow &&
                menuButtonOrNull->popupMode() != QToolButton::MenuButtonPopup)
            {
                chevronRect = QRect(menuButtonOrNull->width() - TOOL_BUTTON_MENU_INDICATOR_WIDTH,
                                    0,
                                    TOOL_BUTTON_MENU_INDICATOR_WIDTH,
                                    menuButtonOrNull->height());
            }
            DrawChevron(
                painter,
                chevronRect,
                element,
                option->palette.color(isEnabled == true ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText));
        }
            return;
        default:
            break;
    }
    QProxyStyle::drawPrimitive(element, option, painter, widgetOrNull);
}

namespace
{
/// A tab bar owned by the main window is a dock tab bar. It shows icons only when its full labels
/// (icon, text and padding for every tab) would not fit its width, and every tab has an icon.
[[nodiscard]] bool IsIconOnlyDockTabBar(const QWidget* widgetOrNull, const QStyle& style)
{
    const QTabBar* tabBar = qobject_cast<const QTabBar*>(widgetOrNull);
    if (tabBar == nullptr || qobject_cast<const QMainWindow*>(tabBar->parentWidget()) == nullptr || tabBar->count() < 2)
    {
        return false;
    }
    const QFontMetrics metrics(tabBar->font());
    const int iconSize = style.pixelMetric(QStyle::PM_TabBarIconSize, nullptr, tabBar);
    const int padding = style.pixelMetric(QStyle::PM_TabBarTabHSpace, nullptr, tabBar);
    int fullWidth = 0;
    for (int index = 0; index < tabBar->count(); ++index)
    {
        if (tabBar->tabIcon(index).isNull() == true)
        {
            return false;
        }
        // The icon-only padding is slack for platform styles that frame a tab more widely than this estimate, so
        // a label that would only just fit becomes an icon rather than losing its last letters.
        fullWidth += metrics.horizontalAdvance(tabBar->tabText(index)) + iconSize + TAB_ICON_GAP + padding +
                     ICON_ONLY_TAB_PADDING;
    }
    return fullWidth > tabBar->width();
}
} // namespace

QSize EditorStyle::measureStateColumnMenuItem(const QStyleOptionMenuItem& item, const QWidget* menuOrNull) const
{
    const int iconSize = pixelMetric(PM_SmallIconSize, &item, menuOrNull);
    const int iconColumn = item.maxIconWidth > 0 ? std::max(item.maxIconWidth, iconSize) : 0;
    const QString shortcut = GetMenuItemShortcut(item);
    int width = 2 * (MENU_ITEM_PADDING_HORIZONTAL + GetEdgeWidth()) + static_cast<int>(design::SIZE_CHECKBOX) +
                MENU_COLUMN_GAP + item.fontMetrics.horizontalAdvance(GetMenuItemLabel(item));
    if (iconColumn > 0)
    {
        width += iconColumn + MENU_COLUMN_GAP;
    }
    if (item.menuItemType == QStyleOptionMenuItem::SubMenu)
    {
        width += TOOL_BUTTON_MENU_INDICATOR_WIDTH;
    }
    else if (shortcut.isEmpty() == false)
    {
        width += MENU_COLUMN_GAP + item.fontMetrics.horizontalAdvance(shortcut);
    }
    const int height =
        std::max(item.fontMetrics.height(), std::max(iconSize, static_cast<int>(design::SIZE_CHECKBOX))) +
        2 * MENU_ITEM_PADDING_VERTICAL;
    return QSize(width, height);
}

void EditorStyle::drawStateColumnMenuItem(const QStyleOptionMenuItem& item,
                                          QPainter* painter,
                                          const QWidget* menuOrNull) const
{
    const bool isEnabled = item.state.testFlag(State_Enabled);
    if (item.menuItemType == QStyleOptionMenuItem::Separator)
    {
        const QRect rule(item.rect.left() + MENU_ITEM_PADDING_HORIZONTAL,
                         item.rect.center().y(),
                         item.rect.width() - 2 * MENU_ITEM_PADDING_HORIZONTAL,
                         CONTROL_EDGE_WIDTH);
        painter->fillRect(visualRect(item.direction, item.rect, rule), mColours.SubtleBorder);
        return;
    }
    if (IsMenuEntry(item) == false)
    {
        QProxyStyle::drawControl(CE_MenuItem, &item, painter, menuOrNull);
        return;
    }
    const bool isSelected = item.state.testFlag(State_Selected) && isEnabled == true;
    if (isSelected == true)
    {
        painter->fillRect(item.rect, mColours.Selected);
    }
    const MenuItemColumns columns = LayoutMenuItem(*this, item, GetEdgeWidth(), menuOrNull);
    const auto place = [&item](const QRect& rect) { return visualRect(item.direction, item.rect, rect); };
    // A switch always shows its state: an empty box when off, the accent box and tick when on.
    if (item.checkType != QStyleOptionMenuItem::NotCheckable)
    {
        QStyleOption mark;
        mark.rect = place(columns.State);
        mark.state = (item.checked == true ? State_On : State_Off) | (isEnabled == true ? State_Enabled : State_None);
        DrawCheckIndicator(mark,
                           {
                               .Panel = mColours.Panel,
                               .Border = mColours.Border,
                               .Accent = mColours.Accent,
                               .Mark = mColours.AccentText,
                               .Disabled = mColours.Disabled,
                           },
                           GetEdgeWidth(),
                           *painter);
    }
    if (columns.Icon.isEmpty() == false && item.icon.isNull() == false)
    {
        const int iconSize = pixelMetric(PM_SmallIconSize, &item, menuOrNull);
        QRect iconRect(QPoint(0, 0), QSize(iconSize, iconSize));
        iconRect.moveCenter(columns.Icon.center());
        const QIcon::Mode mode =
            isEnabled == false ? QIcon::Disabled : (isSelected == true ? QIcon::Active : QIcon::Normal);
        const QPixmap pixmap = item.icon.pixmap(iconSize, mode, item.checked == true ? QIcon::On : QIcon::Off);
        const QRect target = place(iconRect);
        painter->drawPixmap(target.topLeft(), pixmap);
    }
    painter->save();
    painter->setFont(item.font);
    painter->setPen(isEnabled == true ? mColours.Text : mColours.Disabled);
    const int textFlags = Qt::AlignVCenter | Qt::TextSingleLine | Qt::TextHideMnemonic;
    const int textAlign = item.direction == Qt::RightToLeft ? Qt::AlignRight : Qt::AlignLeft;
    painter->drawText(place(columns.Label), textFlags | textAlign, GetMenuItemLabel(item));
    if (item.menuItemType == QStyleOptionMenuItem::SubMenu)
    {
        DrawChevron(painter,
                    place(columns.Trailing),
                    item.direction == Qt::RightToLeft ? PE_IndicatorArrowLeft : PE_IndicatorArrowRight,
                    isEnabled == true ? mColours.Text : mColours.Disabled);
    }
    else if (columns.Trailing.isEmpty() == false)
    {
        painter->setPen(isEnabled == true ? mColours.Secondary : mColours.Disabled);
        painter->drawText(place(columns.Trailing),
                          textFlags | (item.direction == Qt::RightToLeft ? Qt::AlignLeft : Qt::AlignRight),
                          GetMenuItemShortcut(item));
    }
    painter->restore();
}

void EditorStyle::drawControl(ControlElement element,
                              const QStyleOption* option,
                              QPainter* painter,
                              const QWidget* widgetOrNull) const
{
    const bool isEnabled = option->state.testFlag(State_Enabled);
    switch (element)
    {
#if defined(Q_OS_WIN)
        case CE_ItemViewItem:
            // Thanks to the Qt Company for QCommonStyle::drawControl (Qt 6.8.3).
            // QWindowsVistaStyle can suppress the current item's focus rectangle.
            // The common path calls our focus primitive for selected and unselected rows.
            // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/styles/qcommonstyle.cpp#L2178-L2244
            // https://github.com/qt/qtbase/blob/v6.8.3/src/plugins/styles/modernwindows/qwindowsvistastyle.cpp#L2934-L2976
            QCommonStyle::drawControl(element, option, painter, widgetOrNull);
            return;
#endif
        case CE_MenuItem: {
            const QStyleOptionMenuItem* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
            if (item == nullptr || HasMenuStateColumn(widgetOrNull) == false)
            {
                break;
            }
            drawStateColumnMenuItem(*item, painter, widgetOrNull);
            return;
        }
        case CE_PushButton:
            // The common style lays a push button out from SE_PushButtonContents and draws it through the bevel and
            // label below, which the platform style might otherwise do natively in one piece.
            if (IsStyledPushButton(qstyleoption_cast<const QStyleOptionButton*>(option)) == false)
            {
                break;
            }
            QCommonStyle::drawControl(element, option, painter, widgetOrNull);
            return;
        case CE_CheckBox:
        case CE_CheckBoxLabel:
            // A check box is the indicator drawn below and its label, laid out by the common style; macOS would draw
            // a native box at its own size, a dark blob on the editor's panels.
            QCommonStyle::drawControl(element, option, painter, widgetOrNull);
            return;
        case CE_PushButtonBevel: {
            // Some platform styles, macOS's among them, draw a push button's bevel natively and never ask for
            // PE_PanelButtonCommand, so the accent fill of a primary button was lost while its label still took the
            // text colour meant for the accent: dark text on a grey native bevel, which reads as a disabled button.
            // The common style paints the bevel through PE_PanelButtonCommand, so every platform gets the same
            // body, focus ring and primary fill, over the whole button (see SE_PushButtonBevel in subElementRect).
            const QStyleOptionButton* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            if (IsStyledPushButton(button) == false)
            {
                break;
            }
            QStyleOptionButton bevel = *button;
            bevel.rect = proxy()->subElementRect(SE_PushButtonBevel, button, widgetOrNull);
            QCommonStyle::drawControl(element, &bevel, painter, widgetOrNull);
            return;
        }
        case CE_PushButtonLabel: {
            const QStyleOptionButton* button = qstyleoption_cast<const QStyleOptionButton*>(option);
            if (IsStyledPushButton(button) == false)
            {
                break;
            }
            const bool isSelectedSegment = isEnabled == true && option->state.testFlag(State_On) == true &&
                                           HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "segment") == true;
            const bool isPrimary =
                isEnabled == true && (isSelectedSegment == true || IsPrimaryAction(button, widgetOrNull) == true);
            // The common style draws the label in the palette's button text; a platform style may swap that colour
            // for its own bevel (white on a default macOS button), which would not suit the editor's body.
            QStyleOptionButton label = *button;
            if (isPrimary == true)
            {
                label.palette.setColor(QPalette::ButtonText, mColours.AccentText);
            }
            QCommonStyle::drawControl(element, &label, painter, widgetOrNull);
            return;
        }
        case CE_ToolButtonLabel: {
            const QStyleOptionToolButton* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
            if (tool != nullptr && isEnabled == true && option->state.testFlag(State_On) == true &&
                HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "toggle") == true)
            {
                // The label of a switch that is on sits on the accent fill, so it takes the accent's text colour.
                QStyleOptionToolButton onLabel = *tool;
                onLabel.palette.setColor(QPalette::ButtonText, mColours.AccentText);
                QCommonStyle::drawControl(element, &onLabel, painter, widgetOrNull);
                return;
            }
            const bool isInstantMenu = tool != nullptr &&
                                       tool->features.testFlag(QStyleOptionToolButton::HasMenu) == true &&
                                       tool->features.testFlag(QStyleOptionToolButton::MenuButtonPopup) == false;
            if (isInstantMenu == false)
            {
                // The common label, in the palette's text colour and font; macOS would restyle a tool bar's labels.
                QCommonStyle::drawControl(element, option, painter, widgetOrNull);
                return;
            }
            // Centre the label in what the chevron leaves, so a long label ends before the chevron starts.
            QStyleOptionToolButton label = *tool;
            label.rect.setRight(label.rect.right() - proxy()->pixelMetric(PM_MenuButtonIndicator, tool, widgetOrNull));
            QCommonStyle::drawControl(element, &label, painter, widgetOrNull);
            return;
        }
        case CE_TabBarTabLabel: {
            const QStyleOptionTab* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
            if (tab == nullptr || tab->icon.isNull() == true || IsIconOnlyDockTabBar(widgetOrNull, *this) == false)
            {
                if (IsHorizontalTab(tab) == false)
                {
                    QCommonStyle::drawControl(element, option, painter, widgetOrNull);
                    return;
                }
                // The label in a token colour, not the tab bar's palette: macOS gives the tab bar class near-black
                // text, which vanished on the dark workspace. Primary text marks the tab that is open or pointed
                // at; the others stay readable in the secondary colour.
                QStyleOptionTab label = *tab;
                QColor colour = mColours.Secondary;
                if (isEnabled == false)
                {
                    colour = mColours.Disabled;
                }
                else if (tab->state.testFlag(State_Selected) == true || tab->state.testFlag(State_MouseOver) == true)
                {
                    colour = mColours.Text;
                }
                for (const QPalette::ColorGroup group : {QPalette::Active, QPalette::Inactive, QPalette::Disabled})
                {
                    label.palette.setColor(group, QPalette::WindowText, colour);
                    label.palette.setColor(group, QPalette::ButtonText, colour);
                    label.palette.setColor(group, QPalette::Text, colour);
                }
                QCommonStyle::drawControl(element, &label, painter, widgetOrNull);
                return;
            }
            const QIcon::Mode mode = isEnabled == true ? QIcon::Normal : QIcon::Disabled;
            const int iconSize = pixelMetric(PM_TabBarIconSize, tab, widgetOrNull);
            QRect iconRect(QPoint(0, 0), QSize(iconSize, iconSize));
            iconRect.moveCenter(tab->rect.center());
            tab->icon.paint(painter, iconRect, Qt::AlignCenter, mode, QIcon::Off);
            return;
        }
        case CE_ComboBoxLabel: {
            const QStyleOptionComboBox* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
            if (combo == nullptr || combo->editable == true || combo->currentIcon.isNull() == false)
            {
                break;
            }
            // Text the field cannot hold is elided from the middle with a folder dimmed and the file
            // name kept, instead of being cut mid-word.
            const QRect textRect = subControlRect(CC_ComboBox, combo, SC_ComboBoxEditField, widgetOrNull);
            const QPalette::ColorGroup group = isEnabled == true ? QPalette::Active : QPalette::Disabled;
            const QColor nameColour = combo->palette.color(group, QPalette::ButtonText);
            const QComboBox* comboWidgetOrNull = qobject_cast<const QComboBox*>(widgetOrNull);
            const QString fieldName =
                comboWidgetOrNull == nullptr ? QString() : comboWidgetOrNull->currentData(FIELD_NAME_ROLE).toString();
            painter->save();
            if (fieldName.isEmpty() == false)
            {
                // Choices that share a file name say which folder they are; the path rule would cut that first.
                const QString qualifier = comboWidgetOrNull->currentData(FIELD_QUALIFIER_ROLE).toString();
                DrawDocumentNameText(*painter, textRect, fieldName, qualifier, nameColour, GetFolderColour(nameColour));
            }
            else
            {
                DrawPathText(*painter, textRect, combo->currentText, nameColour, GetFolderColour(nameColour));
            }
            painter->restore();
            return;
        }
        case CE_TabBarTabShape: {
            const QStyleOptionTab* tab = qstyleoption_cast<const QStyleOptionTab*>(option);
            const bool isNorth =
                tab != nullptr && (tab->shape == QTabBar::RoundedNorth || tab->shape == QTabBar::TriangularNorth);
            const bool isSouth =
                tab != nullptr && (tab->shape == QTabBar::RoundedSouth || tab->shape == QTabBar::TriangularSouth);
            if (isNorth == false && isSouth == false)
            {
                break;
            }
            const bool isSelected = tab->state.testFlag(State_Selected);
            const bool isHovered = tab->state.testFlag(State_MouseOver) && isEnabled == true;
            if (const QTabWidget* framedOrNull = FindFramedTabWidgetOrNull(widgetOrNull);
                framedOrNull != nullptr && isNorth == true)
            {
                // A tab of a framed tab widget sits inside the surface's edge. The open tab runs down over the rule
                // between strip and pane, so it merges with the pane, and carries the accent on its top edge; the
                // others stop above the rule and stay part of the strip.
                const int edgeWidth = GetEdgeWidth();
                const int tabsLeft = edgeWidth - widgetOrNull->x();
                const int tabsRight = framedOrNull->width() - edgeWidth - widgetOrNull->x();
                const int tabsTop = edgeWidth - widgetOrNull->y();
                QRect body =
                    tab->rect.intersected(QRect(QPoint(tabsLeft, tabsTop), QPoint(tabsRight - 1, tab->rect.bottom())));
                if (isSelected == false)
                {
                    body.setBottom(body.bottom() - edgeWidth);
                }
                painter->fillRect(body,
                                  isSelected == true ? mColours.Panel
                                                     : (isHovered == true ? mColours.Hover : mColours.Workspace));
                if (isSelected == true)
                {
                    painter->fillRect(QRect(body.left(), body.top(), body.width(), TAB_UNDERLINE_WIDTH),
                                      mColours.Accent);
                    if (tab->state.testFlag(State_HasFocus) == true)
                    {
                        DrawControlBody(painter,
                                        body,
                                        { .Fill = Qt::transparent, .Edge = mColours.Accent },
                                        GetFocusRingWidth());
                    }
                }
                return;
            }
            QColor fill = mColours.Workspace;
            if (isHovered == true)
            {
                fill = mColours.Hover;
            }
            else if (isSelected == true)
            {
                fill = mColours.Panel;
            }
            painter->fillRect(tab->rect, fill);
            if (isSelected == true)
            {
                // The accent rule sits on the edge facing the content: below a north tab, above a south one.
                const int ruleTop = isNorth == true ? tab->rect.bottom() + 1 - TAB_UNDERLINE_WIDTH : tab->rect.top();
                painter->fillRect(QRect(tab->rect.left(), ruleTop, tab->rect.width(), TAB_UNDERLINE_WIDTH),
                                  mColours.Accent);
                if (tab->state.testFlag(State_HasFocus) == true)
                {
                    DrawControlBody(painter,
                                    tab->rect,
                                    { .Fill = Qt::transparent, .Edge = mColours.Accent },
                                    GetFocusRingWidth());
                }
            }
            return;
        }
        case CE_DockWidgetTitle: {
            const QStyleOptionDockWidget* dock = qstyleoption_cast<const QStyleOptionDockWidget*>(option);
            if (dock == nullptr || dock->verticalTitleBar == true)
            {
                break;
            }
            painter->fillRect(dock->rect, mColours.Raised);
            painter->fillRect(QRect(dock->rect.left(),
                                    dock->rect.bottom() + 1 - CONTROL_EDGE_WIDTH,
                                    dock->rect.width(),
                                    CONTROL_EDGE_WIDTH),
                              mColours.SubtleBorder);
            const QRect titleRect = proxy()->subElementRect(SE_DockWidgetTitleBarText, dock, widgetOrNull);
            const QString title = dock->fontMetrics.elidedText(dock->title, Qt::ElideRight, titleRect.width());
            painter->setPen(mColours.Text);
            painter->drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter, title);
            return;
        }
        case CE_HeaderSection: {
            painter->fillRect(option->rect, mColours.Raised);
            painter->fillRect(QRect(option->rect.left(),
                                    option->rect.bottom() + 1 - CONTROL_EDGE_WIDTH,
                                    option->rect.width(),
                                    CONTROL_EDGE_WIDTH),
                              getRestingEdge(false));
            return;
        }
        case CE_ToolBar: {
            painter->fillRect(option->rect, mColours.Workspace);
            if (option->state.testFlag(State_Horizontal) == true)
            {
                painter->fillRect(QRect(option->rect.left(),
                                        option->rect.bottom() + 1 - CONTROL_EDGE_WIDTH,
                                        option->rect.width(),
                                        CONTROL_EDGE_WIDTH),
                                  mColours.SubtleBorder);
            }
            return;
        }
        default:
            break;
    }
    QProxyStyle::drawControl(element, option, painter, widgetOrNull);
}

void EditorStyle::drawComplexControl(ComplexControl control,
                                     const QStyleOptionComplex* option,
                                     QPainter* painter,
                                     const QWidget* widgetOrNull) const
{
    const bool isEnabled = option->state.testFlag(State_Enabled);
    const bool isRingShown = option->state.testFlag(State_HasFocus) == true && isEnabled == true;
    const bool isHovered = option->state.testFlag(State_MouseOver) == true && isEnabled == true;
    if (control == CC_ScrollBar && isThinScrollBar(option, widgetOrNull) == true)
    {
        // A thin handle with rounded ends on the panel, no arrow buttons and no groove line: the bar shows where
        // the view is without competing with its rows. Hovering or dragging strengthens the handle.
        painter->fillRect(option->rect, mColours.Panel);
        const QRect handle = proxy()->subControlRect(control, option, SC_ScrollBarSlider, widgetOrNull);
        if (handle.isValid() == true && isEnabled == true)
        {
            const bool isDragged = option->state.testFlag(State_Sunken) == true &&
                                   option->activeSubControls.testFlag(SC_ScrollBarSlider) == true;
            const bool isHorizontal = option->state.testFlag(State_Horizontal) == true;
            const QRectF body = QRectF(handle).adjusted(isHorizontal == true ? 0.0 : SCROLL_HANDLE_INSET,
                                                        isHorizontal == true ? SCROLL_HANDLE_INSET : 0.0,
                                                        isHorizontal == true ? 0.0 : -SCROLL_HANDLE_INSET,
                                                        isHorizontal == true ? -SCROLL_HANDLE_INSET : 0.0);
            const qreal radius = std::min(body.width(), body.height()) * HALF;
            painter->save();
            painter->setRenderHint(QPainter::Antialiasing);
            painter->setPen(Qt::NoPen);
            painter->setBrush(isDragged == true || isHovered == true ? mColours.ScrollThumbActive
                                                                     : mColours.ScrollThumb);
            painter->drawRoundedRect(body, radius, radius);
            painter->restore();
        }
        return;
    }
    if (control == CC_ToolButton)
    {
        // Thanks to the Qt Company, Qt 6.8.3 QCommonStyle::drawComplexControl, QWindowsVistaStyle and QMacStyle
        // (CC_ToolButton). Both native styles paint regular tool buttons themselves and never ask for
        // PE_PanelButtonTool, so a switch that is on (Force raster, Stats) showed only a faint native fill. The common
        // layout paints through the panel primitive above on every platform.
        // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/styles/qcommonstyle.cpp
        const QStyleOptionToolButton* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
        if (tool != nullptr && option->state.testFlag(State_On) == false &&
            HasProperty(widgetOrNull, VISUAL_ROLE_PROPERTY, "toggle") == true)
        {
            // The common style clears State_Raised from an auto-raise button at rest and then draws no panel; a
            // switch that is off asks for the panel anyway, so the panel primitive can give it its edge.
            QStyleOptionToolButton atRest = *tool;
            atRest.state &= ~State_AutoRaise;
            atRest.state |= State_Raised;
            QCommonStyle::drawComplexControl(control, &atRest, painter, widgetOrNull);
        }
        else
        {
            QCommonStyle::drawComplexControl(control, option, painter, widgetOrNull);
        }
        // An auto-raise button at rest draws no panel at all, so ring keyboard focus here.
        if (isRingShown == true)
        {
            DrawControlBody(painter,
                            option->rect,
                            { .Fill = Qt::transparent, .Edge = mColours.Accent },
                            GetFocusRingWidth());
        }
        return;
    }
    if (control == CC_GroupBox)
    {
        const QStyleOptionGroupBox* groupBox = qstyleoption_cast<const QStyleOptionGroupBox*>(option);
        if (groupBox != nullptr)
        {
            DrawGroupBox(*proxy(),
                         *groupBox,
                         { .Rule = mColours.SubtleBorder, .Title = mColours.Text, .DisabledTitle = mColours.Secondary },
                         *painter,
                         widgetOrNull);
            return;
        }
    }
    const auto drawBody = [&]() {
        DrawControlBody(painter,
                        option->rect,
                        {
                            .Fill = GetFieldFill(option->palette),
                            .Edge = isRingShown == true ? mColours.Accent : getRestingEdge(isHovered),
                        },
                        isRingShown == true ? GetFocusRingWidth() : GetEdgeWidth());
    };
    if (control == CC_ComboBox)
    {
        const QStyleOptionComboBox* combo = qstyleoption_cast<const QStyleOptionComboBox*>(option);
        if (combo != nullptr)
        {
            const bool isGhost = IsGhostControl(widgetOrNull);
            const bool isOpenOrHovered =
                option->state.testFlag(State_MouseOver) == true || option->state.testFlag(State_On) == true;
            if (isGhost == true && isEnabled == true && (isRingShown == true || isOpenOrHovered == true))
            {
                DrawControlBody(
                    painter,
                    option->rect,
                    { .Fill = mColours.Hover, .Edge = isRingShown == true ? mColours.Accent : mColours.Border },
                    isRingShown == true ? GetFocusRingWidth() : GetEdgeWidth());
            }
            else if (combo->frame == true && isGhost == false)
            {
                drawBody();
            }
            QStyleOption arrow;
            arrow.initFrom(widgetOrNull != nullptr ? widgetOrNull : nullptr);
            arrow.rect = proxy()->subControlRect(CC_ComboBox, combo, SC_ComboBoxArrow, widgetOrNull);
            arrow.state = option->state;
            arrow.palette = option->palette;
            proxy()->drawPrimitive(PE_IndicatorArrowDown, &arrow, painter, widgetOrNull);
            return;
        }
    }
    if (control == CC_SpinBox)
    {
        const QStyleOptionSpinBox* spin = qstyleoption_cast<const QStyleOptionSpinBox*>(option);
        if (spin != nullptr)
        {
            if (spin->frame == true)
            {
                drawBody();
            }
            for (const SubControl part : {SC_SpinBoxUp, SC_SpinBoxDown})
            {
                QStyleOption arrow;
                arrow.rect = proxy()->subControlRect(CC_SpinBox, spin, part, widgetOrNull);
                arrow.state = option->state;
                arrow.palette = option->palette;
                const bool isStepEnabled = spin->stepEnabled.testFlag(
                    part == SC_SpinBoxUp ? QAbstractSpinBox::StepUpEnabled : QAbstractSpinBox::StepDownEnabled);
                arrow.state.setFlag(State_Enabled, isEnabled == true && isStepEnabled == true);
                proxy()->drawPrimitive(part == SC_SpinBoxUp ? PE_IndicatorSpinUp : PE_IndicatorSpinDown,
                                       &arrow,
                                       painter,
                                       widgetOrNull);
            }
            return;
        }
    }
    if (control == CC_Slider)
    {
        // The platform marks a focused slider with a faint highlight; draw the same accent ring as every other
        // control around the handle, which is what the arrow keys move.
        QProxyStyle::drawComplexControl(control, option, painter, widgetOrNull);
        if (isRingShown == true)
        {
            const QRect handle = proxy()->subControlRect(CC_Slider, option, SC_SliderHandle, widgetOrNull);
            DrawControlBody(painter, handle, { .Fill = Qt::transparent, .Edge = mColours.Accent }, GetFocusRingWidth());
        }
        return;
    }
    QProxyStyle::drawComplexControl(control, option, painter, widgetOrNull);
}

namespace
{
[[nodiscard]] int GetItemPadding(const QWidget* widgetOrNull)
{
    return widgetOrNull != nullptr ? widgetOrNull->property(ITEM_PADDING_PROPERTY).toInt() : 0;
}
} // namespace

QRect EditorStyle::subElementRect(SubElement element, const QStyleOption* option, const QWidget* widgetOrNull) const
{
    switch (element)
    {
        case SE_PushButtonBevel:
        case SE_PushButtonFocusRect:
        case SE_PushButtonContents:
            // macOS keeps a margin around the bevel for its shadow and focus glow, so the editor's body and label
            // got a rectangle several pixels shorter than the height sizeFromContents budgets, and compact buttons
            // (Solo, Apply Changes) clipped. The editor's body fills the button; the label sits inside its edge.
            if (IsStyledPushButton(qstyleoption_cast<const QStyleOptionButton*>(option)) == true)
            {
                if (element == SE_PushButtonContents)
                {
                    const int edgeWidth = GetEdgeWidth();
                    return option->rect.adjusted(edgeWidth, edgeWidth, -edgeWidth, -edgeWidth);
                }
                return option->rect;
            }
            break;
        case SE_CheckBoxIndicator:
        case SE_CheckBoxContents:
        case SE_CheckBoxFocusRect:
        case SE_CheckBoxClickRect:
        case SE_TabBarTabText:
        case SE_TabBarTabLeftButton:
        case SE_TabBarTabRightButton:
        case SE_TabWidgetTabBar:
        case SE_TabWidgetTabPane:
        case SE_TabWidgetTabContents:
        case SE_TabWidgetLeftCorner:
        case SE_TabWidgetRightCorner:
            // The controls the editor draws itself keep the common geometry on every platform.
            return QCommonStyle::subElementRect(element, option, widgetOrNull);
        case SE_PushButtonLayoutItem:
        case SE_ToolButtonLayoutItem:
        case SE_CheckBoxLayoutItem:
        case SE_ComboBoxLayoutItem:
        case SE_SpinBoxLayoutItem:
        case SE_GroupBoxLayoutItem:
        case SE_TabWidgetLayoutItem:
            // These controls are drawn edge to edge, so layouts must not overlap them by the platform's shadow
            // margins (macOS) or neighbours would cover each other's edges.
            return option->rect;
        default:
            break;
    }
    QRect rect = QProxyStyle::subElementRect(element, option, widgetOrNull);
    const QWidget* viewOrNull = widgetOrNull != nullptr ? widgetOrNull->parentWidget() : nullptr;
    // Item views hand their viewport to the style, so the padding property lives on the view itself.
    const int padding = std::max(GetItemPadding(widgetOrNull), GetItemPadding(viewOrNull));
    if (padding > 0 && (element == SE_ItemViewItemText || element == SE_ItemViewItemDecoration ||
                        element == SE_ItemViewItemCheckIndicator))
    {
        rect.translate(padding, 0);
        if (element == SE_ItemViewItemText)
        {
            rect.setWidth(std::max(0, rect.width() - 2 * padding));
        }
    }
    return rect;
}

QStyle::SubControl EditorStyle::hitTestComplexControl(ComplexControl control,
                                                      const QStyleOptionComplex* option,
                                                      const QPoint& position,
                                                      const QWidget* widgetOrNull) const
{
    // Hit tests follow the parts as laid out in subControlRect, not as the platform style would place them.
    if (control == CC_ToolButton || control == CC_GroupBox ||
        (control == CC_ScrollBar && isThinScrollBar(option, widgetOrNull) == true))
    {
        return QCommonStyle::hitTestComplexControl(control, option, position, widgetOrNull);
    }
    return QProxyStyle::hitTestComplexControl(control, option, position, widgetOrNull);
}

QRect EditorStyle::subControlRect(ComplexControl control,
                                  const QStyleOptionComplex* option,
                                  SubControl subControl,
                                  const QWidget* widgetOrNull) const
{
    if (control == CC_ToolButton)
    {
        return QCommonStyle::subControlRect(control, option, subControl, widgetOrNull);
    }
    if (const QStyleOptionSlider* bar =
            control == CC_ScrollBar ? qstyleoption_cast<const QStyleOptionSlider*>(option) : nullptr;
        bar != nullptr && isThinScrollBar(option, widgetOrNull) == true)
    {
        return ComputeThinScrollBarPart(*bar,
                                        subControl,
                                        proxy()->pixelMetric(PM_ScrollBarSliderMin, bar, widgetOrNull));
    }
    if (control == CC_GroupBox)
    {
        const QStyleOptionGroupBox* groupBox = qstyleoption_cast<const QStyleOptionGroupBox*>(option);
        if (groupBox != nullptr)
        {
            const GroupBoxLayout layout =
                ComputeGroupBoxLayout(*groupBox,
                                      MakeGroupTitleFont(widgetOrNull),
                                      proxy()->pixelMetric(PM_IndicatorWidth, option, widgetOrNull),
                                      proxy()->pixelMetric(PM_CheckBoxLabelSpacing, option, widgetOrNull));
            switch (subControl)
            {
                case SC_GroupBoxCheckBox:
                    return layout.CheckBox;
                case SC_GroupBoxLabel:
                    return layout.Label;
                case SC_GroupBoxContents:
                    return layout.Contents;
                case SC_GroupBoxFrame:
                    return groupBox->rect;
                default:
                    return {};
            }
        }
    }
    const QStyleOptionComboBox* combo =
        control == CC_ComboBox ? qstyleoption_cast<const QStyleOptionComboBox*>(option) : nullptr;
    if (combo == nullptr ||
        (subControl != SC_ComboBoxArrow && subControl != SC_ComboBoxEditField && subControl != SC_ComboBoxFrame))
    {
        return QProxyStyle::subControlRect(control, option, subControl, widgetOrNull);
    }
    // The field and arrow split the box exactly as sizeFromContents budgets it, whatever the platform style
    // would reserve, so a combo sized to its text always has room to show all of it.
    const int edgeWidth = GetEdgeWidth();
    const QRect inner = combo->rect.adjusted(edgeWidth, edgeWidth, -edgeWidth, -edgeWidth);
    QRect result = combo->rect;
    if (subControl == SC_ComboBoxArrow)
    {
        result = QRect(inner.right() + 1 - COMBO_ARROW_PADDING, inner.top(), COMBO_ARROW_PADDING, inner.height());
    }
    else if (subControl == SC_ComboBoxEditField)
    {
        result = QRect(inner.left() + INPUT_PADDING,
                       inner.top() + edgeWidth,
                       std::max(0, inner.width() - INPUT_PADDING - COMBO_ARROW_PADDING),
                       std::max(0, inner.height() - 2 * edgeWidth));
    }
    return visualRect(combo->direction, combo->rect, result);
}

QSize EditorStyle::sizeFromContents(ContentsType type,
                                    const QStyleOption* option,
                                    const QSize& contentsSize,
                                    const QWidget* widgetOrNull) const
{
    const int edgeWidth = GetEdgeWidth();
    switch (type)
    {
        case CT_MenuItem: {
            const QStyleOptionMenuItem* item = qstyleoption_cast<const QStyleOptionMenuItem*>(option);
            if (item == nullptr || HasMenuStateColumn(widgetOrNull) == false)
            {
                break;
            }
            if (item->menuItemType == QStyleOptionMenuItem::Separator)
            {
                return QSize(contentsSize.width(), MENU_SEPARATOR_HEIGHT);
            }
            if (IsMenuEntry(*item) == false)
            {
                break;
            }
            return measureStateColumnMenuItem(*item, widgetOrNull);
        }
        case CT_PushButton: {
            const bool isCompact = HasProperty(widgetOrNull, DENSITY_PROPERTY, "compact");
            const int vertical = isCompact == true ? COMPACT_BUTTON_PADDING_VERTICAL : BUTTON_PADDING_VERTICAL;
            const int horizontal = isCompact == true ? COMPACT_BUTTON_PADDING_HORIZONTAL : BUTTON_PADDING_HORIZONTAL;
            const QSize size = contentsSize + QSize(2 * (horizontal + edgeWidth), 2 * (vertical + edgeWidth));
            // A regular button is at least the control token tall, like the fields beside it; compact ones stay
            // as small as their label allows.
            return isCompact == true ? size : size.expandedTo(QSize(0, design::SIZE_CONTROL));
        }
        case CT_ToolButton: {
            // A menu button also holds its chevron, which the label never overlaps.
            const QStyleOptionToolButton* tool = qstyleoption_cast<const QStyleOptionToolButton*>(option);
            const bool isInstantMenu = tool != nullptr &&
                                       tool->features.testFlag(QStyleOptionToolButton::HasMenu) == true &&
                                       tool->features.testFlag(QStyleOptionToolButton::MenuButtonPopup) == false;
            const int indicator = isInstantMenu == true ? TOOL_BUTTON_MENU_INDICATOR_WIDTH : 0;
            return contentsSize + QSize(2 * TOOL_BUTTON_PADDING + indicator, 2 * TOOL_BUTTON_PADDING);
        }
        case CT_LineEdit:
            // The editor inside a spin box or combo box sits inside the field's own padding.
            if (widgetOrNull != nullptr &&
                (qobject_cast<const QAbstractSpinBox*>(widgetOrNull->parentWidget()) != nullptr ||
                 qobject_cast<const QComboBox*>(widgetOrNull->parentWidget()) != nullptr))
            {
                break;
            }
            return (contentsSize + QSize(2 * (INPUT_PADDING + edgeWidth), 2 * (INPUT_PADDING + edgeWidth)))
                .expandedTo(QSize(0, design::SIZE_CONTROL));
        case CT_SpinBox:
            return (QProxyStyle::sizeFromContents(type, option, contentsSize, widgetOrNull) +
                    QSize(0, 2 * INPUT_PADDING))
                .expandedTo(QSize(0, design::SIZE_CONTROL));
        case CT_TabBarTab: {
            // The tab bar already adds the padding of PM_TabBarTabHSpace and PM_TabBarTabVSpace; macOS would add
            // its own on top.
            QSize base = QCommonStyle::sizeFromContents(type, option, contentsSize, widgetOrNull);
            // Horizontal tabs are the header token tall, like dock headers, so every strip lines up.
            if (IsHorizontalTab(qstyleoption_cast<const QStyleOptionTab*>(option)) == true)
            {
                base = base.expandedTo(QSize(0, design::SIZE_HEADER));
            }
            if (IsIconOnlyDockTabBar(widgetOrNull, *this) == true)
            {
                return {pixelMetric(PM_TabBarIconSize, option, widgetOrNull) + 2 * ICON_ONLY_TAB_PADDING,
                        base.height()};
            }
            return base;
        }
        case CT_CheckBox:
            return QCommonStyle::sizeFromContents(type, option, contentsSize, widgetOrNull);
        case CT_GroupBox: {
            const QStyleOptionGroupBox* groupBox = qstyleoption_cast<const QStyleOptionGroupBox*>(option);
            if (groupBox == nullptr)
            {
                break;
            }
            // QGroupBox measures the title in its body font; the title is drawn larger, so measure it here.
            const GroupBoxLayout layout =
                ComputeGroupBoxLayout(*groupBox,
                                      MakeGroupTitleFont(widgetOrNull),
                                      proxy()->pixelMetric(PM_IndicatorWidth, option, widgetOrNull),
                                      proxy()->pixelMetric(PM_CheckBoxLabelSpacing, option, widgetOrNull));
            return layout.Minimum;
        }
        case CT_ComboBox: {
            // Thanks to The Qt Company, Qt 6.8 QComboBoxPrivate::recomputeSizeHint:
            // https://github.com/qt/qtbase/blob/v6.8.3/src/widgets/widgets/qcombobox.cpp
            // Qt budgets glyph ink bounds, which can omit trailing advance. Preserve its icon/size-policy
            // budget and add the largest advance deficit before reserving our field and arrow padding.
            // A combo sized to a minimum character count budgets that count, not its text, and cuts longer
            // choices. Its size must not follow the current choice: QComboBox caches its hints without asking
            // its layout to update when the choice changes, and a toolbar then lays it out narrower than the
            // later hint.
            const QStyleOptionComboBox* comboOptionOrNull = qstyleoption_cast<const QStyleOptionComboBox*>(option);
            const QComboBox* comboWidgetOrNull = qobject_cast<const QComboBox*>(widgetOrNull);
            const bool isCharacterBudget =
                comboWidgetOrNull != nullptr &&
                comboWidgetOrNull->sizeAdjustPolicy() == QComboBox::AdjustToMinimumContentsLengthWithIcon;
            foundation::int32 advancePaddingPixels =
                comboOptionOrNull != nullptr && isCharacterBudget == false
                    ? ComputeTextAdvancePaddingPixels(comboOptionOrNull->fontMetrics, comboOptionOrNull->currentText)
                    : 0;
            if (comboWidgetOrNull != nullptr && isCharacterBudget == false)
            {
                const QFontMetrics fontMetrics = comboWidgetOrNull->fontMetrics();
                const foundation::int32 itemCount = comboWidgetOrNull->count();
                for (foundation::int32 item = 0; item < itemCount; ++item)
                {
                    const foundation::int32 itemPaddingPixels =
                        ComputeTextAdvancePaddingPixels(fontMetrics, comboWidgetOrNull->itemText(item));
                    if (itemPaddingPixels > advancePaddingPixels)
                    {
                        advancePaddingPixels = itemPaddingPixels;
                    }
                }
                const foundation::int32 placeholderPaddingPixels =
                    ComputeTextAdvancePaddingPixels(fontMetrics, comboWidgetOrNull->placeholderText());
                if (placeholderPaddingPixels > advancePaddingPixels)
                {
                    advancePaddingPixels = placeholderPaddingPixels;
                }
            }
            return (contentsSize + QSize(advancePaddingPixels + 2 * edgeWidth + INPUT_PADDING + COMBO_ARROW_PADDING,
                                         2 * (INPUT_PADDING + edgeWidth)))
                .expandedTo(QSize(0, design::SIZE_CONTROL));
        }
        case CT_ItemViewItem: {
            const int padding =
                std::max(GetItemPadding(widgetOrNull),
                         GetItemPadding(widgetOrNull != nullptr ? widgetOrNull->parentWidget() : nullptr));
            // Rows are at least the row token tall, so lists and trees share one compact rhythm.
            return (QProxyStyle::sizeFromContents(type, option, contentsSize, widgetOrNull) +
                    QSize(2 * padding, 2 * padding))
                .expandedTo(QSize(0, design::SIZE_ROW));
        }
        case CT_HeaderSection:
            return QProxyStyle::sizeFromContents(type, option, contentsSize, widgetOrNull) +
                   QSize(2 * HEADER_PADDING, 2 * HEADER_PADDING + CONTROL_EDGE_WIDTH);
        default:
            break;
    }
    return QProxyStyle::sizeFromContents(type, option, contentsSize, widgetOrNull);
}

EditorStyle* GetEditorStyleOrNull()
{
    QStyle* current = QApplication::style();
    // The class has no Q_OBJECT, so the object name marks it rather than qobject_cast.
    if (current != nullptr && current->objectName() == QLatin1String(STYLE_OBJECT_NAME))
    {
        return static_cast<EditorStyle*>(current);
    }
    return nullptr;
}

void InstallEditorStyle()
{
    EditorStyle* style = GetEditorStyleOrNull();
    if (style == nullptr)
    {
        style = new EditorStyle;
        QApplication::setStyle(style);
        // Tooltips wrap at the design token's width wherever the editor runs; the style outlives every widget.
        QApplication::instance()->installEventFilter(new TooltipWidthFilter(style));
    }
    style->Refresh();
}
} // namespace ludus::editor
