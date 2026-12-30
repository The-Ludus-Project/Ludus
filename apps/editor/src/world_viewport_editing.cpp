#include "internal/builtin_world.h"
#include "internal/inspector_fields.h"
#include "internal/level_workspace.h"
#include "internal/preview_viewport.h"
#include "internal/render_panel.h"
#include "internal/render_preview.h"
#include "internal/render_scene.h"
#include "internal/viewport_object_interaction.h"
#include "internal/world_camera.h"
#include "internal/world_camera_panel.h"
#include "internal/world_planar_screen.h"
#include "internal/world_play_behavior.h"
#include "internal/world_probe_volume.h"
#include "internal/world_renderable.h"
#include "internal/world_sequence_timeline.h"
#include "internal/world_strip_panel.h"
#include "internal/world_visibility.h"
#include "internal/world_voxel_panel.h"
#include "internal/world_workspace.h"
#include <ludus/gameplay/traversal/walking_controller.h>

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/math/scalar.hpp>
#include <ludus/gameplay/camera/camera.hpp>

#include <QAction>
#include <QDir>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMenu>
#include <QMessageBox>
#include <QPoint>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QString>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace ludus::editor
{
using namespace foundation;
namespace
{
constexpr int32 AXIS_COUNT = ViewportObjectInteraction::AXIS_COUNT;
/// Significant digits of a picked focus distance in its status message.
constexpr int32 FOCUS_STATUS_DIGITS = 4;
} // namespace
void WorldWorkspace::setSwitchLightPickOwner(const QString& entity)
{
    if (mSwitchPickOwner == entity)
    {
        return;
    }
    mSwitchPickOwner = entity;
    QHash<foundation::uint64, QString> targets;
    if (entity.isEmpty() == false)
    {
        const QJsonArray entities = Document_.Draft().value(QStringLiteral("entities")).toArray();
        for (const QJsonValue value : entities)
        {
            const QJsonObject candidate = value.toObject();
            if (CanToggleWorldLight(candidate) == true)
            {
                const QString key = Document_.GetEntityKey(candidate);
                targets.insert(ComputeEntitySourceId(key), key);
            }
        }
    }
    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->GetObjectInteraction().SetLightPickTargets(targets);
    }
}

