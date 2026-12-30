#include "internal/disclosure_button.h"

#include "design_tokens.h"
#include "internal/theme_fonts.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QPaintEvent>
#include <QPainter>
#include <QPalette>
#include <QStyle>
#include <QStyleOption>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 CHEVRON_BOX = design::SPACING_LARGE;
constexpr int32 FOCUS_WIDTH = design::SPACING_EXTRA_SMALL / 2;
} // namespace

DisclosureButton::DisclosureButton(const QString& title, QWidget* parentOrNull) : QToolButton(parentOrNull)
{
    setText(title);
    setAutoRaise(true);
    setArrowType(Qt::DownArrow);
    setIconSize(QSize(CHEVRON_BOX, CHEVRON_BOX));
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    if (title.isEmpty() == false)
    {
        setCheckable(true);
        setFocusPolicy(Qt::TabFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setFont(MakeTypeFont(font(), TypeRole::Title));
        setAccessibleName(title);
        setToolTip(title);
        connect(this, &QToolButton::toggled, this, [this](bool isExpanded) {
            setArrowType(isExpanded == true ? Qt::DownArrow : Qt::RightArrow);
            update();
        });
        SetExpanded(false);
    }
}

void DisclosureButton::SetExpanded(bool isExpanded)
{
    if (isCheckable() == true)
    {
        setChecked(isExpanded);
    }
    setArrowType(isExpanded == true ? Qt::DownArrow : Qt::RightArrow);
    update();
}

QSize DisclosureButton::sizeHint() const
{
    const QSize base = QToolButton::sizeHint();
    if (text().isEmpty() == true)
    {
        return QSize(CHEVRON_BOX, foundation::math::Max(base.height(), CHEVRON_BOX));
    }
    const int32 height =
        foundation::math::Max(design::SIZE_CONTROL, fontMetrics().height() + 2 * design::SPACING_EXTRA_SMALL);
    const int32 width = 2 * design::SPACING_EXTRA_SMALL + CHEVRON_BOX + design::SPACING_EXTRA_SMALL +
                        fontMetrics().horizontalAdvance(text());
    return QSize(width, height);
}

QSize DisclosureButton::minimumSizeHint() const
{
    const QSize preferred = sizeHint();
    if (text().isEmpty() == true)
    {
        return preferred;
    }
    return QSize(foundation::math::Min(preferred.width(), CHEVRON_BOX + 2 * design::SPACING_EXTRA_SMALL),
                 preferred.height());
}

void DisclosureButton::paintEvent(QPaintEvent* event)
{
    static_cast<void>(event);
    QPainter painter(this);
    const bool isTitled = text().isEmpty() == false;
    if (isEnabled() == true && isTitled == true && (underMouse() == true || isDown() == true))
    {
        painter.fillRect(rect(), palette().color(QPalette::AlternateBase));
    }

    const int32 leading = isTitled == true ? design::SPACING_EXTRA_SMALL : 0;
    const QRect chevron(leading, (height() - CHEVRON_BOX) / 2, CHEVRON_BOX, CHEVRON_BOX);
    QStyleOption arrow;
    arrow.initFrom(this);
    arrow.rect = QStyle::visualRect(layoutDirection(), rect(), chevron);
    arrow.state = QStyle::State_None;
    if (isEnabled() == true)
    {
        arrow.state |= QStyle::State_Enabled;
    }
    // The editor style moves a menu's down chevron to the trailing edge; a disclosure chevron is drawn on the
    // leading side in both states.
    const QColor colour =
        palette().color(isEnabled() == true ? QPalette::Active : QPalette::Disabled, QPalette::ButtonText);
    style()->drawPrimitive(arrowType() == Qt::DownArrow ? QStyle::PE_IndicatorArrowDown
                                                        : QStyle::PE_IndicatorArrowRight,
                           &arrow,
                           &painter,
                           this);

    if (isTitled == true)
    {
        const int32 textStart = leading + CHEVRON_BOX + design::SPACING_EXTRA_SMALL;
        const QRect textRect(textStart,
                             0,
                             foundation::math::Max(0, width() - textStart - design::SPACING_EXTRA_SMALL),
                             height());
        const QRect visualText = QStyle::visualRect(layoutDirection(), rect(), textRect);
        const QString shown = fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width());
        painter.setPen(colour);
        painter.drawText(
            visualText,
            static_cast<int32>(QStyle::visualAlignment(layoutDirection(), Qt::AlignLeft | Qt::AlignVCenter).toInt()),
            shown);
    }

    if (hasFocus() == true && isEnabled() == true)
    {
        // An underline in the accent colour marks keyboard focus while the header keeps the same flat shape.
        painter.fillRect(QRect(0, height() - FOCUS_WIDTH, width(), FOCUS_WIDTH),
                         palette().color(QPalette::Link)); // The editor palette maps Link to the accent.
    }
}
} // namespace ludus::editor
