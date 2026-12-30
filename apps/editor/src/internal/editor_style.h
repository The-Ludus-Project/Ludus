#pragma once

#include <QPalette>
#include <QProxyStyle>

class QStyleOptionMenuItem;

namespace ludus::editor
{
/// Dynamic property naming the padding, in logical pixels, an item view adds around each row.
inline constexpr const char* ITEM_PADDING_PROPERTY = "itemPadding";
/// Row padding of the Welcome recent-projects list.
inline constexpr int RECENT_PROJECT_ITEM_PADDING = 8;

/// Dynamic property on a menu (set to true) whose items the editor style lays out in one column of state marks, one of
/// icons and one of text, so every label starts at the same edge whether or not an item has an icon, and a switch shows
/// whether it is on in a box like a check box's, whatever the platform style would draw. The viewport toolbar's
/// overflow menu uses it, because the platform style draws a switch's state only when it is on, or not at all.
inline constexpr const char* MENU_STATE_COLUMN_PROPERTY = "menuStateColumn";

/// Dynamic property on a combo box (set to true) whose choices the editor style opens as a list under the field on
/// every platform. The macOS style would open them as a menu laid over the field and the rows below it, with the
/// current choice on the field, so a three-choice list hid the row under it and read as an overlap.
inline constexpr const char* LIST_POPUP_PROPERTY = "listPopup";

/// The editor palette: the platform palette with every role the widgets read taken from the design tokens, so the
/// style needs no per-widget colour rules. Appearance and contrast pick the token set.
[[nodiscard]] QPalette MakeEditorPalette(const QPalette& platform, bool isDark, bool isHighContrast);

/// Control geometry and state painting for every widget, over the platform style: flat controls with a one pixel
/// edge, fields on the input surface, the hover and pressed surfaces for pointer feedback, the accent for focus,
/// selection and the primary action, and an accent underline on the selected tab. Icon sizes, control, row and
/// header heights come from the size tokens (config/design-tokens.json). It replaces
/// the window-wide style sheet; colours come from the palette and the tokens, widths from the contrast preference.
///
/// A widget opts into a variant with the "visualRole" dynamic property: "primary" (the accent action), "secondary"
/// (a quieter label), "segment" (one button of a segmented control) or "toggle" (a checkable tool button that switches
/// a mode, such as a viewport's Force raster: when on it fills with the accent, unlike a disclosure button) or "ghost"
/// (a combo box or push button in a toolbar row: no fill or edge at rest, the raised surface and control edge on hover
/// or while open, and the focus ring, so its menus read like the row's tool buttons). Toolbar separators are a short
/// rule in the subtle border colour.
///
/// A dialog fills one button with the accent: its visible "primary" button, or its default button when it shows none.
/// A default button beside a primary one keeps the accent edge, since Return presses it.
///
/// Tab labels take the primary text colour on the selected or hovered tab and the secondary one elsewhere, whatever
/// palette the platform gives the tab bar class (macOS gives it near-black text). Close buttons sit at the trailing
/// edge on every platform and show on the selected and hovered tab only, or as a dot on a modified tab.
///
/// The controls the editor draws itself (push and tool buttons, check boxes, group boxes and the tabs of a tab widget)
/// take their geometry from the common style, not the platform one, so they look and measure the same everywhere. On
/// macOS the platform style would otherwise draw them natively: inset bevels that clip compact buttons, grey toggles,
/// rounded group cards and centred, small tabs.
class EditorStyle final : public QProxyStyle
{
public:
    EditorStyle();
    /// An editor style over the given platform style, which it takes ownership of; tests use it to stand in for a
    /// platform whose native drawing differs from the one running them.
    explicit EditorStyle(QStyle* baseStyle);

    /// Re-read the appearance, tokens and theme preferences from the application palette. Call after either changes.
    void Refresh();

    void polish(QWidget* widget) override;
    void unpolish(QWidget* widget) override;
    void drawPrimitive(PrimitiveElement element,
                       const QStyleOption* option,
                       QPainter* painter,
                       const QWidget* widgetOrNull) const override;
    void drawControl(ControlElement element,
                     const QStyleOption* option,
                     QPainter* painter,
                     const QWidget* widgetOrNull) const override;
    void drawComplexControl(ComplexControl control,
                            const QStyleOptionComplex* option,
                            QPainter* painter,
                            const QWidget* widgetOrNull) const override;
    [[nodiscard]] SubControl hitTestComplexControl(ComplexControl control,
                                                   const QStyleOptionComplex* option,
                                                   const QPoint& position,
                                                   const QWidget* widgetOrNull) const override;
    [[nodiscard]] QRect subControlRect(ComplexControl control,
                                       const QStyleOptionComplex* option,
                                       SubControl subControl,
                                       const QWidget* widgetOrNull) const override;
    [[nodiscard]] QRect
    subElementRect(SubElement element, const QStyleOption* option, const QWidget* widgetOrNull) const override;
    [[nodiscard]] QSize sizeFromContents(ContentsType type,
                                         const QStyleOption* option,
                                         const QSize& contentsSize,
                                         const QWidget* widgetOrNull) const override;
    [[nodiscard]] int
    pixelMetric(PixelMetric metric, const QStyleOption* optionOrNull, const QWidget* widgetOrNull) const override;
    [[nodiscard]] int styleHint(StyleHint hint,
                                const QStyleOption* optionOrNull,
                                const QWidget* widgetOrNull,
                                QStyleHintReturn* outReturnDataOrNull) const override;

    /// Width of a control edge in logical pixels; high contrast thickens it.
    [[nodiscard]] int GetEdgeWidth() const noexcept;
    /// Width of the focus ring in logical pixels; high contrast thickens it.
    [[nodiscard]] int GetFocusRingWidth() const noexcept;
    /// Fill of a text field, spin box or combo box drawn with palette: the input surface token, unless the owner gave
    /// the field a base colour of its own.
    [[nodiscard]] QColor GetFieldFill(const QPalette& palette) const;

private:
    /// The edge of a field or button that does not have focus: the quiet subtle border at rest, the control edge
    /// under the pointer and always in high contrast.
    [[nodiscard]] QColor getRestingEdge(bool isHovered) const;
    /// Whether scroll bars are drawn thin by this style: everywhere the platform's own do not float and fade.
    [[nodiscard]] bool isThinScrollBar(const QStyleOption* optionOrNull, const QWidget* widgetOrNull) const;
    /// The size and the painting of one item of a menu with MENU_STATE_COLUMN_PROPERTY.
    [[nodiscard]] QSize measureStateColumnMenuItem(const QStyleOptionMenuItem& item, const QWidget* menuOrNull) const;
    void drawStateColumnMenuItem(const QStyleOptionMenuItem& item, QPainter* painter, const QWidget* menuOrNull) const;

    struct Colours final
    {
        QColor Workspace;
        QColor Panel;
        QColor Raised;
        QColor Input;
        QColor Hover;
        QColor Pressed;
        QColor ScrollThumb;
        QColor ScrollThumbActive;
        QColor Text;
        QColor Secondary;
        QColor Border;
        QColor SubtleBorder;
        QColor Accent;
        QColor AccentActive;
        QColor AccentText;
        QColor Selected;
        QColor Disabled;
    };
    Colours mColours;
    bool mIsHighContrast = false;
};

/// Install an EditorStyle as the application style once, then refresh it from the current palette and preferences.
void InstallEditorStyle();

/// The installed editor style, or null before InstallEditorStyle runs.
[[nodiscard]] EditorStyle* GetEditorStyleOrNull();
} // namespace ludus::editor
