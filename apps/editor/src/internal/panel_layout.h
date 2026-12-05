#pragma once

#include "design_tokens.h"
#include "internal/editor_style.h"

#include <QComboBox>
#include <QFontMetrics>
#include <QFormLayout>
#include <QLabel>
#include <QLayout>
#include <QList>
#include <QMargins>
#include <QSize>
#include <QSizePolicy>
#include <QString>
#include <Qt>

QT_BEGIN_NAMESPACE
class QWidget;
QT_END_NAMESPACE

namespace ludus::editor
{
/// A wrapping text label for a panel: it takes whatever width its row gives it, wraps its words at that width, and
/// is exactly as tall as the wrapped text, whatever the width.
///
/// A plain word-wrapped QLabel reports its minimum height at its narrowest width, one word to a line. A dock takes
/// that as the least height it can have, so a few sentences of help text made the dock taller than the window and
/// squeezed the World viewport, and where a dock was given less than that the rows below were laid out over the
/// rows above. This label reports one line as its minimum and its wrapped height as its height for a width, so a
/// panel that scrolls (see MakeScrollingPanel) is never shorter than its text needs.
/// GUI thread only.
class WrappingLabel final : public QLabel
{
public:
    WrappingLabel(const QString& text, QWidget* parentOrNull) : QLabel(text, parentOrNull)
    {
        setWordWrap(true);
        setTextFormat(Qt::PlainText);
        // The row gives the label its width; its words never ask for more.
        QSizePolicy policy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
    }

    /// One line tall and as narrow as the row allows; the wrapped height comes from heightForWidth.
    [[nodiscard]] QSize minimumSizeHint() const override
    {
        const QMargins margins = contentsMargins();
        return {margins.left() + margins.right(), fontMetrics().lineSpacing() + margins.top() + margins.bottom()};
    }
};

/// Sets a form up the way every panel reads best: labels left-aligned beside their fields (not right-aligned across
/// a gap), fields growing to the row's width unless their size policy forbids it, and a row whose label and field
/// do not both fit stacking the field under its label instead of clipping either. The platform style would
/// otherwise choose all three, and the macOS style picks right-aligned labels and fields that never grow.
inline void ConfigureForm(QFormLayout& inoutForm)
{
    inoutForm.setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    inoutForm.setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    inoutForm.setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    inoutForm.setRowWrapPolicy(QFormLayout::WrapLongRows);
    inoutForm.setHorizontalSpacing(design::SPACING_MEDIUM);
    inoutForm.setVerticalSpacing(design::SPACING_SMALL);
}

/// Makes a combo box show its whole popup and give up width to its row: it is as wide as minimumContentsLength
/// characters of its widest choice need, never wider than its row, and its popup lists every choice at once in an
/// opaque list that is at least as wide as its widest choice.
inline void ConfigureChoice(QComboBox& inoutChoice, int minimumContentsLength)
{
    inoutChoice.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    inoutChoice.setMinimumContentsLength(minimumContentsLength);
    // The platform style opens a macOS choice as a menu laid over the field and the rows below it. The editor style
    // opens a choice marked this way as a list under its field instead.
    inoutChoice.setProperty(LIST_POPUP_PROPERTY, true);
}

/// Lays its sections out side by side in equal columns while every column can keep at least a minimum width, and
/// one under the other at the full width when it cannot. A bottom dock is wide and short, so two sections that would
/// stack to a tall panel sit beside one another; in a narrow dock they stack, and each section wraps its own text at
/// its own width. It gives its height for a width, so the panel can tell how tall it has to be at the width it has.
/// GUI thread only.
class SectionColumns final : public QLayout
{
public:
    /// spacingPixels separates the sections. A column is never narrower than minimumColumnCharacters average
    /// characters of the parent widget's font, so the minimum follows the font size; preferredColumnCharacters is the
    /// width a column asks for, which sets the height a dock opens with.
    SectionColumns(QWidget* parentOrNull,
                   int spacingPixels,
                   int minimumColumnCharacters,
                   int preferredColumnCharacters);
    ~SectionColumns() override;
    SectionColumns(const SectionColumns&) = delete;
    SectionColumns& operator=(const SectionColumns&) = delete;

    void addItem(QLayoutItem* item) override;
    [[nodiscard]] int count() const override;
    [[nodiscard]] QLayoutItem* itemAt(int index) const override;
    [[nodiscard]] QLayoutItem* takeAt(int index) override;
    [[nodiscard]] Qt::Orientations expandingDirections() const override;
    [[nodiscard]] bool hasHeightForWidth() const override;
    [[nodiscard]] int heightForWidth(int width) const override;
    void setGeometry(const QRect& rectangle) override;
    /// Every section at its preferred column width, as tall as the tallest section at that width.
    [[nodiscard]] QSize sizeHint() const override;
    /// The narrowest section, as tall as the tallest section's own minimum: a panel that scrolls needs no more.
    [[nodiscard]] QSize minimumSize() const override;
    /// Whether sections of this width sit side by side.
    [[nodiscard]] bool IsSideBySide(int width) const;

private:
    /// Places the sections in area (when shouldPlace) and returns the height they need.
    [[nodiscard]] int arrange(const QRect& area, bool shouldPlace) const;
    [[nodiscard]] int sectionHeight(const QLayoutItem& item, int width) const;
    [[nodiscard]] int columnWidthFor(int characters) const;

    QList<QLayoutItem*> mItems;
    int mMinimumColumnCharacters;
    int mPreferredColumnCharacters;
};
} // namespace ludus::editor