void WorldWorkspace::bindViewportInteraction()
{
    mEntities->installEventFilter(this);
    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->ShowObjectTools();
        QShortcut* remove = new QShortcut(QKeySequence::Delete, viewport);
        remove->setContext(Qt::WidgetWithChildrenShortcut);
        connect(remove, &QShortcut::activated, mDeleteEntities, &QAction::trigger);
        QShortcut* duplicate = new QShortcut(QKeySequence(QStringLiteral("Ctrl+D")), viewport);
        duplicate->setContext(Qt::WidgetWithChildrenShortcut);
        connect(duplicate, &QShortcut::activated, mDuplicateEntities, &QAction::trigger);
        viewport->EnableWorldContextMenu();
        connect(viewport, &PreviewViewport::WorldContextMenuRequested, this, &WorldWorkspace::showEntityMenu);
        ViewportObjectInteraction& interaction = viewport->GetObjectInteraction();
        connect(&interaction,
                &ViewportObjectInteraction::StripCommitted,
                this,
                [this](const QString& id, const QJsonObject& screen) { commitStrip(id, screen, mStripSelection.Id); });
        connect(&interaction, &ViewportObjectInteraction::BoundarySelected, this, [this](const QString& key) {
            if (mStripPanelOrNull != nullptr)
            {
                mStripPanelOrNull->SelectBoundary(key);
            }
        });
        connect(&interaction,
                &ViewportObjectInteraction::PlacementGestureChanged,
                this,
                [this](const QString& id, const QJsonObject& placement) {
                    if (mSequenceTimelineOrNull != nullptr)
                    {
                        mSequenceTimelineOrNull->UpdateGesture(id, placement);
                    }
                });
        connect(&interaction,
                &ViewportObjectInteraction::SelectionRequested,
                this,
                [this, &interaction](const QString& id) {
                    if (pickSwitchLight(id) == true || Pending_ == true || SceneBusy() == true)
                    {
                        return;
                    }
                    if (id.isEmpty() == false)
                    {
                        static_cast<void>(SelectEntity(id));
                        const AnalyticSurfacePick& picked = interaction.GetAnalyticSurfacePick();
                        if (mVoxelPanelOrNull != nullptr && mVoxelPanelOrNull->IsOpen() == true &&
                            picked.Cell.IsHit == true && picked.Id == mVoxelPanelOrNull->GetSession().GetEntityKey())
                        {
                            mVoxelPanelOrNull->InspectPickedCell(
                                {picked.Cell.CellX, picked.Cell.CellY, picked.Cell.CellZ});
                        }
                    }
                    else
                    {
                        mEntities->clearSelection();
                    }
                });
        connect(&interaction, &ViewportObjectInteraction::FrameRequested, this, &WorldWorkspace::frameEntity);
        connect(&interaction, &ViewportObjectInteraction::ProbeFaceCommitted, this, &WorldWorkspace::commitProbeFace);
        connect(&interaction, &ViewportObjectInteraction::ProbeSizeCommitted, this, &WorldWorkspace::commitProbeSize);
        connect(&interaction,
                &ViewportObjectInteraction::ProbeSpacingCommitted,
                this,
                &WorldWorkspace::commitProbeSpacing);
        connect(&interaction,
                &ViewportObjectInteraction::PlacementCommitted,
                this,
                &WorldWorkspace::commitViewportPlacement);
    }
    // Only the scene viewport shows a level, so only it can store a start view.
    PreviewViewport& sceneViewport = Scene_->GetViewport();
    connect(&sceneViewport.GetStartViewSaveAction(), &QAction::triggered, this, &WorldWorkspace::saveStartView);
    connect(&sceneViewport.GetFocusPickAction(), &QAction::triggered, this, &WorldWorkspace::beginFocusPick);
    connect(&sceneViewport, &PreviewViewport::FocusPickFinished, this, &WorldWorkspace::finishFocusPick);
    connect(mCameraPanel, &WorldCameraPanel::StartViewRequested, this, &WorldWorkspace::saveStartView);
    connect(mCameraPanel, &WorldCameraPanel::FocusPickRequested, this, &WorldWorkspace::beginFocusPick);
    connect(mCameraPanel,
            &WorldCameraPanel::SettingsEdited,
            this,
            [this](const gameplay::camera::PhysicalCameraSettings& settings) {
                applyCameraSettings(settings, QStringLiteral("Camera updated. Undo is available."));
            });
    RenderPreview& scenePreview = Scene_->GetRenderPreview();
    connect(&scenePreview, &RenderPreview::DrawableSizeChanged, mCameraPanel, [this, &scenePreview]() {
        mCameraPanel->SetViewportAspect(scenePreview.GetViewportAspect());
    });
}
bool WorldWorkspace::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mEntities && event->type() == QEvent::KeyPress && mSelectedEntities.size() == 1)
    {
        PreviewViewport& viewport =
            &GetRenderPreview() == &Scene_->GetRenderPreview() ? Scene_->GetViewport() : Render_->GetViewport();
        const QKeyEvent& keyEvent = *static_cast<QKeyEvent*>(event);
        if (viewport.TrySelectObjectTool(keyEvent) == true)
        {
            event->accept();
            return true;
        }
        // F frames the selection as in the viewport. The list's type-ahead search would otherwise
        // select the next entity whose name starts with F (issue 1662).
        if (keyEvent.key() == Qt::Key_F && keyEvent.modifiers() == Qt::NoModifier)
        {
            frameEntity(mSelectedEntities.first());
            event->accept();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}
void WorldWorkspace::frameEntity(const QString& id)
{
    RenderPreview& preview = GetRenderPreview();
    if (Pending_ == true || SceneBusy() == true || IsPlayingInViewport() == true ||
        preview.IsExploringFirstPerson() == true || preview.IsRayPathInspection() == true)
    {
        return;
    }
    const QJsonObject components = Document_.Entity(id).value(QStringLiteral("components")).toObject();
    WorldGiProbeVolume volume;
    QString error;
    const bool isProbeVolume = IsBuiltInWorld(Document_) == true &&
                               ReadWorldGiProbeVolume(components, volume, error) == true && volume.Grid.Counts[0] != 0;
    QString spawnError;
    if (isProbeVolume == false && HasWorldFirstPersonPlayer(Document_, id) == true)
    {
        gameplay::camera::CameraSample spawn;
        float32 speed = 0;
        if (ReadWorldFirstPersonPlayer(Document_, id, spawn, speed, spawnError) == true)
        {
            if (preview.FrameBounds(gameplay::traversal::WalkingController::ComputeBodyBounds(spawn.Pose.Position)) ==
                false)
            {
                Changed(QStringLiteral("Cannot frame this player. Use Frame all, then try framing the player again."));
            }
            return;
        }
    }
    bool isFramed =
        isProbeVolume == true ? preview.FrameBounds(ComputeWorldGiProbeVolumeBounds(volume)) : preview.FrameEntity(id);
    for (const PreviewAnalyticSurface& surface : preview.Scene().AnalyticSurfaces)
    {
        if (isFramed == false && surface.Id == id && surface.Kind != graphics::renderer::AnalyticSurfaceKind::Sphere)
        {
            // An unbounded plane or screen has no extent to frame, so frame the outline that marks its Transform.
            isFramed = preview.FrameBounds(surface.Kind == graphics::renderer::AnalyticSurfaceKind::PlanarMask
                                               ? ComputePlanarMaskOutlineBounds(surface.Mask, surface.ShapeToWorld)
                                               : ComputePlaneOutlineBounds(surface.ShapeToWorld));
        }
    }
    if (isFramed == false)
    {
        Changed(
            spawnError.isEmpty() == true
                ? QStringLiteral("Cannot frame this entity. Choose an entity with a visible mesh, or use Frame all.")
                : spawnError);
    }
}
void WorldWorkspace::showEntityMenu(const QPoint& positionGlobal, const QString& entityId)
{
    if (Document_.Loaded() == false)
    {
        return;
    }
    if (Pending_ == false && SceneBusy() == false && entityId.isEmpty() == false &&
        mSelectedEntities.contains(entityId) == false)
    {
        static_cast<void>(SelectEntity(entityId));
    }
    updateEntityVisibilityAction();
    mEntityMenu->popup(positionGlobal);
}
void WorldWorkspace::populateTransformParents(QMenu& inoutMenu)
{
    inoutMenu.clear();
    bool canParent = Document_.HasBuiltInSchema() == true && mSelectedEntities.isEmpty() == false;
    bool hasParent = false;
    for (const QString& key : mSelectedEntities)
    {
        const QJsonObject entity = Document_.Entity(key);
        canParent = canParent == true && Document_.CanParentTransform(entity) == true;
        hasParent = hasParent == true || Document_.GetHierarchyParent(entity).isEmpty() == false;
    }
    inoutMenu.menuAction()->setVisible(canParent);
    if (canParent == false)
    {
        return;
    }
    const auto addChoice = [this, &inoutMenu](const QString& label, const QString& parent) {
        QAction* action = inoutMenu.addAction(label);
        action->setData(parent);
        connect(action, &QAction::triggered, this, [this, parent]() {
            if (Pending_ == true || SceneBusy() == true ||
                (mSequenceTimelineOrNull != nullptr && mSequenceTimelineOrNull->IsPreviewing() == true))
            {
                Changed(tr("Finish the current edit and stop Sequencer preview before changing parents."));
                return;
            }
            QString error;
            if (Document_.SetTransformParent(mSelectedEntities, parent, error) == false)
            {
                Changed(error);
                return;
            }
            Render();
            Snapshot();
            Changed(tr("Parent changed. World poses are preserved. Undo is available."));
        });
    };
    if (hasParent == true)
    {
        addChoice(tr("World Root"), {});
    }
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString key = Document_.GetEntityKey(entity);
        if (Document_.IsTransformHinge(entity) == true && mSelectedEntities.contains(key) == false)
        {
            addChoice(Document_.GetQualifiedEntityName(key).replace(u'&', QStringLiteral("&&")), key);
        }
    }
    if (inoutMenu.isEmpty() == true)
    {
        inoutMenu.addAction(tr("Create a Hinge from Add World Preset first"))->setEnabled(false);
    }
}

