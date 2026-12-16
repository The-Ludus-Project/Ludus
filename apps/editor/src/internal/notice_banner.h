#pragma once

// A compact notification bar: one line with an icon, a headline, one sentence of detail, its actions on the right
// and an optional expandable area for technical detail. Every notification that sits above the workspace uses it,
// so severity, spacing and action placement are the same everywhere: the primary action first, the secondary
// actions next, then Details, then the dismiss button. The setup notice is its first user.

#include "internal/editor_icons.h"
#include "internal/notice_severity.h"

#include <ludus/foundation/base/compiler.h>

#include <QColor>
#include <QPalette>
#include <QPixmap>
#include <QString>
#include <QToolBar>

class QHBoxLayout;
class QLabel;
class QPaintEvent;
class QProgressBar;
class QPushButton;
class QToolButton;
class QWidget;

namespace ludus::editor
{
/// The colours a severity uses on a banner or status indicator, from the current theme.
struct NoticeColours final
{
    /// The banner's fill.
    QColor Surface;
    /// The icon and the severity word's colour; readable on Surface.
    QColor Accent;
    /// Headline, detail and button text; readable on Surface.
    QColor Text;
};

[[nodiscard]] NoticeColours GetNoticeColours(NoticeSeverity severity);

/// The icon that says a severity: information, validate, warning or error.
[[nodiscard]] EditorIcon GetNoticeIcon(NoticeSeverity severity) noexcept;

/// The icon of a severity as a pixmap of side logicalSize in colour. The icon engine draws in the application's text
/// colour; this recolours it so the severity, not the theme's text, decides the colour.
[[nodiscard]] QPixmap MakeTintedIconPixmap(EditorIcon icon, const QColor& colour, int logicalSize, qreal scale);

/// A banner over the workspace. UI-thread only. The widget is a toolbar so it docks above the others; children are
/// named <objectNamePrefix>Icon, Text, Detail, Progress, Details, DetailsToggle and Dismiss, and each action by the
/// object name AddAction was given.
class NoticeBanner final : public QToolBar
{
    Q_OBJECT
public:
    NoticeBanner(const QString& objectNamePrefix, const QString& title, QWidget* parentOrNull = nullptr);

    /// Tint the banner, and unless an icon was chosen with SetIcon, use the severity's icon.
    void SetSeverity(NoticeSeverity severity);
    [[nodiscard]] LUDUS_INLINE NoticeSeverity GetSeverity() const noexcept
    {
        return mSeverity;
    }
    /// An icon other than the severity's, for example the information icon on a routine update. Reset by
    /// ClearIcon.
    void SetIcon(EditorIcon icon);
    void ClearIcon();

    /// The bold first sentence.
    void SetHeadline(const QString& headline);
    /// One more sentence, shortened with an ellipsis when the bar is narrow; the tooltip has all of it.
    void SetDetail(const QString& detail);
    /// The tooltip of the headline and the detail.
    void SetTextToolTip(const QString& toolTip);
    /// The technical text of the expandable area. Empty hides the Details button and the area.
    void SetDetails(const QString& details);
    void SetDetailsExpanded(bool isExpanded);
    [[nodiscard]] LUDUS_INLINE bool IsDetailsExpanded() const noexcept
    {
        return mIsDetailsExpanded;
    }
    /// Show a progress bar; a range of 0 to 0 is an indeterminate bar.
    void SetProgressVisible(bool isVisible);
    /// An action button on the right, after the earlier actions. The first one added is the primary action.
    QPushButton* AddAction(const QString& objectName, const QString& label);
    [[nodiscard]] LUDUS_INLINE QProgressBar* GetProgress() const noexcept
    {
        return mProgress;
    }
    [[nodiscard]] LUDUS_INLINE QToolButton* GetDismiss() const noexcept
    {
        return mDismiss;
    }
    [[nodiscard]] LUDUS_INLINE QLabel* GetHeadline() const noexcept
    {
        return mHeadline;
    }
    [[nodiscard]] LUDUS_INLINE QLabel* GetDetail() const noexcept
    {
        return mDetail;
    }
    [[nodiscard]] LUDUS_INLINE QLabel* GetDetailsLabel() const noexcept
    {
        return mDetailsLabel;
    }
    [[nodiscard]] LUDUS_INLINE QToolButton* GetDetailsToggle() const noexcept
    {
        return mDetailsToggle;
    }
    /// The widgets between the text and the dismiss button, in the order they are laid out; tests use it to prove
    /// every banner puts its actions in the same place.
    [[nodiscard]] QList<QWidget*> GetActionOrder() const;

protected:
    void changeEvent(QEvent* event) override;
    void paintEvent(QPaintEvent* event) override;

private:
    void applySeverity();

    // Assigned in the constructor; nonnull for the widget's lifetime.
    QWidget* mContent;
    QHBoxLayout* mRow;
    QLabel* mIcon;
    QLabel* mHeadline;
    QLabel* mDetail;
    QProgressBar* mProgress;
    QToolButton* mDetailsToggle;
    QToolButton* mDismiss;
    QLabel* mDetailsLabel;
    int mActionCount = 0;
    NoticeSeverity mSeverity = NoticeSeverity::Info;
    EditorIcon mIconOverride = EditorIcon::Information;
    bool mHasIconOverride = false;
    bool mIsDetailsExpanded = false;
    bool mIsApplyingSeverity = false;
};
} // namespace ludus::editor
