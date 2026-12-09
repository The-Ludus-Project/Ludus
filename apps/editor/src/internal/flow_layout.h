#pragma once

#include <ludus/foundation/base/types.h>

#include <QLayout>
#include <QList>

namespace ludus::editor
{
/// Lays its items out in one row at their size hints while they fit. When they do not, they wrap into a grid of
/// equal cells as wide as the widest item, stretched to fill each row, so a row of buttons in a narrow dock grows
/// taller instead of clipping a label ("Import WAV / FL") and the wrapped buttons line up instead of leaving a
/// ragged edge. A row narrower than the widest item gives every item the whole row. Hidden items take no space, except
/// that a hidden widget whose size policy retains its size when hidden keeps its share of the layout's height: the
/// other items close up around it, but the layout grows no taller when it appears, so a command that comes and goes
/// does not move what sits below the row.
/// A layout that keeps natural widths wraps like text instead: every item keeps its own width and a row ends where
/// the next item no longer fits. GUI thread only.
class FlowLayout final : public QLayout
{
public:
    /// spacingPixels separates neighbouring items across and between rows.
    FlowLayout(QWidget* parentOrNull, foundation::int32 spacingPixels);
    ~FlowLayout() override;
    /// Whether wrapped items keep their own widths (a row ends where the next item no longer fits) instead of
    /// forming a grid of equal cells stretched to the row. Off by default.
    void SetKeepsNaturalWidths(bool shouldKeep);
    /// Whether an item shorter than its row sits in the middle of the row's height instead of at its top. Off by
    /// default.
    void SetCentresItemsVertically(bool shouldCentre);
    /// A widget that starts at its minimum width and takes the room left at the end of its row, so a label that can
    /// shorten itself gives way before the other items wrap, and the items after it stay at the row's far end. Null
    /// for none.
    void SetFlexibleWidget(QWidget* widgetOrNull);
    /// Adds widget before the item at index (the end when index is past the last), as QBoxLayout::insertWidget does.
    void InsertWidget(foundation::int32 index, QWidget* widget);
    /// The position of the item that holds widget, or -1.
    [[nodiscard]] foundation::int32 IndexOfWidget(const QWidget* widget) const;
    FlowLayout(const FlowLayout&) = delete;
    FlowLayout& operator=(const FlowLayout&) = delete;

    void addItem(QLayoutItem* item) override;
    [[nodiscard]] int count() const override;
    [[nodiscard]] QLayoutItem* itemAt(int index) const override;
    [[nodiscard]] QLayoutItem* takeAt(int index) override;
    [[nodiscard]] Qt::Orientations expandingDirections() const override;
    [[nodiscard]] bool hasHeightForWidth() const override;
    [[nodiscard]] int heightForWidth(int width) const override;
    void setGeometry(const QRect& rectangle) override;
    /// Every item in one row.
    [[nodiscard]] QSize sizeHint() const override;
    /// The widest single item: the narrowest the row can be without clipping one.
    [[nodiscard]] QSize minimumSize() const override;

private:
    /// Places the items in area (when shouldPlace) and returns the height they need.
    [[nodiscard]] foundation::int32 arrange(const QRect& area, bool shouldPlace) const;
    /// How far down a row an item of itemHeight sits when items are centred, else 0.
    [[nodiscard]] foundation::int32 centringOffset(foundation::int32 rowHeight, foundation::int32 itemHeight) const;
    /// The width an item asks for before any spare room is shared.
    [[nodiscard]] foundation::int32 basisWidth(const QLayoutItem& item) const;
    /// Whether item is a hidden widget that keeps its size when hidden: counted toward the height, never placed.
    [[nodiscard]] static bool isReservedWhileHidden(const QLayoutItem& item);
    [[nodiscard]] bool isFlexible(const QLayoutItem& item) const
    {
        return mFlexibleWidgetOrNull != nullptr && item.widget() == mFlexibleWidgetOrNull;
    }

    QList<QLayoutItem*> mItems;
    bool mShouldKeepNaturalWidths = false;
    bool mShouldCentreVertically = false;
    QWidget* mFlexibleWidgetOrNull = nullptr;
};
} // namespace ludus::editor