QJsonObject WorldWorkspace::getRenderableBinding()
{
    return GetRenderPreview().Scene().RenderableBinding;
}
bool WorldWorkspace::setEntitiesVisible(const QStringList& keys, bool isVisible)
{
    // A refusal keeps the inspector as it is, so unapplied fields are never rebuilt away.
    if (Pending_ == true)
    {
        Changed(QStringLiteral("Apply or reset the inspector edits before hiding or showing entities."));
        return false;
    }
    if (SceneBusy() == true)
    {
        Changed(QStringLiteral("Wait for the scene operation to finish, then hide or show entities."));
        RenderInspector();
        return false;
    }
    QString error;
    if (SetWorldEntitiesVisible(Document_, keys, isVisible, getRenderableBinding(), error) == false)
    {
        Changed(error);
        RenderInspector();
        return false;
    }
    Render();
    Snapshot();
    Changed(isVisible == true ? QStringLiteral("Shown in the viewport and in Play. Undo is available.")
                              : QStringLiteral("Hidden from the viewport and Play, with any mesh parented to it. A "
                                               "hidden mesh does not collide. Undo is available."));
    return true;
}
void WorldWorkspace::toggleEntityVisibility(const QString& key)
{
    const QJsonObject entity = Document_.Entity(key);
    const WorldEntityVisibility visibility = GetWorldEntityVisibility(Document_,
                                                                      entity,
                                                                      getRenderableBinding(),
                                                                      GetHiddenSceneEntityKeys(Document_.Draft()));
    if (visibility == WorldEntityVisibility::HiddenByParent)
    {
        Changed(QStringLiteral("“%1” is hidden because a parent is hidden. Show that parent to show it.")
                    .arg(entity.value(QStringLiteral("name")).toString()));
        return;
    }
    if (visibility != WorldEntityVisibility::NotApplicable)
    {
        static_cast<void>(setEntitiesVisible({key}, visibility == WorldEntityVisibility::Hidden));
    }
}
void WorldWorkspace::updateEntityVisibilityAction()
{
    const QJsonObject binding = getRenderableBinding();
    const QSet<QString> hiddenSceneKeys = GetHiddenSceneEntityKeys(Document_.Draft());
    bool canChange = mSelectedEntities.isEmpty() == false;
    bool hasHidden = false;
    for (const QString& key : mSelectedEntities)
    {
        const WorldEntityVisibility visibility =
            GetWorldEntityVisibility(Document_, Document_.Entity(key), binding, hiddenSceneKeys);
        canChange = canChange == true && visibility != WorldEntityVisibility::NotApplicable;
        hasHidden = hasHidden == true || visibility == WorldEntityVisibility::Hidden;
    }
    // A selection with any hidden entity offers Show, so one command brings back everything it hid.
    mToggleEntityVisibility->setText(hasHidden == true ? QStringLiteral("Show") : QStringLiteral("Hide"));
    mToggleEntityVisibility->setData(hasHidden);
    mToggleEntityVisibility->setEnabled(canChange == true && Pending_ == false && SceneBusy() == false);
    mToggleEntityVisibility->setStatusTip(canChange == true || mSelectedEntities.isEmpty() == true
                                              ? QString()
                                              : QStringLiteral("Only meshes can be hidden. Switch lights in the "
                                                               "Lights list."));
}
void WorldWorkspace::initializeSequenceTimeline(QLayout& inoutFiles, QVBoxLayout& inoutHeader)
{
    if (PreviewViewport::GetPresentation() == ViewportPresentation::BrowserCanvas ||
        PreviewViewport::CanPresent() == false)
    {
        return;
    }
    mSequenceTimelineOrNull = new WorldSequenceTimeline(this);
    mSequencerToggleOrNull = new QPushButton(tr("Sequencer"), this);
    mSequencerToggleOrNull->setCheckable(true);
    mSequencerToggleOrNull->setProperty("density", QStringLiteral("compact"));
    mSequencerToggleOrNull->setObjectName(QStringLiteral("worldSequencerToggle"));
    inoutFiles.addWidget(mSequencerToggleOrNull);
    inoutHeader.addWidget(mSequenceTimelineOrNull);
    mSequenceTimelineOrNull->hide();
    connect(mSequenceTimelineOrNull,
            &WorldSequenceTimeline::BrowseSequencesRequested,
            this,
            &WorldWorkspace::BrowseSequencesRequested);
    connect(mSequenceTimelineOrNull, &WorldSequenceTimeline::SequenceSaved, this, &WorldWorkspace::SequenceSaved);
    connect(mSequenceTimelineOrNull,
            &WorldSequenceTimeline::ApplyPoseRequested,
            this,
            &WorldWorkspace::commitViewportPlacement);
    connect(mSequencerToggleOrNull, &QPushButton::toggled, this, [this](bool isOpen) {
        mSequenceTimelineOrNull->setVisible(isOpen);
        if (isOpen == false)
        {
            mSequenceTimelineOrNull->StopPreview();
        }
    });
}
void WorldWorkspace::OpenProjectSequence(const QString& path)
{
    if (mSequenceTimelineOrNull == nullptr)
    {
        Q_EMIT StatusMessage(tr("Open this project in the native Editor to preview sequences."), true);
        return;
    }
    EditorSequenceSource source;
    QString error;
    if (WorldSequenceTimeline::ReadProjectSequence(Root_, path, source, error) == false)
    {
        Q_EMIT StatusMessage(tr("%1 — %2").arg(QFileInfo(path).completeBaseName(), error), true);
        return;
    }
    if (mSequenceTimelineOrNull->IsForCurrentWorld(source) == false)
    {
        const std::string_view locator = source.Document.WorldPath.View();
        if (locator.empty() == false)
        {
            const QString relativeWorld = QString::fromUtf8(locator.data(), static_cast<qsizetype>(locator.size()));
            const QString worldPath = QDir(Root_).filePath(relativeWorld);
            if (worldPath != Path_ && Open(worldPath) == false)
            {
                return;
            }
        }
        else if (Document_.Loaded() == false)
        {
            Q_EMIT StatusMessage(tr("Open the World this sequence was authored against, then open the sequence."),
                                 true);
            return;
        }
    }
    mSequencerToggleOrNull->setChecked(true);
    static_cast<void>(mSequenceTimelineOrNull->OpenSequence(path, source));
}

