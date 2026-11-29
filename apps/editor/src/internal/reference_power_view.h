#pragma once

#include <QSharedPointer>
#include <QWidget>

namespace ludus::editor
{
struct ReferencePowerPractice;

/// Tab in Reference Capture that measures matched raw captures on a planar receiver.
class ReferencePowerView final : public QWidget
{
public:
    explicit ReferencePowerView(QWidget* parentOrNull = nullptr);

private:
    ReferencePowerView(QWidget* parentOrNull, const QSharedPointer<const ReferencePowerPractice>& practice);
};
} // namespace ludus::editor
