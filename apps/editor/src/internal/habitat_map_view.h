#pragma once

// Map of Tools > Wildlife Habitat: scores and reachability of one species with its sites, corridors and constraints.
// Drawing on it requests a recipe edit; the dialog owns the recipe.

#include "internal/habitat_planning.h"

#include <ludus/foundation/base/types.h>

#include <QImage>
#include <QPointF>
#include <QRectF>
#include <QWidget>

namespace ludus::editor
{
/// What a press on the map does.
enum class HabitatMapTool : foundation::uint8
{
    Inspect, ///< Explain the node under the pointer.
    Barrier, ///< Draw a straight barrier from press to release.
    NoSpawn, ///< Draw a no-spawn rectangle from press to release.
};

/// Draws one plan with north (-Z) up. Arrow keys move the cursor by one node. Enter inspects, or sets the start and
/// then the end of a shape; Escape abandons the shape.
class HabitatMapView final : public QWidget
{
    Q_OBJECT

public:
    explicit HabitatMapView(QWidget* parentOrNull = nullptr);

    /// Show one species of a result, which must outlive the view or be replaced here first; null clears the map.
    void SetResult(const HabitatPlanningResult* resultOrNull, foundation::usize species);
    /// Emphasize a site and a corridor; HABITAT_NO_INDEX for none.
    void SetSelection(foundation::usize site, foundation::usize corridor);
    /// Choose what a press does; abandons a shape in progress.
    void SetTool(HabitatMapTool tool);
    /// World position of a widget position.
    [[nodiscard]] content::procedural::HabitatPoint GetWorldPosition(const QPointF& position) const;
    /// Widget position of a World position.
    [[nodiscard]] QPointF GetWidgetPosition(const content::procedural::HabitatPoint& positionMetres) const;

    [[nodiscard]] QSize sizeHint() const override;

Q_SIGNALS:
    /// Explain a position.
    void Inspected(const ludus::content::procedural::HabitatPoint& positionMetres);
    /// Add a barrier between two positions.
    void BarrierDrawn(const ludus::content::procedural::HabitatPoint& start,
                      const ludus::content::procedural::HabitatPoint& end);
    /// Add a no-spawn region between two opposite corners.
    void NoSpawnDrawn(const ludus::content::procedural::HabitatPoint& start,
                      const ludus::content::procedural::HabitatPoint& end);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    [[nodiscard]] QRectF getMapRectangle() const;
    [[nodiscard]] QPointF clampToMap(const QPointF& position) const;
    void finishShape();
    void rebuildImage();
    /// Hatch the ground that reaches no refuge, within the widget rectangle that the lattice covers.
    void drawDisconnected(QPainter& inoutPainter, const QRectF& ground) const;
    void drawConstraints(QPainter& inoutPainter) const;
    void drawRoute(QPainter& inoutPainter, const content::procedural::HabitatRoute& route) const;
    void drawPlan(QPainter& inoutPainter) const;

    const HabitatPlanningResult* mResultOrNull = nullptr;
    foundation::usize mSpecies = 0;
    foundation::usize mSite = content::procedural::HABITAT_NO_INDEX;
    foundation::usize mCorridor = content::procedural::HABITAT_NO_INDEX;
    HabitatMapTool mTool = HabitatMapTool::Inspect;
    QImage mImage;
    QImage mDisconnectedMask; ///< Opaque at each disconnected node; null when the species has none.
    content::procedural::HabitatPoint mCursor{};
    content::procedural::HabitatPoint mStart{};
    bool mIsDrawing = false;
};
} // namespace ludus::editor