void WorldWorkspace::CreateProjectSequence()
{
    if (mSequenceTimelineOrNull == nullptr || Document_.Loaded() == false)
    {
        Q_EMIT StatusMessage(tr("Open a World in the native Editor before creating a sequence."), true);
        return;
    }
    mSequencerToggleOrNull->setChecked(true);
    mSequenceTimelineOrNull->CreateSequence();
}

void WorldWorkspace::refreshSequenceTimeline(bool canEdit)
{
    if (mSequenceTimelineOrNull == nullptr)
    {
        return;
    }
    RenderPreview& preview = GetRenderPreview();
    PreviewViewport& viewport =
        &preview == &Scene_->GetRenderPreview() ? Scene_->GetViewport() : Render_->GetViewport();
    mSequenceTimelineOrNull->SetWorld(Document_,
                                      Path_,
                                      Root_,
                                      viewport,
                                      preview,
                                      mSelectedEntities.size() == 1 ? Selected_ : QString{},
                                      canEdit);
}
void WorldWorkspace::bindStripPanel(WorldStripPanel& inoutPanel)
{
    mStripPanelOrNull = &inoutPanel;
    connect(&inoutPanel, &WorldStripPanel::SelectionChanged, this, &WorldWorkspace::refreshStripGuides);
    connect(&inoutPanel,
            &WorldStripPanel::ScreenRequested,
            this,
            [this, key = Selected_](const QJsonObject& screen, int32 selected) { commitStrip(key, screen, selected); });
    refreshStripGuides();
}

void WorldWorkspace::refreshStripGuides()
{
    if (mStripPanelOrNull == nullptr || mStripEntity != Selected_)
    {
        return;
    }
    mStripSelection = mStripPanelOrNull->GetSelection();
    for (PreviewViewport* viewport : {&Render_->GetViewport(), &Scene_->GetViewport()})
    {
        viewport->GetObjectInteraction().SetStrip(mStripPanelOrNull->GetScreen(),
                                                  mStripSelection,
                                                  mStripPanelOrNull->GetGuides());
    }
}

void WorldWorkspace::commitStrip(const QString& id, const QJsonObject& screen, int32 selected)
{
    if (mStripPanelOrNull == nullptr || id != Selected_ || mStripEntity != id || mSelectedEntities.size() != 1)
    {
        return;
    }
    if (Pending_ == true || SceneBusy() == true || IsPlayingInViewport() == true)
    {
        mStripPanelOrNull->ShowError(
            tr("Apply or reset pending Properties, stop Play and wait for scene preparation before editing strips."));
        return;
    }
    const QJsonObject entity = Document_.Entity(id);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    const QString component = GetAnalyticSurfaceComponentId();
    QJsonObject analytic = components.value(component).toObject();
    if (analytic.value(WORLD_PLANAR_SCREEN).toObject() != mStripPanelOrNull->GetScreen())
    {
        mStripPanelOrNull->ShowError(tr("The screen changed. Reselect it before editing."));
        return;
    }
    if (screen.isEmpty() == true)
    {
        analytic.remove(WORLD_PLANAR_SCREEN);
        analytic.insert(QStringLiteral("shape"), QStringLiteral("plane"));
    }
    else
    {
        analytic.insert(WORLD_PLANAR_SCREEN, screen);
        analytic.insert(QStringLiteral("shape"), QStringLiteral("planarMask"));
    }
    components.insert(component, analytic);
    if (components == entity.value(QStringLiteral("components")).toObject())
    {
        return;
    }
    QString error;
    if (Document_.Edit(id,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       nullptr,
                       "Edit Planar Screen") == false)
    {
        mStripPanelOrNull->ShowError(error);
        Changed(error);
        return;
    }
    mStripSelection.Id = selected;
    if (mStripSelection.Mode == StripMode::Draw || screen.isEmpty() == true)
    {
        mStripSelection.Mode = StripMode::Operands;
    }
    RenderInspector();
    Snapshot();
    Changed(tr("Screen updated. Undo restores the previous construction."));
}

