#include "internal/notice_banner.h"

#include "design_tokens.h"
#include "internal/theme_colour.h"

#include <QApplication>
#include <QEvent>
#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPaintEvent>
#include <QPainter>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Where the first action goes in the banner's row: after the icon, headline, detail and progress bar.
constexpr int FIRST_ACTION_INDEX = 4;
/// Width of the progress bar and its height, kept on the spacing scale.
constexpr int PROGRESS_WIDTH = 160;
constexpr int PROGRESS_HEIGHT = design::SPACING_SMALL;

/// A label that shortens its text with an ellipsis instead of clipping it, and keeps the full text for text().
class ElidedLabel final : public QLabel
{
public:
    using QLabel::QLabel;

    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return {0, QLabel::minimumSizeHint().height()};
    }

protected:
    void paintEvent(QPaintEvent* /*event*/) override
    {
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        painter.setFont(font());
        painter.drawText(rect(),
                         static_cast<int>(Qt::AlignLeft | Qt::AlignVCenter),
                         fontMetrics().elidedText(text(), Qt::ElideRight, width()));
    }
};

design::ThemeColour GetSurfaceRole(NoticeSeverity severity) noexcept
{
    switch (severity)
    {
        case NoticeSeverity::Success:
            return design::ThemeColour::StatusSuccessSurface;
        case NoticeSeverity::Warning:
            return design::ThemeColour::StatusWarningSurface;
        case NoticeSeverity::Error:
            return design::ThemeColour::StatusDangerSurface;
        case NoticeSeverity::Info:
            break;
    }
    return design::ThemeColour::SurfaceRaised;
}

design::ThemeColour GetAccentRole(NoticeSeverity severity) noexcept
{
    switch (severity)
    {
        case NoticeSeverity::Success:
            return design::ThemeColour::StatusSuccess;
        case NoticeSeverity::Warning:
            return design::ThemeColour::StatusWarning;
        case NoticeSeverity::Error:
            return design::ThemeColour::StatusDanger;
        case NoticeSeverity::Info:
            break;
    }
    return design::ThemeColour::AccentPrimary;
}
} // namespace

NoticeColours GetNoticeColours(NoticeSeverity severity)
{
    NoticeColours colours;
    colours.Surface = GetThemeQColour(GetSurfaceRole(severity));
    colours.Accent = GetThemeQColour(GetAccentRole(severity));
    colours.Text = GetThemeQColour(design::ThemeColour::TextPrimary);
    return colours;
}

EditorIcon GetNoticeIcon(NoticeSeverity severity) noexcept
{
    switch (severity)
    {
        case NoticeSeverity::Success:
            return EditorIcon::Validate;
        case NoticeSeverity::Warning:
            return EditorIcon::Warning;
        case NoticeSeverity::Error:
            return EditorIcon::Error;
        case NoticeSeverity::Info:
            break;
    }
    return EditorIcon::Information;
}

QPixmap MakeTintedIconPixmap(EditorIcon icon, const QColor& colour, int logicalSize, qreal scale)
{
    QPixmap pixmap = GetEditorIcon(icon).pixmap(QSize(logicalSize, logicalSize), scale);
    QPainter painter(&pixmap);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(pixmap.rect(), colour);
    return pixmap;
}

NoticeBanner::NoticeBanner(const QString& objectNamePrefix, const QString& title, QWidget* parentOrNull)
    : QToolBar(title, parentOrNull), mContent(new QWidget(this)), mRow(new QHBoxLayout), mIcon(new QLabel(mContent)),
      mHeadline(new QLabel(mContent)), mDetail(new ElidedLabel(mContent)), mProgress(new QProgressBar(mContent)),
      mDetailsToggle(new QToolButton(mContent)), mDismiss(new QToolButton(mContent)),
      mDetailsLabel(new QLabel(mContent))
{
    setObjectName(objectNamePrefix);
    setMovable(false);
    setFloatable(false);
    setAutoFillBackground(true);
    mContent->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    QVBoxLayout* column = new QVBoxLayout(mContent);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(design::SPACING_EXTRA_SMALL);
    QHBoxLayout* row = mRow;
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(design::SPACING_SMALL);
    column->addLayout(row);

    mIcon->setObjectName(objectNamePrefix + QStringLiteral("Icon"));
    mIcon->setFixedSize(EDITOR_ICON_SIZE, EDITOR_ICON_SIZE);
    row->addWidget(mIcon);

    mHeadline->setObjectName(objectNamePrefix + QStringLiteral("Text"));
    mHeadline->setTextFormat(Qt::PlainText);
    mHeadline->setWordWrap(false);
    QFont headlineFont = mHeadline->font();
    headlineFont.setWeight(QFont::DemiBold);
    mHeadline->setFont(headlineFont);
    mHeadline->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    row->addWidget(mHeadline);

    mDetail->setObjectName(objectNamePrefix + QStringLiteral("Detail"));
    mDetail->setTextFormat(Qt::PlainText);
    mDetail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    row->addWidget(mDetail, 1);

    mProgress->setObjectName(objectNamePrefix + QStringLiteral("Progress"));
    mProgress->setTextVisible(false);
    mProgress->setFixedSize(PROGRESS_WIDTH, PROGRESS_HEIGHT);
    mProgress->hide();
    row->addWidget(mProgress);

    mDetailsToggle->setObjectName(objectNamePrefix + QStringLiteral("DetailsToggle"));
    mDetailsToggle->setText(tr("Details"));
    mDetailsToggle->setAutoRaise(true);
    mDetailsToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mDetailsToggle->setArrowType(Qt::DownArrow);
    mDetailsToggle->setCheckable(true);
    mDetailsToggle->setToolTip(tr("Show the technical details behind this message."));
    mDetailsToggle->hide();
    row->addWidget(mDetailsToggle);

    mDismiss->setObjectName(objectNamePrefix + QStringLiteral("Dismiss"));
    mDismiss->setText(QStringLiteral("\u2715"));
    mDismiss->setAutoRaise(true);
    mDismiss->setAccessibleName(tr("Dismiss notice"));
    row->addWidget(mDismiss);

    mDetailsLabel->setObjectName(objectNamePrefix + QStringLiteral("Details"));
    mDetailsLabel->setTextFormat(Qt::PlainText);
    mDetailsLabel->setWordWrap(true);
    mDetailsLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mDetailsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
    mDetailsLabel->setContentsMargins(EDITOR_ICON_SIZE + design::SPACING_SMALL, 0, 0, 0);
    mDetailsLabel->hide();
    column->addWidget(mDetailsLabel);

    connect(mDetailsToggle, &QToolButton::toggled, this, &NoticeBanner::SetDetailsExpanded);
    addWidget(mContent);
    applySeverity();
}

