#pragma once

// World Map widget (WB01): a pannable, zoomable plan of the open World with a metric scale, north arrow, legend,
// layer visibility, overlap picking, map-side moves and area outlines. The workspace owns the document, selection
// and history; this widget only draws what it is given and requests edits through signals.
// See docs/development/editor-workspace.md#plan-a-world-on-the-map.

#include "internal/world_map.h"

#include <ludus/foundation/base/compiler.h>
#include <ludus/foundation/base/types.h>

#include <QFutureWatcher>
#include <QImage>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSharedPointer>
#include <QString>
#include <QWidget>

class QLabel;
class QMenu;
class QTimer;
class QToolButton;

namespace ludus::editor
{
/// The plan canvas. Map coordinates follow internal/world_map.h: x is World X (east) and y is World Z, so north
/// (-Z) is up. GUI thread only; the ground summary is computed on a worker and published only while current.
class WorldMapView final : public QWidget
{
    Q_OBJECT
public:
    /// Closest and farthest zoom, in metres per pixel.
    static constexpr foundation::float64 MINIMUM_METRES_PER_PIXEL = 0.01;
    static constexpr foundation::float64 MAXIMUM_METRES_PER_PIXEL = 1000;
    /// Distance in pixels within which a click picks a point feature.
    static constexpr foundation::float64 PICK_RADIUS_PIXELS = 8;
    /// Pointer travel in pixels that turns a press into a drag.
    static constexpr foundation::float64 DRAG_THRESHOLD_PIXELS = 4;
    /// Delay between the last view or content change and the next ground summary request, in milliseconds.
    static constexpr foundation::int32 SUMMARY_DELAY_MILLISECONDS = 120;

    /// What a left drag does.
    enum class Tool : foundation::uint8
    {
        /// Click selects; dragging the selected entity moves it; dragging elsewhere pans.
        Select,
        /// Dragging outlines a new named area.
        OutlineArea,
    };
    /// The map's own camera: what it shows, independent of the 3D viewport's.
    struct ViewState final
    {
        QPointF CenterPlan;
        foundation::float64 MetresPerPixel = 1;
        [[nodiscard]] bool operator==(const ViewState&) const = default;
    };

    explicit WorldMapView(QWidget* parentOrNull = nullptr);
    ~WorldMapView() override;

    /// @brief Replace what the map draws and the World revision it describes.
    ///
    /// A new revision or new sources request a new ground summary; the previous summary stays drawn, marked stale,
    /// until the new one is ready. A gesture in progress is cancelled when its entity or area disappears.
    /// @param canEdit Whether map moves and area outlines may request edits now.
    void SetContent(const QList<WorldMapFeature>& features,
                    const QList<WorldMapArea>& areas,
                    const QList<WorldMapGroundSource>& groundSources,
                    foundation::uint64 revision,
                    foundation::uint64 documentGeneration,
                    bool canEdit);
    /// Highlight the shared selection: an entity key, an area ID, or neither.
    void SetSelection(const QString& entityKey, const QString& areaId);
    [[nodiscard]] LUDUS_INLINE const QString& GetSelectedEntity() const noexcept
    {
        return mSelectedEntity;
    }
    [[nodiscard]] LUDUS_INLINE const QString& GetSelectedArea() const noexcept
    {
        return mSelectedArea;
    }
    [[nodiscard]] LUDUS_INLINE const QList<WorldMapFeature>& GetFeatures() const noexcept
    {
        return mFeatures;
    }
    [[nodiscard]] LUDUS_INLINE const QList<WorldMapArea>& GetAreas() const noexcept
    {
        return mAreas;
    }

    [[nodiscard]] LUDUS_INLINE ViewState GetViewState() const noexcept
    {
        return mView;
    }
    /// Show this extent; the zoom is clamped to its range. Emits ViewChanged when it changes.
    void SetViewState(const ViewState& state);
    /// Fit a plan rectangle with a margin; an empty one only recentres.
    void FramePlan(const QRectF& boundsPlan);
    /// Fit every feature, footprint and area; the origin when the World is empty.
    void FrameAll();
    /// Fit the selected entity or area; false when nothing selected is on the map.
    [[nodiscard]] bool FrameSelection();

    [[nodiscard]] LUDUS_INLINE const WorldMapLayerVisibility& GetLayers() const noexcept
    {
        return mLayers;
    }
    void SetLayerVisible(WorldMapLayer layer, bool isVisible);
    void SetTool(Tool tool);
    [[nodiscard]] LUDUS_INLINE Tool GetTool() const noexcept
    {
        return mTool;
    }

    /// Map and plan coordinates of the current view.
    [[nodiscard]] QPointF MapToPlan(QPointF positionPixel) const noexcept;
    [[nodiscard]] QPointF MapFromPlan(QPointF positionPlan) const noexcept;
    /// What lies under a widget position, most specific first, in the visible layers.
    [[nodiscard]] QList<WorldMapHit> PickAt(QPointF positionPixel) const;
    /// Plan extent the widget shows.
    [[nodiscard]] QRectF GetVisiblePlan() const noexcept;