void WorldWorkspace::updateViewportInteraction()
{
    if (isTerrainStrokeLive() == true)
    {
        // SetWorld cancels gestures, and a live stroke's scene preparation reports the World as busy.
        // The stroke's release, cancellation or failure refreshes the interaction.
        return;
    }
    const bool isEditable = Document_.Loaded() == true && Pending_ == false && SceneBusy() == false;
    const bool canEdit = isEditable == true && mSelectedEntities.size() == 1;
    Render_->GetViewport().GetObjectInteraction().SetWorld(Document_, Selected_, canEdit);
    Scene_->GetViewport().GetObjectInteraction().SetWorld(Document_, Selected_, canEdit);
    refreshStripGuides();
    // Cameras, cuts and existing keys need no selected entity.
    refreshSequenceTimeline(isEditable);
    QAction& saveStartView = Scene_->GetViewport().GetStartViewSaveAction();
    saveStartView.setVisible(Document_.Loaded() == true && Document_.Draft().contains(QStringLiteral("scene")) == true);
    saveStartView.setEnabled(Pending_ == false && SceneBusy() == false);
    QAction& focusPick = Scene_->GetViewport().GetFocusPickAction();
    focusPick.setVisible(saveStartView.isVisible());
    focusPick.setEnabled(saveStartView.isEnabled());
    applyTerrainInteraction();
    const bool hasSelectedPlayer =
        mSelectedEntities.size() == 1 && HasWorldFirstPersonPlayer(Document_, Selected_) == true;
    mExploreFirstPersonButton->setVisible(hasSelectedPlayer);
    mExploreFirstPersonButton->setEnabled(canEdit == true && hasSelectedPlayer == true);
}
QStringList WorldWorkspace::getComponentTargets(const QString& component) const
{
    QStringList targets;
    const bool isCollider = component == GetStaticColliderComponentId();
    if (Document_.GetProjectTags().contains(component) == false &&
        (Document_.HasBuiltInSchema() == false || (isCollider == false && component != GetAlwaysLoadedComponentId())))
    {
        return targets;
    }
    const QSet<QString> selected(mSelectedEntities.cbegin(), mSelectedEntities.cend());
    for (const QJsonValue value : Document_.Draft().value(QStringLiteral("entities")).toArray())
    {
        const QJsonObject entity = value.toObject();
        const QString id = Document_.GetEntityKey(entity);
        const bool canAttach = isCollider == true
                                   ? CanAttachWorldStaticCollider(entity)
                                   : entity.value(QStringLiteral("components")).toObject().contains(component) == false;
        if (selected.contains(id) == true && canAttach == true)
        {
            targets.append(id);
        }
    }
    return targets;
}
void WorldWorkspace::exploreFirstPerson()
{
    if (isTerrainAuthoringOpen() == true)
    {
        Changed(QStringLiteral("Apply or cancel the Terrain draft before exploring the World."));
        return;
    }
    gameplay::camera::CameraSample spawn;
    float32 speed = 0;
    QString error;
    if (ReadWorldFirstPersonPlayer(Document_, Selected_, spawn, speed, error) == false)
    {
        Changed(error);
        return;
    }
    if (PreviewViewport::CanPresent() == false)
    {
        Changed(QStringLiteral("Enable the rendered World viewport to explore from the player."));
        return;
    }
    const RenderPreview& preview = GetRenderPreview();
    if (preview.Running() == false)
    {
        Changed(QStringLiteral("Resume the World viewport, then choose Explore as Player."));
        return;
    }
    if (preview.Scene().StaticColliderEntityIds != GetWorldStaticColliderEntityIds(Document_))
    {
        Changed(QStringLiteral("The World viewport has not published the Static Collider changes. Let it finish "
                               "or repair the viewport error, then try again."));
        return;
    }
    const bool hasImportedScene = Document_.Draft().contains(QStringLiteral("scene"));
    PreviewViewport& viewport = hasImportedScene == true ? Scene_->GetViewport() : Render_->GetViewport();
    if (viewport.BeginFirstPerson(spawn, speed, error) == false)
    {
        Changed(error);
        return;
    }
    Changed(QStringLiteral("Hold right mouse to look, WASD to walk, Shift to run, and Space to jump. "
                           "Escape returns to the editor view."));
}
bool WorldWorkspace::GetPlaySpawnCheck(const QString& spawn, RenderScene& outScene, math::Vector3d& outEyeWorld)
{
    gameplay::camera::CameraSample pose;
    float32 speed = 0;
    QString error;
    if (PreviewViewport::CanPresent() == false || Pending_ == true || SceneBusy() == true ||
        ReadWorldFirstPersonPlayer(Document_, spawn, pose, speed, error) == false)
    {
        return false;
    }
    const RenderPreview& preview = GetRenderPreview();
    if (preview.Running() == false ||
        preview.Scene().StaticColliderEntityIds != GetWorldStaticColliderEntityIds(Document_))
    {
        return false;
    }
    outScene = preview.Scene();
    outEyeWorld = pose.Pose.Position;
    return true;
}
bool WorldWorkspace::MovePlayerSpawn(const QString& spawn, math::Vector3d eyeWorld)
{
    const QJsonObject entity = Document_.Entity(spawn);
    if (Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false ||
        HasWorldFirstPersonPlayer(Document_, spawn) == false || math::IsFinite(eyeWorld) == false)
    {
        Changed(QStringLiteral("The First Person Player cannot be moved now; open its World and try Play again."));
        return false;
    }
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
    transform.insert(QStringLiteral("x"), eyeWorld.X);
    transform.insert(QStringLiteral("y"), eyeWorld.Y);
    transform.insert(QStringLiteral("z"), eyeWorld.Z);
    components.insert(QStringLiteral("transform"), transform);
    QString error;
    if (Document_.Edit(spawn,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       nullptr,
                       "Move Player Spawn") == false)
    {
        Changed(error);
        return false;
    }
    Selected_ = spawn;
    mSelectedEntities = {spawn};
    Render();
    Snapshot();
    Changed(QStringLiteral("Moved the First Person Player to a clear place on the floor. Undo is available."));
    return true;
}
bool WorldWorkspace::MakeEntitySolid(const QString& entity)
{
    QString error;
    if (Pending_ == true || SceneBusy() == true || mAddEntity->isEnabled() == false ||
        CanAttachWorldStaticCollider(Document_.Entity(entity)) == false)
    {
        Changed(QStringLiteral("Static Collider cannot be added to that entity now; select it in the World and add "
                               "Static Collider from Add Component."));
        return false;
    }
    if (Document_.AttachToEntities({entity}, error, GetStaticColliderComponentId()) == false)
    {
        Changed(error);
        return false;
    }
    Selected_ = entity;
    mSelectedEntities = {entity};
    Render();
    Snapshot();
    Changed(QStringLiteral("Static Collider added, so the player can stand on it. Undo is available."));
    return true;
}
const char* WorldWorkspace::getPlacementEditName() const
{
    if (mPlacementEditNameOrNull != nullptr)
    {
        return mPlacementEditNameOrNull;
    }
    // The gizmo tool names the edit, so Undo reads "Undo Rotate Entity" rather than a generic transform.
    const bool hasImportedScene = Document_.Draft().contains(QStringLiteral("scene"));
    PreviewViewport& viewport = hasImportedScene == true ? Scene_->GetViewport() : Render_->GetViewport();
    switch (viewport.GetObjectInteraction().GetTool())
    {
        case ViewportObjectInteraction::Tool::Move:
            return "Move Entity";
        case ViewportObjectInteraction::Tool::Rotate:
            return "Rotate Entity";
        case ViewportObjectInteraction::Tool::Scale:
            return "Scale Entity";
        case ViewportObjectInteraction::Tool::Select:
            break;
    }
    return "Transform Entity";
}
void WorldWorkspace::commitViewportPlacement(const QString& id, const QJsonObject& placement)
{
    if (mSequenceTimelineOrNull != nullptr && mSequenceTimelineOrNull->IsPreviewing() == true)
    {
        mSequenceTimelineOrNull->StagePlacement(id, placement);
        return;
    }
    if (tryPlaceTerrainDraft(id, placement) == true)
    {
        return;
    }
    if (id != Selected_ || Pending_ == true || SceneBusy() == true || mSelectedEntities.size() != 1)
    {
        return;
    }
    const QJsonObject entity = Document_.Entity(id);
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    QJsonObject scene = ReadWorldSceneSlot(entity);
    const QJsonObject sceneBinding = Document_.Schema().value(QStringLiteral("scene_transform")).toObject();
    const ViewportObjectInteraction::TransformPropertyNames keys{QStringLiteral("position"),
                                                                 QStringLiteral("rotation"),
                                                                 QStringLiteral("scale")};
    const bool isStandaloneProbeVolume =
        IsBuiltInWorld(Document_) == true && IsStandaloneWorldGiProbeVolume(entity, components) == true;
    bool isProbeVolumeResized = false;
    if (isStandaloneProbeVolume == true)
    {
        const QJsonArray origin = placement.value(QStringLiteral("position")).toArray();
        const QJsonArray scale = placement.value(QStringLiteral("scale")).toArray();
        if (origin.size() != AXIS_COUNT || scale.size() != AXIS_COUNT)
        {
            return;
        }
        WriteWorldGiProbeOrigin(components, origin);
        if (ReadWorldGiProbeLayout(components) == GiProbeLayout::Volume)
        {
            // The Transform scale is the box size; the probes follow it at the authored spacing.
            const QJsonObject transform = components.value(QStringLiteral("transform")).toObject();
            for (int32 axis = 0; axis < AXIS_COUNT; ++axis)
            {
                const QString key = QStringLiteral("s") + QChar('x' + axis);
                isProbeVolumeResized = isProbeVolumeResized == true || transform.value(key) != scale[axis];
                WriteWorldGiProbeSize(components, static_cast<usize>(axis), scale[axis].toDouble());
            }
        }
    }
    else if (scene.isEmpty() == false && sceneBinding.isEmpty() == true)
    {
        for (const QString& key : keys)
        {
            scene.insert(key, placement.value(key));
        }
    }
    else
    {
        const bool isScene = scene.isEmpty() == false;
        const QJsonObject binding = isScene == true ? sceneBinding : GetRenderPreview().Scene().TransformBinding;
        const QString component = binding.value(QStringLiteral("component")).toString();
        if (component.isEmpty() == true || components.contains(component) == false)
        {
            return;
        }
        QJsonObject values = components.value(component).toObject();
        const QJsonObject properties = binding.value(QStringLiteral("properties")).toObject();
        const ViewportObjectInteraction::TransformPropertyNames prefixes{QString(),
                                                                         QStringLiteral("r"),
                                                                         QStringLiteral("s")};
        for (usize kind = 0; kind < keys.GetSize(); ++kind)
        {
            const QJsonArray axes = placement.value(keys[kind]).toArray();
            const QJsonArray sceneProperties = binding.value(keys[kind]).toArray();
            for (int32 axis = 0; axis < AXIS_COUNT; ++axis)
            {
                const QString property = isScene == true
                                             ? sceneProperties[axis].toString()
                                             : properties.value(prefixes[kind] + QChar('x' + axis)).toString();
                if (property.isEmpty() == true)
                {
                    return;
                }
                values.insert(property, axes[axis]);
            }
        }
        components.insert(component, values);
    }
    QString error;
    if (Document_.Edit(id,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       scene.isEmpty() == true ? nullptr : &scene,
                       isStandaloneProbeVolume == true ? "Move Probe Volume" : getPlacementEditName()) == false)
    {
        Changed(error);
        return;
    }
    RenderInspector();
    Snapshot();
    if (isProbeVolumeResized == true)
    {
        Changed(QStringLiteral("Probe volume resized. Undo restores its size. Save World keeps the edit.") +
                describeProbeCoverage(components));
        return;
    }
    Changed(isStandaloneProbeVolume == true
                ? QStringLiteral("Probe volume moved. Undo restores its placement. Save World keeps the edit.")
                : QStringLiteral("Object transformed. Undo restores its placement; Save World keeps the edit."));
}
QJsonObject WorldWorkspace::findEditableProbeVolume(const QString& id) const
{
    if (id != Selected_ || Pending_ == true || SceneBusy() == true || mSelectedEntities.size() != 1 ||
        IsBuiltInWorld(Document_) == false)
    {
        return {};
    }
    const QJsonObject entity = Document_.Entity(id);
    const QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    return components.contains(GetGiProbeVolumeComponentId()) == true ? entity : QJsonObject{};
}

