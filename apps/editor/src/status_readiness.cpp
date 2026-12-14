#include "internal/status_readiness.h"

#include "design_tokens.h"
#include "internal/notice_banner.h"
#include "internal/theme_colour.h"

#include <QApplication>
#include <QEvent>
#include <QIcon>
#include <QPalette>
#include <QSizePolicy>

namespace ludus::editor
{
namespace
{
/// Standard icon side in logical pixels; the status bar is denser than the toolbars.
constexpr int STATUS_ICON_SIZE = 16;
} // namespace

StatusReadinessIndicator::StatusReadinessIndicator(QWidget* parentOrNull) : QToolButton(parentOrNull)
{
    setObjectName(QStringLiteral("projectReadiness"));
    setAutoRaise(true);
    setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    setIconSize(QSize(STATUS_ICON_SIZE, STATUS_ICON_SIZE));
    setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    setFocusPolicy(Qt::TabFocus);
    applySeverity();
}

void StatusReadinessIndicator::SetReadiness(NoticeSeverity severity, const QString& phrase, const QString& toolTip)
{
    mSeverity = severity;
    setText(phrase);
    setToolTip(toolTip);
    setAccessibleName(phrase);
    setAccessibleDescription(toolTip);
    applySeverity();
}

void StatusReadinessIndicator::changeEvent(QEvent* event)
{
    QToolButton::changeEvent(event);
    if (event->type() == QEvent::ApplicationPaletteChange && mIsApplyingSeverity == false)
    {
        applySeverity();
    }
}

void StatusReadinessIndicator::applySeverity()
{
    mIsApplyingSeverity = true;
    const NoticeColours colours = GetNoticeColours(mSeverity);
    // Info is quiet: secondary text and the accent icon. The other severities colour the words and the icon alike.
    const QColor textColour =
        mSeverity == NoticeSeverity::Info ? GetThemeQColour(design::ThemeColour::TextSecondary) : colours.Accent;
    QPalette indicatorPalette = QApplication::palette();
    indicatorPalette.setColor(QPalette::ButtonText, textColour);
    indicatorPalette.setColor(QPalette::WindowText, textColour);
    setPalette(indicatorPalette);
    setIcon(
        QIcon(MakeTintedIconPixmap(GetNoticeIcon(mSeverity), colours.Accent, STATUS_ICON_SIZE, devicePixelRatioF())));
    mIsApplyingSeverity = false;
}
} // namespace ludus::editor