    /// The last published ground summary; empty until one is ready.
    [[nodiscard]] LUDUS_INLINE const WorldMapSummary& GetSummary() const noexcept
    {
        return mSummary;
    }
    /// Whether a requested summary has not been published yet.
    [[nodiscard]] bool IsSummaryPending() const noexcept;
    /// Whether the published summary describes an older revision or document than the content.
    [[nodiscard]] bool IsSummaryStale() const noexcept;
    /// Running jobs cancelled because a newer view or revision superseded them.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetSummaryCancellationCount() const noexcept
    {
        return mSummaryCancellations;
    }
    /// Finished results dropped because a newer request was made after they started.
    [[nodiscard]] LUDUS_INLINE foundation::uint64 GetRejectedSummaryCount() const noexcept
    {
        return mRejectedSummaries;
    }
    /// Start the next ground summary now instead of after SUMMARY_DELAY_MILLISECONDS.
    void RequestSummaryNow();
    /// Cancel the running ground summary, if any; the last published one stays drawn.
    void CancelSummary();
    /// Text of the line that describes the summary, for tests and the panel's caption.
    [[nodiscard]] QString DescribeSummary() const;

Q_SIGNALS:
    /// A click or the overlap menu chose a World entity.
    void EntitySelectionRequested(const QString& key);
    /// A click or the overlap menu chose an area; an empty ID clears the area selection.
    void AreaSelectionRequested(const QString& id);
    /// A click on empty map clears the selection.
    void SelectionClearRequested();
    /// The selected entity was dragged by deltaPlan metres; the workspace validates and commits it.
    void MoveRequested(const QString& key, QPointF deltaPlan);
    /// The Outline Area tool drew boundsPlan.
    void AreaOutlined(const QRectF& boundsPlan);
    void AreaRenameRequested(const QString& id);
    void AreaDeleteRequested(const QString& id);
    /// Walk from this plan point with the World's player, as a temporary inspection.
    void WalkRequested(QPointF positionPlan);
    /// Show this plan extent in the 3D viewport.
    void ShowIn3DRequested(const QRectF& boundsPlan);
    void ViewChanged();
    void LayersChanged();
    /// The ground summary was requested, cancelled or published; DescribeSummary changed.
    void SummaryChanged();

protected:
    void paintEvent(QPaintEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    enum class Gesture : foundation::uint8
    {
        None,
        Pending,
        Pan,
        Move,
        Outline,
    };
    void scheduleSummary();
    void startSummary();
#if !defined(Q_OS_WASM)
    /// Publish a finished job's summary when it is still the latest request; otherwise count it as rejected.
    void summaryFinished(QFutureWatcher<WorldMapSummary>& inoutWatcher);
#endif
    void rebuildSummaryImage();
    void cancelGesture();
    void clickAt(QPointF positionPixel);
    void showPickMenu(const QList<WorldMapHit>& hits, QPointF positionPixel);
    void chooseHit(const WorldMapHit& hit);
    void zoomAround(QPointF positionPixel, foundation::float64 factor);
    [[nodiscard]] QRectF getAllContentPlan() const;
    [[nodiscard]] QRectF mapRectFromPlan(const QRectF& boundsPlan) const noexcept;
    void paintGround(QPainter& inoutPainter) const;
    void paintGrid(QPainter& inoutPainter) const;
    void paintAreas(QPainter& inoutPainter) const;
    void paintFeatures(QPainter& inoutPainter) const;
    void paintGesture(QPainter& inoutPainter) const;
    void paintCompass(QPainter& inoutPainter) const;
    void paintScale(QPainter& inoutPainter) const;
    void paintLegend(QPainter& inoutPainter) const;

    QList<WorldMapFeature> mFeatures;
    QList<WorldMapArea> mAreas;
    QList<WorldMapGroundSource> mGroundSources;
    foundation::uint64 mRevision = 0;
    foundation::uint64 mDocumentGeneration = 0;
    bool mCanEdit = false;
    QString mSelectedEntity;
    QString mSelectedArea;
    ViewState mView;
    WorldMapLayerVisibility mLayers;
    Tool mTool = Tool::Select;

    Gesture mGesture = Gesture::None;
    QPointF mPressPixel;
    QPointF mLastPixel;
    QString mGestureKey;
    QPointF mGestureDeltaPlan;

    WorldMapSummary mSummary;
    QImage mSummaryImage;
    QTimer* mSummaryTimer;
    QFutureWatcher<WorldMapSummary>* mSummaryWatcherOrNull = nullptr;
    QSharedPointer<QAtomicInt> mSummaryCancel;
    foundation::uint64 mSummarySequence = 0;
    foundation::uint64 mRequestedSequence = 0;
    foundation::uint64 mSummaryCancellations = 0;
    foundation::uint64 mRejectedSummaries = 0;
    QMenu* mPickMenuOrNull = nullptr;
};

/// The World Map panel: a toolbar (layers, Outline Area, Frame All, Show in 3D), the map and a status line that
/// reports what the last map action did or why it was refused, so refusals stay where the user acted.
class WorldMapPanel final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldMapPanel(QWidget* parentOrNull = nullptr);
    [[nodiscard]] LUDUS_INLINE WorldMapView& GetView() noexcept
    {
        return *mView;
    }
    /// Show a map action's outcome; a failure stays until the next message.
    void ShowStatus(const QString& message, bool isFailure);
    [[nodiscard]] QString GetStatus() const;

private:
    void updateCaption();
    WorldMapView* mView;
    QToolButton* mLayersButton;
    QToolButton* mOutlineButton;
    QLabel* mCaption;
    QLabel* mStatus;
};
} // namespace ludus::editor