void WorldWorkspace::commitProbeFace(const QString& id, int32 axis, uint32 count, bool isMinimumFace)
{
    const QJsonObject entity = findEditableProbeVolume(id);
    if (entity.isEmpty() == true || axis < 0 || axis >= AXIS_COUNT || count < 2 ||
        count > graphics::renderer::MAX_GI_PROBE_AXIS_COUNT)
    {
        return;
    }
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    ResizeWorldGiProbeAxis(components, static_cast<usize>(axis), count, isMinimumFace);
    commitProbeVolumeEdit(entity, components);
}

void WorldWorkspace::commitProbeSize(const QString& id, int32 axis, float64 sizeMetres, bool isMinimumFace)
{
    const QJsonObject entity = findEditableProbeVolume(id);
    if (entity.isEmpty() == true || axis < 0 || axis >= AXIS_COUNT || foundation::math::IsFinite(sizeMetres) == false ||
        sizeMetres < MIN_GI_PROBE_VOLUME_SIZE_METRES || sizeMetres > MAX_GI_PROBE_VOLUME_SIZE_METRES)
    {
        return;
    }
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    if (ReadWorldGiProbeLayout(components) == GiProbeLayout::Counts)
    {
        if (IsStandaloneWorldGiProbeVolume(entity, components) == false)
        {
            return;
        }
        const QJsonObject previousComponents = components;
        const QString probeComponent = GetGiProbeVolumeComponentId();
        QJsonObject probe = components.value(probeComponent).toObject();
        probe.insert(GetGiProbeLayoutKey(), GetGiProbeLayoutWord(GiProbeLayout::Volume));
        components.insert(probeComponent, probe);
        SynchronizeWorldGiProbeLayout(previousComponents, components);
        // Keep a copy: id may refer to the selection, which can change while the confirmation below is open.
        const QString entityId = id; // NOLINT(performance-unnecessary-copy-initialization)
        const uint64 documentGeneration = DocumentGeneration_;
        QMessageBox confirmation(
            QMessageBox::Question,
            QStringLiteral("Resize beyond the probe limit"),
            QStringLiteral("Switch Probe layout from counts to volume and resize the %1 edge to %2 m? "
                           "Probe spacing stays the same. The grid can use up to %3 probes on each axis. "
                           "To cover the larger box, increase Probe spacing in Properties.")
                .arg(QChar('X' + axis))
                .arg(FormatInspectorNumber(sizeMetres))
                .arg(graphics::renderer::MAX_GI_PROBE_AXIS_COUNT),
            QMessageBox::Cancel,
            this);
        confirmation.setTextFormat(Qt::PlainText);
        QPushButton* resize =
            confirmation.addButton(QStringLiteral("Switch layout and resize"), QMessageBox::AcceptRole);
        resize->setObjectName(QStringLiteral("worldConfirmProbeVolumeResize"));
        confirmation.setDefaultButton(QMessageBox::Cancel);
        confirmation.exec();
        if (confirmation.clickedButton() != resize || DocumentGeneration_ != documentGeneration ||
            findEditableProbeVolume(entityId) != entity)
        {
            return;
        }
    }
    ResizeWorldGiProbeVolumeAxis(components, static_cast<usize>(axis), sizeMetres, isMinimumFace);
    commitProbeVolumeEdit(entity, components);
}

