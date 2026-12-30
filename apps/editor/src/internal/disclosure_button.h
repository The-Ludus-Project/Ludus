#pragma once

#include <QString>
#include <QToolButton>

namespace ludus::editor
{
/// Disclosure control shared by the entity inspector and render graph Properties. The chevron stays on the leading
/// side whether the section is collapsed or expanded, and the control never takes the framed look of a checked button.
/// GUI thread only.
class DisclosureButton final : public QToolButton
{
public:
    /// An empty title makes the icon-only chevron that sits before an entity section's separate title.
    DisclosureButton(const QString& title, QWidget* parentOrNull);

    void SetExpanded(bool isExpanded);

    [[nodiscard]] QSize sizeHint() const override;
    [[nodiscard]] QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
};
} // namespace ludus::editor
