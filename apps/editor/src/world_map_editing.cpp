// World workspace side of the World Map (WB01): the map shares the workspace's selection, history and 3D viewport.
// Map moves commit through the same placement edit as the 3D gizmo, named areas are a validated World member, and
// Walk Here starts the existing Explore as Player at a temporary position without moving a spawn.
// See docs/architecture/world-building.md#map-and-landforms.

#include "internal/builtin_world.h"
#include "internal/editor_icons.h"
#include "internal/editor_identity.h"
#include "internal/flow_layout.h"
#include "internal/level_workspace.h"
#include "internal/play_spawn_footing.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_map.h"
#include "internal/world_map_view.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/math/geometry.hpp>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/camera.hpp>
#include <ludus/physics/collision/status.h>

#include <QInputDialog>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QSplitter>
#include <QToolButton>
#include <QTreeWidget>

namespace ludus::editor
{
using namespace foundation;

namespace
{
const QString MAP_SESSION = QStringLiteral("map");
/// Splitter share of a newly shown map, relative to the viewport beside it.
constexpr int32 MAP_SPLIT_SHARE = 1;
/// Height framed above and below a plan extent when the presented scene has no bounds, in metres.
constexpr float32 PLAN_FRAME_HALF_HEIGHT_METRES = 1;

[[nodiscard]] QString FormatPlanPoint(QPointF positionPlan)
{
    return QStringLiteral("X %1, Z %2")
        .arg(FormatWorldMapLength(positionPlan.x()), FormatWorldMapLength(positionPlan.y()));
}
} // namespace

WorldMapPanel& WorldWorkspace::GetMapPanel() noexcept
{
    return *mMapPanelOrNull;
}

bool WorldWorkspace::IsMapVisible() const noexcept
{
    return mMapPanelOrNull != nullptr && mMapPanelOrNull->isHidden() == false;
}

void WorldWorkspace::initializeWorldMap(QSplitter& inoutSplitter, FlowLayout& inoutHeader)
{
    mMapPanelOrNull = new WorldMapPanel(&inoutSplitter);
    // Appended, so the saved sizes of the hierarchy, viewports and inspector keep their positions in older sessions.
    inoutSplitter.addWidget(mMapPanelOrNull);
    inoutSplitter.setStretchFactor(inoutSplitter.indexOf(mMapPanelOrNull), MAP_SPLIT_SHARE);
    mMapPanelOrNull->hide();
    mMapToggleOrNull = new QToolButton(this);
    mMapToggleOrNull->setObjectName(QStringLiteral("worldMapToggle"));
    mMapToggleOrNull->setText(QStringLiteral("Map"));
    mMapToggleOrNull->setAccessibleName(QStringLiteral("World Map"));
    mMapToggleOrNull->setIcon(GetEditorIcon(EditorIcon::Minimap));
    mMapToggleOrNull->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    mMapToggleOrNull->setCheckable(true);
    mMapToggleOrNull->setToolTip(QStringLiteral("Show a scaled plan of this World beside the 3D view. The map and the "
                                                "3D view share selection, areas and Undo; each keeps its own view."));
    inoutHeader.InsertWidget(inoutHeader.IndexOfWidget(&Render_->GetViewportMenuButton()) + 1, mMapToggleOrNull);
    connect(mMapToggleOrNull, &QToolButton::toggled, this, [this](bool isChecked) { SetMapVisible(isChecked); });
    WorldMapView& view = mMapPanelOrNull->GetView();
    connect(&view, &WorldMapView::EntitySelectionRequested, this, [this](const QString& key) {
        if (Pending_ == true || SceneBusy() == true)
        {
            reportMapAction(QStringLiteral("Apply or reset the edits in Properties, then select on the map again."),
                            true);
            return;
        }
        mSelectedMapArea.clear();
        if (SelectEntity(key) == false)
        {
            reportMapAction(QStringLiteral("That object is no longer in the World. The map has been refreshed."), true);
            updateWorldMap();
        }
    });
    connect(&view, &WorldMapView::AreaSelectionRequested, this, [this](const QString& id) {
        static_cast<void>(SelectMapArea(id));
    });
    connect(&view, &WorldMapView::SelectionClearRequested, this, [this]() {
        if (Pending_ == true || SceneBusy() == true)
        {
            return;
        }
        mSelectedMapArea.clear();
        mEntities->clearSelection();
        Selected_.clear();
        mSelectedEntities.clear();
        Render();
        Changed();
    });
    connect(&view, &WorldMapView::MoveRequested, this, [this](const QString& key, QPointF deltaPlan) {
        static_cast<void>(MoveEntityOnMap(key, deltaPlan));
    });
    connect(&view, &WorldMapView::AreaOutlined, this, [this](const QRectF& boundsPlan) {
        QString id;
        static_cast<void>(AddMapArea(boundsPlan, id));
    });
    connect(&view, &WorldMapView::AreaRenameRequested, this, [this](const QString& id) {
        QString current;
        for (const WorldMapArea& area : mMapPanelOrNull->GetView().GetAreas())
        {
            current = area.Id == id ? area.Name : current;
        }
        bool isAccepted = false;
        const QString name = QInputDialog::getText(this,
                                                   QStringLiteral("Rename area"),
                                                   QStringLiteral("Area name"),
                                                   QLineEdit::Normal,
                                                   current,
                                                   &isAccepted);
        if (isAccepted == true)
        {
            static_cast<void>(RenameMapArea(id, name));
        }
    });
    connect(&view, &WorldMapView::AreaDeleteRequested, this, [this](const QString& id) {
        static_cast<void>(DeleteMapArea(id));
    });
    connect(&view, &WorldMapView::WalkRequested, this, [this](QPointF positionPlan) {
        static_cast<void>(WalkFromMap(positionPlan));
    });
    connect(&view, &WorldMapView::ShowIn3DRequested, this, &WorldWorkspace::ShowPlanIn3D);
    connect(&view, &WorldMapView::LayersChanged, this, &WorldWorkspace::updateWorldMap);
    // A newly published viewport scene changes footprints and parented placements without a World edit.
    for (RenderPreview* preview : {&Render_->Preview(), &Scene_->GetRenderPreview()})
    {
        connect(preview, &RenderPreview::Changed, this, [this, preview]() {
            if (IsMapVisible() == true && preview == &GetRenderPreview() &&
                (static_cast<const void*>(preview->Scene().Objects.constData()) != mMapSceneStorageOrNull ||
                 preview->Scene().Objects.size() != mMapSceneObjectCount))
            {
                updateWorldMap();
            }
        });
    }
}

QJsonObject WorldWorkspace::getMapSession() const
{
    if (mMapPanelOrNull == nullptr)
    {
        return {};
    }
    const WorldMapView& view = mMapPanelOrNull->GetView();
    const WorldMapView::ViewState state = view.GetViewState();
    QJsonArray hidden;
    for (usize index = 0; index < WORLD_MAP_LAYER_COUNT; ++index)
    {
        if (view.GetLayers()[index] == false)
        {
            hidden.append(GetWorldMapLayerKey(static_cast<WorldMapLayer>(index)));
        }
    }
    return {{QStringLiteral("visible"), IsMapVisible()},
            {QStringLiteral("center"), QJsonArray{state.CenterPlan.x(), state.CenterPlan.y()}},
            {QStringLiteral("metresPerPixel"), state.MetresPerPixel},
            {QStringLiteral("hiddenLayers"), hidden},
            {QStringLiteral("area"), mSelectedMapArea}};
}

void WorldWorkspace::restoreMapSession(const QJsonObject& state)
{
    if (mMapPanelOrNull == nullptr || state.isEmpty() == true)
    {
        return;
    }
    WorldMapView& view = mMapPanelOrNull->GetView();
    const QJsonArray hidden = state.value(QStringLiteral("hiddenLayers")).toArray();
    for (usize index = 0; index < WORLD_MAP_LAYER_COUNT; ++index)
    {
        const WorldMapLayer layer = static_cast<WorldMapLayer>(index);
        view.SetLayerVisible(layer, hidden.contains(GetWorldMapLayerKey(layer)) == false);
    }
    const QString area = state.value(QStringLiteral("area")).toString();
    if (area.isEmpty() == false)
    {
        static_cast<void>(SelectMapArea(area));
    }
    SetMapVisible(state.value(QStringLiteral("visible")).toBool());
    // After the first show, whose Frame All would otherwise replace the saved extent.
    const QJsonArray center = state.value(QStringLiteral("center")).toArray();
    const float64 metresPerPixel = state.value(QStringLiteral("metresPerPixel")).toDouble();
    if (center.size() == 2 && math::IsFinite(center[0].toDouble()) == true &&
        math::IsFinite(center[1].toDouble()) == true && math::IsFinite(metresPerPixel) == true && metresPerPixel > 0)
    {
        view.SetViewState(
        {
            .CenterPlan = QPointF(center[0].toDouble(), center[1].toDouble()),
            .MetresPerPixel = metresPerPixel,
        });
    }
}

void WorldWorkspace::SetMapVisible(bool isVisible)
{
    if (mMapPanelOrNull == nullptr || IsMapVisible() == isVisible)
    {
        return;
    }
    const bool isFirstShow = mMapPanelOrNull->property("hasBeenShown").toBool() == false;
    mMapPanelOrNull->setVisible(isVisible);
    if (mMapToggleOrNull->isChecked() != isVisible)
    {
        const QSignalBlocker blocker(mMapToggleOrNull);
        mMapToggleOrNull->setChecked(isVisible);
    }
    if (isVisible == true)
    {
        // Share the viewport's width with the map the first time it appears in a splitter that gave it none.
        QList<int> sizes = Split_->sizes();
        const int32 mapIndex = static_cast<int32>(Split_->indexOf(mMapPanelOrNull));
        QWidget* viewport = Viewport_->isHidden() == false ? Viewport_ : BoundViewport_;
        const int32 viewportIndex = static_cast<int32>(Split_->indexOf(viewport));
        if (mapIndex >= 0 && viewportIndex >= 0 && sizes.value(mapIndex) <= 0)
        {
            const int32 share = sizes.value(viewportIndex) / 2;
            sizes[viewportIndex] -= share;
            sizes[mapIndex] = share;
            Split_->setSizes(sizes);
        }
        updateWorldMap();
        if (isFirstShow == true)
        {
            mMapPanelOrNull->setProperty("hasBeenShown", true);
            mMapPanelOrNull->GetView().FrameAll();
        }
    }
}

bool WorldWorkspace::canEditFromMap(QString& outError) const
{
    if (Document_.Loaded() == false)
    {
        outError = QStringLiteral("Open a World to edit it on the map.");
        return false;
    }
    if (Pending_ == true)
    {
        outError = QStringLiteral("Apply or reset the edits in Properties, then try again on the map.");
        return false;
    }
    if (SceneBusy() == true)
    {
        outError = QStringLiteral("The World is still preparing. Try again on the map when it finishes.");
        return false;
    }
    return true;
}

void WorldWorkspace::reportMapAction(const QString& message, bool isFailure)
{
    if (mMapPanelOrNull != nullptr)
    {
        mMapPanelOrNull->ShowStatus(message, isFailure);
    }
    if (isFailure == true)
    {
        Q_EMIT StatusMessage(message, true);
    }
    else
    {
        Changed(message);
    }
}

void WorldWorkspace::updateWorldMap()
{
    if (mMapPanelOrNull == nullptr)
    {
        return;
    }
    WorldMapView& view = mMapPanelOrNull->GetView();
    QList<WorldMapArea> areas;
    QString error;
    if (ReadWorldMapAreas(Document_.Draft().value(WORLD_MAP_AREAS), areas, error) == false)
    {
        areas.clear();
    }
    bool hasSelectedArea = false;
    QList<QRectF> outlines;
    for (const WorldMapArea& area : areas)
    {
        hasSelectedArea = hasSelectedArea == true || area.Id == mSelectedMapArea;
        outlines.append(area.BoundsPlan);
    }
    if (hasSelectedArea == false)
    {
        mSelectedMapArea.clear();
    }
    // The Areas layer is shared: hiding it on the map also hides the outlines in the 3D viewports.
    if (view.GetLayers()[static_cast<usize>(WorldMapLayer::Areas)] == false)
    {
        outlines.clear();
    }
    Render_->GetViewport().GetObjectInteraction().SetMapAreaOutlines(outlines);
    Scene_->GetViewport().GetObjectInteraction().SetMapAreaOutlines(outlines);
    if (IsMapVisible() == false)
    {
        return;
    }
    const RenderScene& scene = GetRenderPreview().Scene();
    const void* storage = scene.Objects.constData();
    if (storage != mMapSceneStorageOrNull || scene.Objects.size() != mMapSceneObjectCount)
    {
        mMapSceneFootprints = CollectWorldMapSceneFootprints(scene);
        mMapSceneStorageOrNull = storage;
        mMapSceneObjectCount = scene.Objects.size();
    }
    QString reason;
    const bool canEdit = canEditFromMap(reason);
    view.SetContent(CollectWorldMapFeatures(Document_, scene.TransformBinding, &scene, mMapSceneFootprints),
                    areas,
                    CollectWorldMapGroundSources(Document_),
                    Document_.GetHistory().Revision(),
                    DocumentGeneration_,
                    canEdit);
    view.SetSelection(mSelectedEntities.size() == 1 ? Selected_ : QString(), mSelectedMapArea);
}

bool WorldWorkspace::SelectMapArea(const QString& id)
{
    QList<WorldMapArea> areas;
    QString error;
    if (ReadWorldMapAreas(Document_.Draft().value(WORLD_MAP_AREAS), areas, error) == false)
    {
        return false;
    }
    for (const WorldMapArea& area : areas)
    {
        if (area.Id == id)
        {
            mSelectedMapArea = id;
            updateWorldMap();
            reportMapAction(QStringLiteral("%1 selected: %2 × %3. Right-click it to rename, delete or show it in 3D.")
                                .arg(area.Name,
                                     FormatWorldMapLength(area.BoundsPlan.width()),
                                     FormatWorldMapLength(area.BoundsPlan.height())),
                            false);
            return true;
        }
    }
    return false;
}

bool WorldWorkspace::MoveEntityOnMap(const QString& key, QPointF deltaPlan)
{
    QString error;
    if (canEditFromMap(error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    if (key != Selected_ || mSelectedEntities.size() != 1 || Document_.Entity(key).isEmpty() == true)
    {
        reportMapAction(QStringLiteral("Select only the object you want to move, then drag it on the map."), true);
        return false;
    }
    if (math::IsFinite(deltaPlan.x()) == false || math::IsFinite(deltaPlan.y()) == false)
    {
        reportMapAction(QStringLiteral("Drag the object to a point on the map."), true);
        return false;
    }
    const bool hasImportedScene = Document_.Draft().contains(QStringLiteral("scene"));
    PreviewViewport& viewport = hasImportedScene == true ? Scene_->GetViewport() : Render_->GetViewport();
    // The canonical placement the 3D gizmo also edits, read from the World for the current selection.
    const QJsonObject base = viewport.GetObjectInteraction().GetBasePlacement();
    const QString name = Document_.Entity(key).value(QStringLiteral("name")).toString();
    const QJsonArray position = base.value(QStringLiteral("position")).toArray();
    if (base.isEmpty() == true && Document_.ScenePlacement(Document_.Entity(key)).isEmpty() == true &&
        GetRenderPreview().Scene().TransformBinding.isEmpty() == true)
    {
        // The Transform binding arrives with the viewport's first extraction of this World.
        reportMapAction(QStringLiteral("The World viewport is still preparing %1. Drag it again when the viewport "
                                       "shows the World.")
                            .arg(name),
                        true);
        return false;
    }
    if (base.isEmpty() == true || position.size() != ViewportObjectInteraction::AXIS_COUNT)
    {
        reportMapAction(QStringLiteral("%1 has no Transform the map can move. Move it in the 3D viewport or in "
                                       "Properties.")
                            .arg(name),
                        true);
        return false;
    }
    if (base.value(QStringLiteral("parent")).toString().isEmpty() == false)
    {
        reportMapAction(QStringLiteral("%1 is placed in its parent's frame. Move it with the 3D viewport's Move tool, "
                                       "which applies the parent's rotation.")
                            .arg(name),
                        true);
        return false;
    }
    QJsonArray moved = position;
    moved[0] = position[0].toDouble() + deltaPlan.x();
    moved[2] = position[2].toDouble() + deltaPlan.y();
    QJsonObject placement = base;
    placement.insert(QStringLiteral("position"), moved);
    const uint64 revision = Document_.GetHistory().Revision();
    mPlacementEditNameOrNull = "Move Entity on Map";
    commitViewportPlacement(key, placement);
    mPlacementEditNameOrNull = nullptr;
    if (Document_.GetHistory().Revision() == revision)
    {
        reportMapAction(Status_->text().isEmpty() == false ? Status_->text()
                                                           : QStringLiteral("The move was not applied."),
                        true);
        return false;
    }
    reportMapAction(QStringLiteral("Moved %1 to %2 on the map. Undo restores it from either view.")
                        .arg(name, FormatPlanPoint(QPointF(moved[0].toDouble(), moved[2].toDouble()))),
                    false);
    return true;
}

bool WorldWorkspace::commitMapAreas(const QList<WorldMapArea>& areas, const char* commandName, const QString& message)
{
    QString error;
    if (Document_.SetMapAreas(WriteWorldMapAreas(areas), error, commandName) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    Render();
    Snapshot();
    reportMapAction(message, false);
    return true;
}

bool WorldWorkspace::AddMapArea(const QRectF& boundsPlan, QString& outId)
{
    QString error;
    if (canEditFromMap(error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    if (Document_.HasBuiltInSchema() == false)
    {
        reportMapAction(QStringLiteral("Named areas need a default World. This World uses its project's schema; "
                                       "outline the area in a World created from New World."),
                        true);
        return false;
    }
    QList<WorldMapArea> areas;
    if (ReadWorldMapAreas(Document_.Draft().value(WORLD_MAP_AREAS), areas, error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    if (areas.size() >= MAX_WORLD_MAP_AREAS)
    {
        reportMapAction(QStringLiteral("This World already has %1 areas, the most it saves. Delete an area you no "
                                       "longer need, then outline the new one.")
                            .arg(MAX_WORLD_MAP_AREAS),
                        true);
        return false;
    }
    WorldMapArea area;
    if (TryGenerateUuidText(mEntropy, area.Id) == false)
    {
        reportMapAction(DescribeEntropyUnavailable(), true);
        return false;
    }
    area.Name = MakeWorldMapAreaName(areas);
    area.BoundsPlan = boundsPlan.normalized();
    areas.append(area);
    const QString message = QStringLiteral("%1 outlined: %2 × %3. Undo removes it.")
                                .arg(area.Name,
                                     FormatWorldMapLength(area.BoundsPlan.width()),
                                     FormatWorldMapLength(area.BoundsPlan.height()));
    mSelectedMapArea = area.Id;
    if (commitMapAreas(areas, "Add Map Area", message) == false)
    {
        mSelectedMapArea.clear();
        return false;
    }
    outId = area.Id;
    return true;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): the area's ID, then its new display name.
bool WorldWorkspace::RenameMapArea(const QString& id, const QString& name)
{
    QString error;
    QList<WorldMapArea> areas;
    if (canEditFromMap(error) == false ||
        ReadWorldMapAreas(Document_.Draft().value(WORLD_MAP_AREAS), areas, error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    const QString trimmed = name.trimmed();
    for (WorldMapArea& area : areas)
    {
        if (area.Id != id)
        {
            continue;
        }
        if (trimmed.isEmpty() == true || trimmed.toUtf8().size() > MAX_WORLD_MAP_AREA_NAME_BYTES)
        {
            reportMapAction(QStringLiteral("Name the area with 1 to %1 bytes; %2 keeps its name.")
                                .arg(MAX_WORLD_MAP_AREA_NAME_BYTES)
                                .arg(area.Name),
                            true);
            return false;
        }
        const QString previous = area.Name;
        area.Name = trimmed;
        mSelectedMapArea = id;
        return commitMapAreas(areas, "Rename Map Area", QStringLiteral("%1 renamed %2.").arg(previous, trimmed));
    }
    reportMapAction(QStringLiteral("That area is no longer in the World."), true);
    return false;
}

bool WorldWorkspace::DeleteMapArea(const QString& id)
{
    QString error;
    QList<WorldMapArea> areas;
    if (canEditFromMap(error) == false ||
        ReadWorldMapAreas(Document_.Draft().value(WORLD_MAP_AREAS), areas, error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    for (qsizetype index = 0; index < areas.size(); ++index)
    {
        if (areas[index].Id != id)
        {
            continue;
        }
        const QString name = areas[index].Name;
        areas.removeAt(index);
        if (mSelectedMapArea == id)
        {
            mSelectedMapArea.clear();
        }
        return commitMapAreas(areas, "Delete Map Area", QStringLiteral("%1 deleted. Undo restores it.").arg(name));
    }
    reportMapAction(QStringLiteral("That area is no longer in the World."), true);
    return false;
}

void WorldWorkspace::ShowPlanIn3D(const QRectF& boundsPlan)
{
    const QRectF bounds = boundsPlan.normalized();
    RenderPreview& preview = GetRenderPreview();
    math::Aabb3 sceneWorld;
    const bool hasScene = preview.Scene().TryGetBounds({}, sceneWorld) == true;
    const math::Aabb3 boundsWorld
    {
        .Min = {static_cast<float32>(bounds.left()),
                hasScene == true ? sceneWorld.Min.Y : -PLAN_FRAME_HALF_HEIGHT_METRES,
                static_cast<float32>(bounds.top())},
        .Max = {static_cast<float32>(bounds.right()),
                hasScene == true ? sceneWorld.Max.Y : PLAN_FRAME_HALF_HEIGHT_METRES,
                static_cast<float32>(bounds.bottom())},
    };
    if (preview.FrameBounds(boundsWorld) == false)
    {
        reportMapAction(QStringLiteral("The 3D viewport could not frame that extent. Choose a smaller area or Frame "
                                       "All in the 3D viewport."),
                        true);
        return;
    }
    reportMapAction(QStringLiteral("The 3D view shows %1 × %2 around %3. The map keeps its view.")
                        .arg(FormatWorldMapLength(bounds.width()),
                             FormatWorldMapLength(bounds.height()),
                             FormatPlanPoint(bounds.center())),
                    false);
}

bool WorldWorkspace::WalkFromMap(QPointF positionPlan)
{
    if (isTerrainAuthoringOpen() == true)
    {
        reportMapAction(QStringLiteral("Apply or cancel the Terrain draft before walking from the map."), true);
        return false;
    }
    QString player = HasWorldFirstPersonPlayer(Document_, Selected_) == true ? Selected_ : QString();
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QString key = Document_.GetEntityKey(value.toObject());
        if (player.isEmpty() == true && HasWorldFirstPersonPlayer(Document_, key) == true)
        {
            player = key;
        }
    }
    if (player.isEmpty() == true)
    {
        reportMapAction(QStringLiteral("Walking needs a First Person Player for its speed. Add one with Add World "
                                       "Preset → First Person Player, then choose Walk Here again."),
                        true);
        return false;
    }
    gameplay::camera::CameraSample spawn;
    float32 speed = 0;
    QString error;
    if (ReadWorldFirstPersonPlayer(Document_, player, spawn, speed, error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    if (PreviewViewport::CanPresent() == false)
    {
        reportMapAction(QStringLiteral("Enable the rendered World viewport to walk from the map."), true);
        return false;
    }
    const RenderPreview& preview = GetRenderPreview();
    if (preview.Running() == false)
    {
        reportMapAction(QStringLiteral("Resume the World viewport, then choose Walk Here again."), true);
        return false;
    }
    if (preview.Scene().StaticColliderEntityIds != GetWorldStaticColliderEntityIds(Document_))
    {
        reportMapAction(QStringLiteral("The World viewport has not published the Static Collider changes. Let it "
                                       "finish, then choose Walk Here again."),
                        true);
        return false;
    }
    const SpawnFooting start = FindWalkStart(preview.Scene(), positionPlan.x(), positionPlan.y());
    const QString point = FormatPlanPoint(positionPlan);
    switch (start.Problem)
    {
        case SpawnFootingProblem::None:
            break;
        case SpawnFootingProblem::NoColliders:
            reportMapAction(QStringLiteral("Nothing in this World has Static Collider. Select the ground, add Static "
                                           "Collider in Properties, then choose Walk Here again."),
                            true);
            return false;
        case SpawnFootingProblem::CollisionUnavailable:
            reportMapAction(
                QStringLiteral("The player cannot stand at %1: the collision surfaces cannot be prepared "
                               "there. Walk within %2 of the World origin, or choose Explore as Player "
                               "on the player for the full reason.")
                    .arg(point, FormatWorldMapLength(static_cast<float64>(physics::collision::MAX_COORDINATE_METERS))),
                true);
            return false;
        case SpawnFootingProblem::NoFloor:
            reportMapAction(QStringLiteral("Nothing walkable lies below %1. Choose a point over terrain or a surface "
                                           "with Static Collider.")
                                .arg(point),
                            true);
            return false;
        case SpawnFootingProblem::Obstructed:
            reportMapAction(
                QStringLiteral("No clear standing place lies near %1. Choose a more open point.").arg(point),
                true);
            return false;
    }
    gameplay::camera::CameraSample walk = spawn;
    walk.Pose.Position = start.ClearEyeWorld;
    PreviewViewport& viewport =
        Document_.Draft().contains(QStringLiteral("scene")) == true ? Scene_->GetViewport() : Render_->GetViewport();
    if (viewport.BeginFirstPerson(walk, speed, error) == false)
    {
        reportMapAction(error, true);
        return false;
    }
    viewport.setFocus(Qt::OtherFocusReason);
    reportMapAction(QStringLiteral("Walking from %1 with %2; its spawn has not moved. Hold right mouse to look, WASD "
                                   "to walk. Escape returns to the 3D view; the map keeps its view.")
                        .arg(point, Document_.Entity(player).value(QStringLiteral("name")).toString()),
                    false);
    return true;
}
} // namespace ludus::editor