void WorldWorkspace::commitProbeSpacing(const QString& id, float64 spacingMetres)
{
    const QJsonObject entity = findEditableProbeVolume(id);
    if (entity.isEmpty() == true)
    {
        return;
    }
    QJsonObject components = entity.value(QStringLiteral("components")).toObject();
    WriteWorldGiProbeSpacing(components, spacingMetres);
    commitProbeVolumeEdit(entity, components);
}

void WorldWorkspace::commitProbeVolumeEdit(const QJsonObject& entity, const QJsonObject& components)
{
    const QString id = entity.value(QStringLiteral("id")).toString();
    QString error;
    if (Document_.Edit(id,
                       components,
                       entity.value(QStringLiteral("name")).toString(),
                       error,
                       nullptr,
                       "Resize Probe Volume") == false)
    {
        Changed(
            QStringLiteral(
                "Probe volume bounds could not be changed. Try a smaller drag or adjust the spacing in Properties. ") +
            error);
        return;
    }
    RenderInspector();
    Snapshot();
    Changed(QStringLiteral("Probe volume bounds updated. Undo restores them. Save World keeps the edit.") +
            describeProbeCoverage(components));
}

QString WorldWorkspace::describeProbeCoverage(const QJsonObject& components) const
{
    WorldGiProbeVolume volume;
    QString error;
    if (ReadWorldGiProbeVolume(components, volume, error) == false || volume.IsCoverageLimited() == false)
    {
        return QString();
    }
    return QLatin1Char(' ') + DescribeWorldGiProbeCoverage(volume);
}