void NoticeBanner::SetSeverity(NoticeSeverity severity)
{
    mSeverity = severity;
    applySeverity();
}

void NoticeBanner::SetIcon(EditorIcon icon)
{
    mIconOverride = icon;
    mHasIconOverride = true;
    applySeverity();
}

void NoticeBanner::ClearIcon()
{
    mHasIconOverride = false;
    applySeverity();
}

void NoticeBanner::SetHeadline(const QString& headline)
{
    mHeadline->setText(headline);
}

void NoticeBanner::SetDetail(const QString& detail)
{
    mDetail->setText(detail);
}

void NoticeBanner::SetTextToolTip(const QString& toolTip)
{
    mHeadline->setToolTip(toolTip);
    mDetail->setToolTip(toolTip);
}

void NoticeBanner::SetDetails(const QString& details)
{
    mDetailsLabel->setText(details);
    const bool hasDetails = details.isEmpty() == false;
    mDetailsToggle->setVisible(hasDetails);
    mDetailsLabel->setVisible(hasDetails == true && mIsDetailsExpanded == true);
}

void NoticeBanner::SetDetailsExpanded(bool isExpanded)
{
    mIsDetailsExpanded = isExpanded;
    mDetailsToggle->setArrowType(isExpanded == true ? Qt::UpArrow : Qt::DownArrow);
    mDetailsToggle->setToolTip(isExpanded == true ? tr("Hide the technical details.")
                                                  : tr("Show the technical details behind this message."));
    if (mDetailsToggle->isChecked() != isExpanded)
    {
        const QSignalBlocker blocker(mDetailsToggle);
        mDetailsToggle->setChecked(isExpanded);
    }
    mDetailsLabel->setVisible(isExpanded == true && mDetailsLabel->text().isEmpty() == false);
    mContent->updateGeometry();
    updateGeometry();
}

void NoticeBanner::SetProgressVisible(bool isVisible)
{
    mProgress->setVisible(isVisible);
}

QPushButton* NoticeBanner::AddAction(const QString& objectName, const QString& label)
{
    QPushButton* button = new QPushButton(label, mContent);
    button->setObjectName(objectName);
    if (mActionCount == 0)
    {
        button->setProperty("visualRole", QStringLiteral("primary"));
    }
    mRow->insertWidget(FIRST_ACTION_INDEX + mActionCount, button);
    ++mActionCount;
    return button;
}

QList<QWidget*> NoticeBanner::GetActionOrder() const
{
    QList<QWidget*> widgets;
    for (int index = FIRST_ACTION_INDEX; index < mRow->count(); ++index)
    {
        widgets.append(mRow->itemAt(index)->widget());
    }
    return widgets;
}

void NoticeBanner::changeEvent(QEvent* event)
{
    QToolBar::changeEvent(event);
    // A theme switch repaints with new token values; the banner's own colours must follow it.
    if (event->type() == QEvent::ApplicationPaletteChange && mIsApplyingSeverity == false)
    {
        applySeverity();
    }
}

void NoticeBanner::paintEvent(QPaintEvent* event)
{
    // The editor style paints every toolbar in the workspace colour, so the severity's surface is painted here, over
    // it, leaving the toolbar's bottom rule.
    QToolBar::paintEvent(event);
    QPainter painter(this);
    QRect surface = rect();
    surface.setHeight(surface.height() - 1);
    painter.fillRect(surface, GetNoticeColours(mSeverity).Surface);
}

void NoticeBanner::applySeverity()
{
    mIsApplyingSeverity = true;
    const NoticeColours colours = GetNoticeColours(mSeverity);
    QPalette bannerPalette = QApplication::palette();
    bannerPalette.setColor(QPalette::Window, colours.Surface);
    bannerPalette.setColor(QPalette::WindowText, colours.Text);
    bannerPalette.setColor(QPalette::ButtonText, colours.Text);
    setPalette(bannerPalette);
    mContent->setPalette(bannerPalette);
    const EditorIcon icon = mHasIconOverride == true ? mIconOverride : GetNoticeIcon(mSeverity);
    mIcon->setPixmap(MakeTintedIconPixmap(icon, colours.Accent, EDITOR_ICON_SIZE, devicePixelRatioF()));
    mIsApplyingSeverity = false;
}
} // namespace ludus::editor
