#pragma once

// The status bar's project readiness item. The status line says what the Editor is doing ("Ready", "Building");
// this item says whether the project can build and run ("Setup needs repair"). They are separate widgets so one
// sentence never claims both, and the item opens the repair guidance instead of repeating it.

#include "internal/notice_severity.h"

#include <ludus/foundation/base/compiler.h>

#include <QString>
#include <QToolButton>

namespace ludus::editor
{
/// A flat status bar button: a severity-tinted icon and a short phrase. Clicking it is the host's call (it opens the
/// guidance or runs a check). UI-thread only.
class StatusReadinessIndicator final : public QToolButton
{
    Q_OBJECT
public:
    explicit StatusReadinessIndicator(QWidget* parentOrNull = nullptr);

    /// Show phrase in severity's colour with its icon. toolTip says what the state means and what clicking does.
    void SetReadiness(NoticeSeverity severity, const QString& phrase, const QString& toolTip);
    [[nodiscard]] LUDUS_INLINE NoticeSeverity GetSeverity() const noexcept
    {
        return mSeverity;
    }

protected:
    void changeEvent(QEvent* event) override;

private:
    void applySeverity();

    NoticeSeverity mSeverity = NoticeSeverity::Info;
    bool mIsApplyingSeverity = false;
};
} // namespace ludus::editor