void WorldWorkspace::saveStartView()
{
    if (Pending_ == true || SceneBusy() == true)
    {
        Changed(
            QStringLiteral("Apply or reset the pending edits and wait for the scene before setting the start view."));
        return;
    }
    PreviewStartView view;
    if (Scene_->GetRenderPreview().TryDescribeStartView(view) == false)
    {
        Changed(QStringLiteral("Switch the viewport to Perspective to set the start view; orthographic views have no "
                               "field of view."));
        return;
    }
    // The new view keeps the camera's lens, focus and exposure settings; only its framing changes.
    PreviewStartView stored;
    if (TryParseStartView(Document_.SceneLevel().value(QStringLiteral("camera")).toObject(), stored) == true &&
        stored.HasPhysicalSettings == true)
    {
        SetPhysicalCamera(
            MatchPhysicalCameraFov(stored.Physical, view.VerticalFov, Scene_->GetRenderPreview().GetViewportAspect()),
            view);
    }
    QString error;
    if (Document_.SetSceneStartView(MakeStartViewJson(view), error) == false)
    {
        Changed(error);
        return;
    }
    renderCamera();
    Snapshot();
    Changed(QStringLiteral("Start view set. The World opens here; Undo restores the previous start view and Save "
                           "World keeps it."));
}

void WorldWorkspace::renderCamera()
{
    const QJsonObject level = Document_.SceneLevel();
    PreviewStartView view;
    WorldCameraAvailability availability = WorldCameraAvailability::NoScene;
    if (Document_.Loaded() == true && level.isEmpty() == false)
    {
        const bool hasCamera = TryParseStartView(level.value(QStringLiteral("camera")).toObject(), view);
        availability = hasCamera == true ? WorldCameraAvailability::Editable : WorldCameraAvailability::NoCamera;
    }
    mCameraPanel->SetViewportAspect(Scene_->GetRenderPreview().GetViewportAspect());
    mCameraPanel->SetCamera(availability, view);
}

void WorldWorkspace::applyCameraSettings(const gameplay::camera::PhysicalCameraSettings& settings,
                                         const QString& message)
{
    if (Pending_ == true || SceneBusy() == true)
    {
        mCameraPanel->ShowError(
            QStringLiteral("Apply or discard the pending World edits and wait for the scene, then try again."));
        return;
    }
    PreviewStartView view;
    if (TryParseStartView(Document_.SceneLevel().value(QStringLiteral("camera")).toObject(), view) == false)
    {
        mCameraPanel->ShowError(QStringLiteral("This World's scene has no camera. Move the viewport to the view the "
                                               "World should open at, then choose Set start view from this view in "
                                               "its View menu."));
        return;
    }
    RenderPreview& preview = Scene_->GetRenderPreview();
    const foundation::float32 previousFov = ComputeStartViewFov(view, preview.GetViewportAspect());
    QString error;
    if (CheckPhysicalCamera(settings, error) == true)
    {
        SetPhysicalCamera(settings, view);
        static_cast<void>(Document_.SetSceneStartView(MakeStartViewJson(view), error, "Edit Camera"));
    }
    if (error.isEmpty() == false)
    {
        mCameraPanel->ShowError(error);
        return;
    }
    // Show a new field of view where the user is looking. Other settings leave navigation alone.
    const foundation::float32 fov = ComputeStartViewFov(view, preview.GetViewportAspect());
    if (fov != previousFov &&
        preview.GetVisibleCameraSample().Lens.Projection != gameplay::camera::CameraProjection::OrthographicFinite)
    {
        preview.SetVerticalFovDegrees(foundation::math::RadiansToDegrees(fov));
    }
    Render();
    Snapshot();
    mCameraPanel->ShowStatus(message);
    Changed(message);
}

void WorldWorkspace::beginFocusPick()
{
    mWorldLists->setCurrentWidget(mCameraPanel);
    QString error;
    PreviewStartView view;
    if (Pending_ == true || SceneBusy() == true)
    {
        error = QStringLiteral("Apply or discard the pending World edits and wait for the scene, then pick again.");
    }
    else if (TryParseStartView(Document_.SceneLevel().value(QStringLiteral("camera")).toObject(), view) == false)
    {
        error = QStringLiteral("This World's scene has no camera to focus. Choose Set start view from this view in the "
                               "viewport's View menu first.");
    }
    else if (Scene_->GetViewport().BeginFocusPick(error) == true)
    {
        mCameraPanel->ShowStatus(QStringLiteral("Click a surface in the viewport to focus on it. Esc cancels."));
        return;
    }
    mCameraPanel->ShowError(error);
    Changed(error);
}

void WorldWorkspace::finishFocusPick(foundation::float32 focusDistance, const QString& error)
{
    if (error.isEmpty() == false)
    {
        mCameraPanel->ShowError(error);
        return;
    }
    gameplay::camera::PhysicalCameraSettings settings = mCameraPanel->GetSettings();
    settings.Lens.IsFocusedAtInfinity = false;
    settings.Lens.FocusDistance = focusDistance;
    applyCameraSettings(settings,
                        QStringLiteral("Focus set to %1 world units from this view. Undo is available.")
                            .arg(static_cast<foundation::float64>(focusDistance), 0, 'g', FOCUS_STATUS_DIGITS));
}
} // namespace ludus::editor
