#pragma once

#include "internal/sequence_time_text.h"

#include <ludus/content/sequence_content/sequence_edit.h>
#include <ludus/foundation/base/types.h>

#include <QHash>
#include <QList>
#include <QRect>
#include <QSet>
#include <QString>
#include <QWidget>

class QAction;
class QTreeWidget;
class QTreeWidgetItem;

namespace ludus::editor
{
enum class SequenceItemKind : foundation::uint8
{
    None,
    Binding,
    Track,
    Key,
    CameraCut,
};

/// Durable identity of one timeline row. Row order, zoom and collapse never change it.
struct SequenceItem final
{
    SequenceItemKind Kind = SequenceItemKind::None;
    /// Binding ID for Binding, track ID for Track and Key, zero for CameraCut.
    foundation::uint64 Id = 0;
    /// Authored time of a Key or CameraCut.
    foundation::uint64 Tick = 0;

    [[nodiscard]] friend bool operator==(const SequenceItem&, const SequenceItem&) = default;
};

/// The rows of a sequence as text beside the same rows on a time ruler.
///
/// The outline names every binding, channel and key with its time and value, so all of it can be read and
/// reached from the keyboard. The canvas draws the same rows and lets keys be dragged. The view changes nothing
/// itself: it reports requests, and the owner applies them through the shared editing commands.
class SequenceTimelineView final : public QWidget
{
    Q_OBJECT
public:
    explicit SequenceTimelineView(QWidget* parentOrNull);

    /// Show a document. Selection and collapsed rows are kept by identity.
    /// @param document Copied into rows; not retained.
    /// @param bindingNames Qualified name by binding ID.
    /// @param missingBindings Bindings whose target the World does not have.
    void SetDocument(const content::sequence_content::SequenceDocument& document,
                     const QHash<foundation::uint64, QString>& bindingNames,
                     const QSet<foundation::uint64>& missingBindings);
    void Clear();
    void SetUnit(const SequenceTimeUnit& unit);
    /// Mark the requested time, and the time the visible image was drawn from when it is known.
    void SetPlayhead(foundation::uint64 requestedTick, foundation::uint64 presentedTick, bool hasPresented);
    void SetSelection(const SequenceItem& item);
    [[nodiscard]] const SequenceItem& GetSelection() const noexcept;
    /// Actions whose shortcuts work while the outline or canvas has focus. They stay owned by the caller, and
    /// their shortcuts never compete with the World's own.
    void SetKeyboardActions(const QList<QAction*>& actions);

    void ZoomBy(foundation::float64 factor);
    void ZoomToRange();
    /// Centre of a key's diamond in canvas coordinates, for a track or collapsed binding row that is visible.
    /// @return False when the row is scrolled away or the time is outside the visible range.
    [[nodiscard]] bool
    TryGetKeyPosition(foundation::uint64 trackId, foundation::uint64 tick, QPoint& outPosition) const;
    [[nodiscard]] bool IsDraggingKey() const noexcept;
    /// Drop a key drag without a change. Returns whether one was active.
    bool CancelDrag();

Q_SIGNALS:
    void SelectionChanged();
    void SeekRequested(foundation::uint64 tick);
    void TrackEnabledRequested(foundation::uint64 trackId, bool isEnabled);
    /// A key or camera cut was dropped on another time.
    void MoveRequested(const ludus::editor::SequenceItem& item, foundation::uint64 destinationTick);
    /// The row was activated with Enter or a double click.
    void EditRequested();
    void ContextMenuRequested(const QPoint& positionGlobal);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    class Canvas;
    struct Mark final
    {
        SequenceItem Item;
        QTreeWidgetItem* Row;
        bool IsStep = false;
    };
    struct Drag final
    {
        SequenceItem Item;
        QPoint PressPosition;
        foundation::uint64 Tick = 0;
        bool IsActive = false;
        bool HasMoved = false;
    };

    [[nodiscard]] QTreeWidgetItem* findRow(const SequenceItem& item) const;
    [[nodiscard]] QTreeWidgetItem* getShownRow(QTreeWidgetItem* rowOrNull) const;
    [[nodiscard]] int getRowCentre(QTreeWidgetItem* row) const;
    [[nodiscard]] foundation::float64 getPosition(foundation::float64 tick) const;
    [[nodiscard]] foundation::uint64 getTick(foundation::float64 position) const;
    [[nodiscard]] const Mark* findMark(QPoint position) const;
    void refreshTexts();
    void selectRow(QTreeWidgetItem* rowOrNull);
    void paintCanvas(QPainter& inoutPainter);
    void paintRuler(QPainter& inoutPainter);
    void pressCanvas(const QMouseEvent& event);
    void moveCanvas(const QMouseEvent& event);
    void releaseCanvas();
    void zoomCanvas(foundation::float64 factor, foundation::float64 position);
    void panCanvas(foundation::float64 pixels);

    QTreeWidget* mOutline;
    Canvas* mCanvas;
    QList<QAction*> mActions;
    QList<Mark> mMarks;
    SequenceItem mSelection;
    SequenceTimeUnit mUnit;
    Drag mDrag;
    foundation::uint32 mTicksPerSecond = 1;
    foundation::uint64 mStartTick = 0;
    foundation::uint64 mEndTick = 1;
    foundation::uint64 mRequestedTick = 0;
    foundation::uint64 mPresentedTick = 0;
    bool mHasPresented = false;
    bool mHasDocument = false;
    bool mIsRefreshing = false;
    /// Visible time range in ticks.
    foundation::float64 mViewStart = 0;
    foundation::float64 mViewEnd = 1;
};
} // namespace ludus::editor
