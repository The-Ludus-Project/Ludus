#pragma once

#include "world_strip.h"
#include "world_switch_inspector.h"

#include <ludus/foundation/base/core.h>

#include <ludus/foundation/identity/uuid.hpp>
#include <ludus/foundation/math/vector.hpp>
#include <ludus/gameplay/camera/physical_camera.hpp>
#include <ludus/platform/entropy.h>

#include "design_tokens.h"
#include "internal/render_graph_luminaire_coverage.h"
#include "internal/world_coverage.h"
#include "internal/world_document.h"
#include "internal/world_lighting_coverage.h"
#include "internal/world_map.h"

#include <QHash>
#include <QJsonArray>
#include <QMap>
#include <QPointF>
#include <QPointer>
#include <QRectF>
#include <QStringList>
#include <QTimer>
#include <QWidget>

QT_BEGIN_NAMESPACE
class QAction;
class QMenu;
class QPoint;
class QCheckBox;
class QComboBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QTreeWidget;
class QPlainTextEdit;
class QPushButton;
class QHBoxLayout;
class QLayout;
class QVBoxLayout;
class QResizeEvent;
class QSplitter;
class QTabWidget;
class QToolButton;
QT_END_NAMESPACE
namespace ludus::resources
{
struct SceneMaterial;
}

namespace ludus::editor
{
class WorldPropertyEditor;
class WorldStripPanel;
class WorldHumanPanel;
class WorldHumanPicker;
class WorldEntitySearch;
// Desktop, project-owned schema UI. No runtime pools or project code are loaded.
class PlayViewportSource;
struct PlayViewportStartResult;
class RenderPanel;
class RenderPreview;
class RendererWorkspace;
struct RenderScene;
struct TerrainRouteJob;
class WorldSequenceTimeline;
class LevelWorkspace;
class ColourSwatch;
class InspectorLabelColumn;
class InspectorSection;
struct WorldRenderable;
class WorldLightsPanel;
class WorldLightFlickerEditor;
class WorldMaterialDocument;
class WorldCameraPanel;
class WorldMaterialsPanel;
class WorldEnvironmentComparisonPanel;
class WorldEnvironmentPanel;
struct WorldClimateRequest;
class WorldDemoScatterTab;
class WorldTerrainPanel;
class WorldVoxelPanel;
class SaveFileWriter;
class WorldFileWatch;
class WorldExternalChangeNotice;
struct InterruptedWorldSave;
struct TerrainCookedInspection;
class WorldMapPanel;
class FlowLayout;
struct WorldLightChange;
struct WorldLightRow;
enum class PlacementValidationResult : foundation::uint8;
struct ToolingPaths;
/// Narrowest the Properties tool window becomes, in device-independent pixels: seven page gutters, room for a label
/// column beside a number field. Below it the inspector would have to clip.
inline constexpr foundation::int32 WORLD_PROPERTIES_MINIMUM_WIDTH = design::SPACING_PAGE * 7;

/// World → Render Graphs commands. The project's graph bindings (Project Settings) carry them out.
enum class WorldGraphBindingCommand : foundation::uint8
{
    /// Show which graphs this World can select and where that comes from.
    Show,
    /// Give this World its own choices, starting as a copy of the shared ones.
    Customize,
    /// Remove this World's own choices so it inherits the shared ones again.
    UseShared,
};

/// Where Play opens the game: a local editor preference, not project data.
enum class PlayMode : foundation::uint8
{
    /// The World viewport becomes the game's window (the default).
    InViewport,
    /// The game opens its own native window; the World viewport keeps the edit view.
    SeparateWindow,
};
/// How WorldWorkspace::PreparePlay resolved a Play request.
enum class PlayWindow : foundation::uint8
{
    /// Launch with the returned hosted-window address: the game plays in the World viewport.
    InViewport,
    /// Launch without a hosted window: the game opens its own window.
    SeparateWindow,
    /// Do not launch. The viewport cannot host the game; the workspace states why and offers a separate window.
    Unavailable,
};
class WorldWorkspace final : public QWidget
{
    Q_OBJECT
public:
    explicit WorldWorkspace(QWidget* parent = nullptr);
    WorldWorkspace(const ToolingPaths& tooling, QWidget* parent);
    [[nodiscard]] bool ImportScene(const QString& source);
    /// Dry-run source (a .pbrt, .gltf, .glb, .obj, .luscene.json, .vox or .luvox.json file, or a reference directory)
    /// and show the preview panel; ConfirmImportPreview then imports the previewed source. environmentFile optionally
    /// selects a latitude/longitude image inside that source folder.
    [[nodiscard]] bool PreviewImportScene(const QString& source, const QString& environmentFile = {});
    /// Import the source shown in the preview panel.
    [[nodiscard]] bool ConfirmImportPreview();
    /// Preview import `importId` (a `scene/<uuid>` from the World's import report) again from its recorded source,
    /// starting from the import options stored with it. The preview panel shows those options and accepts changes
    /// before ConfirmImportPreview commits them. An import that predates stored options previews with the defaults
    /// and says so. When the stored environment image no longer exists, no preview starts: the panel names the file
    /// and offers Choose environment… and Use source lighting. Discard preview keeps the accepted import.
    /// @return true when the preview started.
    [[nodiscard]] bool ReimportScene(const QString& importId);
    [[nodiscard]] QString Path() const
    {
        return Path_;
    }
    /// Renderer of the viewport this World shows, whose device and extraction feed the
    /// render-graph preview: the scene viewport of an imported-scene World, otherwise the
    /// render panel, which draws schema-bound and World-demo Worlds alike. RenderPreviewChanged reports a change of
    /// choice. The result is owned by this workspace; it never starts a device on the caller's behalf.
    [[nodiscard]] RenderPreview& GetRenderPreview() noexcept;
    /// @brief The cooked page revision that Show cooked pages describes for the terrain being edited.
    /// @return Null while terrain authoring is closed, Show cooked pages is off, or the last refresh failed or does
    /// not match the ready terrain view. The inspection is owned by the Terrain panel and changes on its next refresh.
    [[nodiscard]] const TerrainCookedInspection* GetTerrainCookedInspectionOrNull() const noexcept;
    /// Route both World extraction surfaces through the selected project renderer.
    void UseProjectGraph(RendererWorkspace& inoutWorkspace);
    void SetProject(const QString& root, foundation::uint64 epoch);
    [[nodiscard]] bool CreateProjectTag(const QString& id, QString& outError);
    void ShowNewProjectTag();
    void ShowWorldQuery();
    [[nodiscard]] bool Open(const QString& path);
    /// Open a saved sequence in the timeline, switching to its authored World if necessary.
    void OpenProjectSequence(const QString& path);
    /// Start a new sequence for the current World.
    void CreateProjectSequence();
    /// Move keyboard focus to the failed open's recovery action, if a failure is shown.
    void FocusOpenProblem();
    [[nodiscard]] bool Create(const QString& path);
    [[nodiscard]] bool Save();
    [[nodiscard]] bool ConfirmDiscard();
    [[nodiscard]] bool Dirty() const noexcept;
    /// Whether the inspector holds unapplied or incomplete field edits that must be applied or corrected before Play.
    [[nodiscard]] LUDUS_INLINE bool HasPendingInspectorEdits() const noexcept
    {
        return Pending_;
    }
    /// Whether the applied World draft differs from its saved file on disk.
    [[nodiscard]] bool HasUnsavedAppliedEdits() const noexcept;
    /// Whether the open World has never been saved to a regular file yet and needs a save path before Play.
    [[nodiscard]] bool NeedsSavePath() const noexcept;
    /// Focus the pending or invalid inspector edit without changing the applied World document.
    /// @return The explanation shown to the author; empty when no inspector edit is pending.
    [[nodiscard]] QString FocusPendingInspectorEdit();
    /// Choose the project-relative save path for a never-saved World before saving it for Play.
    /// @return False with outError when the World already has a saved file or path is invalid.
    [[nodiscard]] bool SetNewWorldSavePath(const QString& path, QString& outError);
    /// Whether a save accepted by Save() still waits for the imported scene's asset validation before it writes the
    /// World. Dirty() turns false once the deferred save writes; it stays true if that save fails.
    [[nodiscard]] LUDUS_INLINE bool IsSavePending() const noexcept
    {
        return SavePending_;
    }
    /// True when the entity inspector holds edits that have not been applied to the World document yet.
    [[nodiscard]] LUDUS_INLINE bool HasUnappliedEdits() const noexcept
    {
        return Pending_;
    }
    /// Number of unapplied inspector field edits waiting for Apply or Reset.
    [[nodiscard]] LUDUS_INLINE foundation::int32 GetUnappliedEditCount() const
    {
        return countUnappliedFields();
    }
    /// True while a blocking scene assembly or validation operation runs.
    [[nodiscard]] LUDUS_INLINE bool IsSceneBusy() const noexcept
    {
        return SceneBusy();
    }
    [[nodiscard]] bool CanSave() const noexcept
    {
        return Document_.Loaded() && SceneBusy() == false;
    }
    [[nodiscard]] bool CanUndo() const noexcept;
    [[nodiscard]] bool CanRedo() const noexcept;
    void StopPreview() noexcept;
    /// @brief Stop the World viewport while the game plays in its own window; ResumePreview restarts it.
    ///
    /// A scene that waits for the viewport's first frame keeps its candidate across the pause, as when Play opened
    /// the World moments before.
    void PausePreview() noexcept;
    /// The Play mode chosen next to Play This World. Read from the editor's preferences at
    /// construction; InViewport when none was saved.
    [[nodiscard]] PlayMode GetPlayMode() const noexcept;
    /// Choose where the next Play opens the game and save the choice in the editor's preferences
    /// (QSettings). A game already running does not move.
    void SetPlayMode(PlayMode mode);
    /// @brief Resolve a Play request before launching the game.
    ///
    /// SeparateWindow never touches the viewport, and the game is launched without a hosted
    /// window. InViewport tries to host the game in the World viewport. On refusal,
    /// nothing is launched and the workspace shows the reason with a "Play in a separate
    /// window" offer, which emits PlayActionRequested(PlayMode::SeparateWindow). Play never switches
    /// modes silently.
    /// @param mode Where to open the game; normally GetPlayMode().
    /// @param outAddress The game's `LUDUS_HOSTED_WINDOW` value; set only for PlayWindow::InViewport.
    /// @return How to launch, or Unavailable to launch nothing.
    [[nodiscard]] PlayWindow PreparePlay(PlayMode mode, QString& outAddress);
    /// Why Play in the viewport is unavailable, as the workspace shows it; empty while no refusal is shown.
    [[nodiscard]] QString GetPlayUnavailableText() const;
    /// Save the World and emit PlayRequested when the saved document is ready for its configured game.
    void SaveAndRequestPlay(PlayMode mode);
    /// Check that the open built-in World has a saved path inside the project, has no pending inspector edits,
    /// and has the First Person Player spawn. Applied unsaved edits are allowed.
    /// @param spawn Entity key of the spawn the project's Play start names.
    /// @param outWorld The World's project-relative path; set only on success.
    /// @param outError How to repair the World or the Play start; set only on failure.
    [[nodiscard]] bool CheckBuiltInPlaySpawn(const QString& spawn, QString& outWorld, QString& outError) const;
    /// Add a First Person Player at the World's start view as one undoable edit and select it, as
    /// Add Object > First Person Player does. False, with the reason in the status, when the World cannot be
    /// edited or is not a default World; the World is then unchanged.
    [[nodiscard]] bool PlacePlayerSpawn();
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
    /// Add an installed kit assembly's pieces as one undoable edit and select them. False, with the reason and its
    /// repair in the status, leaves the World unchanged.
    /// @param assembly Assembly ID, for example "valley".
    [[nodiscard]] bool AddKitAssembly(const QString& assembly);
#endif
    /// Copy what CheckSpawnFooting needs to test First Person Player spawn: the running World viewport's published
    /// scene, with its Static Collider surfaces, and the spawn's eye in world metres. The copy shares the scene's
    /// storage, so a worker thread may check it while the viewport moves on.
    /// @return False when the check cannot run now: no running viewport, colliders the viewport has not yet
    /// published, or no readable spawn. Preparation still refuses an unusable spawn then. Outputs are set only on
    /// success.
    [[nodiscard]] bool
    GetPlaySpawnCheck(const QString& spawn, RenderScene& outScene, foundation::math::Vector3d& outEyeWorld);
    /// Move First Person Player spawn so its eye is at eyeWorld (world metres), keeping its rotation, as one
    /// undoable "Move Player Spawn" edit, and select it. False, with the reason in the status, leaves the World
    /// unchanged.
    [[nodiscard]] bool MovePlayerSpawn(const QString& spawn, foundation::math::Vector3d eyeWorld);
    /// Add Static Collider to entity as one undoable edit so the player can stand on it, and select it. False, with
    /// the reason in the status, leaves the World unchanged.
    [[nodiscard]] bool MakeEntitySolid(const QString& entity);
    /// Label the World viewport while a game runs in its own window, or remove the label.
    void SetPlayingElsewhere(bool isPlayingElsewhere);
    /// Return the viewport to editing and close the game's window, if a game plays in it.
    void EndPlayInViewport() noexcept;
    /// Ask the game playing in the viewport to close its window.
    void RequestPlayClose() noexcept;
    /// Whether a game is playing in the World viewport.
    [[nodiscard]] bool IsPlayingInViewport() const noexcept;
    /// The game playing in the World viewport, for hosted recording; null while none plays.
    [[nodiscard]] PlayViewportSource* GetPlaySourceOrNull() const noexcept;
    /// Whether the World viewport shows the playing game's first frame and later ones, so the game takes input.
    [[nodiscard]] bool IsShowingPlayFrames() const noexcept;
    /// @brief Show the editor view in the World viewport again, as after a game played elsewhere.
    ///
    /// While the imported scene is busy (an assembly, a verification or a placement cook), the resume waits and runs
    /// once the scene finishes; StopPreview(), opening another World or closing this one withdraws it.
    void ResumePreview();
    [[nodiscard]] bool PreviewRunning() const noexcept;
    /// Whether the World viewport runs, validates a load that will start it, or waits to resume for a busy scene, as
    /// a resume after Play does. StopPreview ends each; pausing for Play uses this to decide whether to resume
    /// afterwards.
    [[nodiscard]] bool IsPreviewRunningOrStarting() const noexcept;
    /// Whether the viewport Play in the viewport would host the game on runs with its GPU device admitted. A
    /// viewport reports running before its device exists, and Play asks that device to share the game's frames.
    [[nodiscard]] bool IsPlayViewportReady() noexcept;
    /// Local World, camera, selection and splitter preferences. Hidden chrome records the
    /// normal splitter arrangement that will return when its controls are shown again.
    [[nodiscard]] QJsonObject Session() const;
    /// Restore local session preferences on the GUI thread. An accepted splitter state
    /// also replaces the normal arrangement retained while chrome is hidden; restoring
    /// preferences keeps that compact presentation active.
    void RestoreSession(const QJsonObject& state);
    void Undo();
    void Redo();
    /// Undo or redo to World history position `cursor` in one step, as Undo does; false leaves the World as is.
    [[nodiscard]] bool JumpToHistory(foundation::int32 cursor);
    /// Apply a luminaire repair (RendererWorkspace::MakeRenderWarningRepair) to the open default-schema World as one
    /// undoable edit: create the fitted luminaire, or move and resize the named one, and select it.
    /// @return False, with the reason in the status, when the World cannot be edited, is not a default World or no
    /// longer has that luminaire; the World is then unchanged.
    [[nodiscard]] bool ApplyLuminaireRepair(const RenderGraphLuminaireCoverage& repair);
    /// Apply a World lighting repair (RendererWorkspace::MakeWorldLightingRepair) to the open default-schema World as
    /// one undoable edit: create the sun it describes and select it.
    /// @return False, with the reason in the status, when the World cannot be edited or is not a default World; the
    /// World is then unchanged.
    [[nodiscard]] bool ApplySunRepair(const WorldLightingCoverage& repair);
    /// Apply an Add values repair (RendererWorkspace::MakeUniformRepair) as one undoable edit: give each listed
    /// renderable the per-draw values it lacks, set to zero (ApplyWorldUniformRepair).
    /// @return False, with the reason in the status, when the World cannot be edited now or no listed object still
    /// lacks values; the World is then unchanged.
    [[nodiscard]] bool ApplyUniformRepair(const RenderGraphUniformRepair& repair);
    [[nodiscard]] bool Apply();
    [[nodiscard]] bool Recover();
    /// Compare the open World file with the revision this editor accepted. Without unsaved edits a valid outside
    /// change becomes one undoable edit; otherwise a notice above the viewport offers the choices. Waits for a safe
    /// point while a scene is prepared, a game plays, or a dialog, drag or save is in progress. The file watch and
    /// application activation call this.
    void CheckForExternalChange();
    [[nodiscard]] const WorldDocument& Document() const noexcept
    {
        return Document_;
    }
    /// The entity key of the current selection in the open World; empty when nothing is selected.
    [[nodiscard]] LUDUS_INLINE const QString& GetSelectedEntity() const noexcept
    {
        return Selected_;
    }
    /// Entity keys of every selected hierarchy row, in hierarchy order.
    [[nodiscard]] LUDUS_INLINE const QStringList& GetSelectedEntities() const noexcept
    {
        return mSelectedEntities;
    }
    /// Select several entities of the open World by ID. IDs that it lacks are left out.
    /// @return False, keeping the selection, when the World has none of them.
    [[nodiscard]] bool SelectEntities(const QStringList& ids);
    /// Select one entity of the open World by ID, as a hierarchy click does.
    /// @return False when the World has no such entity (for example an imported scene object).
    [[nodiscard]] bool SelectEntity(const QString& id);
    void RevealFlashlightField(const QString& entity, const QString& field);
    void RevealSwitchRule(const QString& entity, const QString& repair);
    void BeginSwitchTrace(const QString& world);
    void AppendSwitchTrace(const QString& chunk);
    void EndSwitchTrace();
    /// Select a World entity and open its Material section, preserving any pending inspector edits.
    /// Returns a message for the requesting surface if navigation is unavailable.
    [[nodiscard]] QString RevealPowerMaterial(const QString& entityId);
    /// Move the entity inspector (name, component fields, Add Component, Apply and Reset)
    /// out of this view into newParent, for a shell Properties tool window. The panel keeps
    /// editing this workspace's draft; this workspace keeps owning its state. Call once.
    /// @return The moved panel; it lives as long as newParent keeps it.
    [[nodiscard]] QWidget* TakePropertiesPanel(QWidget* newParent);
    /// Move the Lights / Materials / Environment tabs (with Scatter where the World demo adds it) out of the entity
    /// hierarchy column into newParent, so the hierarchy keeps the whole column. Call once, after the constructor.
    /// @return The moved tabs; they live as long as newParent keeps them.
    [[nodiscard]] QWidget* TakeWorldLists(QWidget* newParent);
    /// Show or hide everything around the viewport: the file and render controls above it,
    /// the entity hierarchy beside it, the status line below it, and the inspector while it
    /// is still in this view. The viewports are never hidden, reparented or recreated, so
    /// their native surfaces only resize. Showing again restores the splitter sizes that
    /// were in place when the chrome was hidden. Visibility each control derives from the
    /// document (import preview, Play, scene cancellation) is unaffected.
    void SetChromeVisible(bool isVisible);
    /// Show the viewports' Maximize / Restore button in the state of the window's Focus Viewport: true while the
    /// panels are hidden, so the button offers the way back. Called by the main window whenever the state changes.
    void SetViewportFocused(bool isFocused);
    /// False while SetChromeVisible(false) is in effect.
    [[nodiscard]] bool IsChromeVisible() const noexcept
    {
        return mIsChromeVisible;
    }
    /// Save edited grids, and the World saved with one, through `inoutWriter`, which must outlive this workspace.
    void SetSaveWriter(SaveFileWriter& inoutWriter) noexcept;
    /// Open the Voxel Editor panel for a Voxel Grid entity.
    [[nodiscard]] bool OpenVoxelEditor(const QString& key, QString& outError);
    /// The Voxel Editor panel, owned by this workspace.
    [[nodiscard]] LUDUS_INLINE WorldVoxelPanel* GetVoxelPanelOrNull() noexcept
    {
        return mVoxelPanelOrNull;
    }
    /// The World Map panel (WB01, internal/world_map_view.h); it lives as long as this workspace.
    [[nodiscard]] WorldMapPanel& GetMapPanel() noexcept;
    /// Show or hide the World Map beside the viewport. The map keeps its extent, layers and tool while hidden; the
    /// 3D viewport keeps its camera.
    void SetMapVisible(bool isVisible);
    [[nodiscard]] bool IsMapVisible() const noexcept;
    /// ID of the selected named map area of the open World; empty when none is selected.
    [[nodiscard]] LUDUS_INLINE const QString& GetSelectedMapArea() const noexcept
    {
        return mSelectedMapArea;
    }
    /// Select a named map area, as a map click does; the entity selection is kept. False for an unknown ID.
    [[nodiscard]] bool SelectMapArea(const QString& id);
    /// @brief Move a selected entity across the plan as one undoable "Move Entity on Map" edit, keeping its height,
    ///        rotation and scale.
    /// @param key Entity key; it must be the single selection and placed in World space (no scene parent).
    /// @param deltaPlan Metres along World X and World Z.
    /// @return False, with the reason in the map's status line, when the edit is refused; the World is then unchanged.
    [[nodiscard]] bool MoveEntityOnMap(const QString& key, QPointF deltaPlan);
    /// @brief Add a named area with these plan bounds (metres; x is World X, y is World Z) as one undoable
    ///        "Add Map Area" edit, and select it.
    /// @param outId The new area's ID; set only on success.
    /// @return False, with the reason in the map's status line, when the edit is refused; the World is then unchanged.
    [[nodiscard]] bool AddMapArea(const QRectF& boundsPlan, QString& outId);
    /// Rename a named area as one undoable "Rename Map Area" edit; false leaves the World unchanged.
    [[nodiscard]] bool RenameMapArea(const QString& id, const QString& name);
    /// Delete a named area as one undoable "Delete Map Area" edit; false leaves the World unchanged.
    [[nodiscard]] bool DeleteMapArea(const QString& id);
    /// @brief Explore as Player from the walkable place nearest a plan point, for a ground-level inspection.
    ///
    /// Uses the selected First Person Player, or the World's first one, for speed and heading, placed temporarily
    /// on the highest walkable Static Collider surface at the point (FindWalkStart). No spawn or other World data
    /// changes; Escape returns to the 3D view's previous camera and the map keeps its extent and selection.
    /// @return False, with the reason and its repair in the map's status line, when the walk cannot start.
    [[nodiscard]] bool WalkFromMap(QPointF positionPlan);
    /// Frame a plan extent in the 3D viewport's editor camera, over the presented scene's heights.
    void ShowPlanIn3D(const QRectF& boundsPlan);
    /// Replace the entropy source that mints World, entity and scene-level IDs,
    /// including the embedded 3D level workspace's. Production keeps
    /// platform::GetSystemEntropySource(); tests inject a controlled or failing source.
    /// @pre No scene operation is running.
    void SetEntropySource(const foundation::identity::EntropySource& entropy) noexcept;
Q_SIGNALS:
    /// A viewport's Maximize / Restore button was activated; the main window toggles Focus Viewport.
    void FocusViewportRequested();
    void DocumentChanged();
    /// The viewport starts to draw unapplied field edits, or stops.
    void DrawnDraftChanged();
    /// The author chose Create Render Variable on a scalar field of the selected object.
    void RenderVariableRequested(const QString& entity, const QString& component, const QString& field);
    void BrowseSequencesRequested();
    void SequenceSaved(const QString& path);
    void BehaviorScriptRequested(const QString& asset, int line = 0);
    void BehaviorResultRequested(const QString& entity);
    /// Show Render Participation: explain how the drawing render graph uses this entity.
    void RenderParticipationRequested(const QString& entity);
    void MaterialPropertiesRequested();
    /// "Show in Materials" moved the World lists to the Materials tab; a tool window hosting them brings them forward.
    void WorldListsRequested();
    /// World → Render Graphs: act on this World's graph bindings.
    void GraphBindingsRequested(ludus::editor::WorldGraphBindingCommand command);
    void PreviewStarting();
    /// Play This World was chosen, or the separate-window offer after a refusal.
    /// @param mode Where the game should open.
    void PlayActionRequested(ludus::editor::PlayMode mode);
    /// The World finished saving for its configured game.
    void PlayRequested(ludus::editor::PlayMode mode);
    /// GetRenderPreview now returns a different viewport renderer (the shown view changed).
    void RenderPreviewChanged();
    /// The outermost World just accepted, before its extraction can enter either viewport.
    void RenderTargetChanged(const QString& absolutePath);
    void SessionNavigationRestored();
    /// A game started or stopped playing in the World viewport (GetPlaySourceOrNull changed).
    void PlayInViewportChanged();
    /// The World or its viewport reported what an edit, import, save, pause or Play did; the window shows it in its
    /// status bar without resizing the viewport. OpenProblemChanged reports failed opens separately.
    /// @param message One or more sentences for the user, already including any recovery warning or repair.
    /// @param isFailure True for a refusal or failure, which stays shown until another message replaces it.
    void StatusMessage(const QString& message, bool isFailure);
    /// The current World-open failure. Empty arguments clear the previous failure.
    void OpenProblemChanged(const QString& path, const QString& message);

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    [[nodiscard]] PlayViewportStartResult beginPlayInViewport();
    bool eventFilter(QObject* watched, QEvent* event) override;
    [[nodiscard]] bool loadProjectSchema(WorldDocument& inoutCandidate,
                                         QByteArray& outSchema,
                                         QString& outError,
                                         bool isWorldDemo = false) const;
    struct WorldOpenFailure final
    {
        QString Reason;
        QString NextStep = {};
    };
    [[nodiscard]] bool reportOpenFailure(const QString& path, const WorldOpenFailure& failure);
    void clearOpenFailure();
    enum class WorldCloseDecision : foundation::uint8
    {
        Proceed,
        Discard,
        Cancel,
    };
    [[nodiscard]] WorldCloseDecision requestCloseDecision();
    [[nodiscard]] bool openWorld(const QString& path, bool hasConfirmedDiscard);
    void inspectParentConflict(const QString& description);
    void removeDiscardedRecovery();
    [[nodiscard]] bool Inside(const QString& path, bool existing) const;
    /// A blocking scene operation runs, or a full assembly waits for a background placement cook;
    /// World edits and the viewport gizmo wait. A placement cook alone keeps them available.
    [[nodiscard]] bool SceneBusy() const noexcept;
    /// SceneBusy(), or a background placement cook occupies the scene operation thread: operations
    /// that start a scene operation themselves (open, import, draft preview, recovery) wait.
    [[nodiscard]] bool isSceneWorkerActive() const noexcept;
    /// Run a ResumePreview that waited for the busy scene, once the scene is idle.
    void resumePendingPreview();
    /// Stop both viewports; a paused scene keeps a candidate that waits for the viewport's first frame.
    void stopViewports(bool shouldKeepSceneCandidate) noexcept;
    void RefreshScene();
    /// Adopt or report a background placement cook; run a full assembly it deferred.
    void placementValidationFinished(PlacementValidationResult result);
    /// Forget the validated and presented scene so the next RefreshScene assembles the level.
    void invalidateScene();
    void SceneCompleted(bool accepted);
    void SceneVerified(bool accepted);
    void completePlayAfterSave(bool isSaved);
    void Render();
    void RenderInspector();
    /// Selected entities that can receive component as one edit; empty unless a multiple selection can add it.
    [[nodiscard]] QStringList getComponentTargets(const QString& component) const;
    void initializeTerrainAuthoring();
    /// @param isPaintingFoliage Open the panel as the Paint Foliage dock of an existing terrain.
    void showTerrainAuthoring(const QString& key = {}, bool isPaintingFoliage = false);
#if LUDUS_TARGET_OS != LUDUS_OS_WEB
    void populateKitAssemblies(QMenu& inoutMenu);
#endif
    void updateTerrainActions();
    void queueTerrainPreview();
    void prepareTerrainPreview();
    void terrainBoundLoaded(bool isAccepted);
    void finishTerrainPreview(bool isAccepted, const QString& error = {});
    void cancelTerrainRequest();
    void closeTerrainAuthoring(bool shouldRestoreWorld);
    void restoreTerrainWorld();
    void checkTerrainBase();
    void refreshTerrainBase();
    void commitTerrainDraft();
    /// Preview the dragged stroke on the terrain while the button is held; only release commits it.
    void previewTerrainStroke(const QJsonArray& points);
    void queueTerrainStroke(const QJsonArray& points);
    /// Prepare and commit the layer or plant change the Paint Foliage dock asked for, as one undoable edit.
    void queueTerrainFoliageStep();
    /// Show the ready view's plants in the Paint Foliage dock and explain the last stroke.
    void updateTerrainFoliage();
    /// Discard a live stroke and show the surface it started from again.
    void abandonTerrainStroke();
    void cancelTerrainBrushGesture();
    /// A brush drag is previewing on the terrain. Workspace refreshes then keep the gesture alive.
    [[nodiscard]] bool isTerrainStrokeLive() const;
    void frameTerrainDraft();
    [[nodiscard]] bool isTerrainAuthoringOpen() const;
    [[nodiscard]] bool canEditTerrain(const QString& key) const;
    [[nodiscard]] bool tryPlaceTerrainDraft(const QString& id, const QJsonObject& placement);
    void applyTerrainInteraction();
    /// Cook the ready terrain view for Show cooked pages, update the panel summary and the page-border overlay.
    void updateTerrainCookedPages();
    /// Confirm the offered change that resolves a conflict of the draft's guides or water, then edit the draft.
    void repairTerrainDraft();
    /// Report what the ready view changed and give the guide tools its ground.
    void updateTerrainLandforms();
    /// Draw the draft's landform guides, the gesture in progress and the inspected section over the ready terrain.
    void showTerrainLandforms();
    /// Cut the section at the inspected point again from the ready terrain.
    void inspectTerrainLandforms(foundation::math::Vector3 positionMesh);
    /// Solve the ready terrain's planned routes on a worker and show them in the panel and the viewport.
    void updateTerrainRoutes();
    /// Replace the draft's open junctions and routes with a proposal computed on a worker.
    void proposeTerrainRoutes();
    /// Show a finished route job, or drop it when the draft moved on.
    void finishTerrainRoutes(TerrainRouteJob&& job);
    QString mTerrainPython;
    WorldTerrainPanel* mTerrainPanelOrNull = nullptr;
    WorldVoxelPanel* mVoxelPanelOrNull = nullptr;
    [[nodiscard]] bool hasCurrentVoxelAsset() const;
    [[nodiscard]] bool moveWorldHistory(foundation::usize cursor);
    void importVoxelSource(const QString& source);
    /// Before the open World is written: take back what this editor's own interrupted save left on disk.
    /// @return False, with the reason in the status line, while a save record still blocks the World.
    [[nodiscard]] bool settleOwnInterruptedSave();
    /// Before `path` is opened or created: ask what to do with a save that stopped before completing.
    /// @param outNote What was done, for the status line; unchanged when there was nothing to settle.
    /// @return False when the user cancelled or a file could not be written, which this reports.
    [[nodiscard]] bool settleInterruptedSave(const QString& path, QString& outNote);
    [[nodiscard]] bool keepBothVersions(const QString& path,
                                        const InterruptedWorldSave& save,
                                        const QString& worldCopy,
                                        const QString& gridCopy,
                                        QString& outFailedName);
    enum class GridConflict : foundation::uint8
    {
        /// The grid is unedited or its file still holds the revision this editor opened.
        None,
        /// The user moved the entity to a private copy, so the World changed.
        Copied,
        /// The user cancelled or the copy failed, which this reports.
        Unresolved,
    };
    /// Offer a private copy when another writer changed the edited grid's file.
    [[nodiscard]] GridConflict resolveGridConflict();
    /// Keep the voxel panel on the asset its entity uses after undo or redo of a private copy.
    void followVoxelAsset();
    void refreshVoxelSharing();
    /// Write the open cells to a new asset and name it in the World as one undoable edit.
    [[nodiscard]] bool makePrivateVoxelCopy();
    SaveFileWriter* mSaveWriter;
    /// How the open World file compares with the revision this editor accepted (world_external_change.cpp).
    enum class DiskState : foundation::uint8
    {
        /// The accepted revision, or this editor's own save.
        Current,
        /// Another editor is still writing the World and its grid.
        Writing,
        /// A valid later revision of this World.
        Changed,
        /// There is no file.
        Missing,
        /// The file was read but is not a valid World under the open schema.
        Invalid,
        /// The file or the project schema cannot be read.
        Unusable,
        /// A valid World with another document identity or version.
        Replaced,
        /// Only Open can take the file: the project schema changed or a World and grid save is unfinished.
        NeedsReopen,
    };
    struct DiskRevision final
    {
        DiskState State = DiskState::Current;
        QByteArray Bytes;

        [[nodiscard]] bool operator==(const DiskRevision&) const = default;
    };
    struct DiskInspection final
    {
        DiskRevision Revision;
        /// The file's World for Changed and Replaced.
        WorldDocument Candidate;
        /// One sentence naming what stops the file from being used.
        QString Problem;
    };
    void initializeExternalChange(QVBoxLayout& inoutLayout);
    /// Watch the open World and its grids, and forget a notice about another document.
    void watchOpenWorld();
    [[nodiscard]] bool canReplaceOpenWorld() const;
    [[nodiscard]] bool hasUnsavedWork() const;
    [[nodiscard]] DiskInspection inspectDiskRevision() const;
    void presentDiskRevision(const DiskInspection& inspection);
    /// Replace the document with a Changed revision as one undoable edit that is already saved.
    void acceptDiskRevision(const DiskInspection& inspection);
    void keepOpenWorld();
    void reloadFromDisk();
    /// Name what a reload replaces or discards and ask. True when there is nothing to lose.
    [[nodiscard]] bool confirmReload();
    /// Whether the viewport shows a grid other than the open one whose file has changed since it was read.
    [[nodiscard]] bool hasStalePreviewGrid();
    /// Bring the open voxel grid to its file's revision, dropping its unsaved cells, or close it.
    /// @return Why it was closed; empty when it stays open.
    [[nodiscard]] QString reloadVoxelSession();
    /// Show new cells of a grid whose file changed while the World file did not.
    void refreshChangedGrids();
    WorldFileWatch* mWorldFileWatch;
    WorldExternalChangeNotice* mExternalChangeNotice;
    /// The revision the notice describes; Current while it is hidden.
    DiskRevision mNoticedRevision;
    /// The author kept the open World after its file disappeared, so Save creates the file again.
    bool mIsMissingFileKept = false;
    bool mIsWatchingWorld = false;
    QString mWatchedWorld;
    foundation::uint64 mWatchedGeneration = 0;
    foundation::uint64 mWatchedRevision = 0;
    /// A save by this workspace stopped with its record left beside Path_.
    bool mHasInterruptedSave = false;
    void initializeVoxelAuthoring();
    void showVoxelAuthoring(const QString& key);
    void syncVoxelPanelToPreview();
    void restoreVoxelPreview();
    /// The World Map beside the viewport and its header toggle; created by initializeWorldMap.
    WorldMapPanel* mMapPanelOrNull = nullptr;
    QToolButton* mMapToggleOrNull = nullptr;
    QString mSelectedMapArea;
    /// CollectWorldMapSceneFootprints of the presented scene, refreshed when that scene's storage changes.
    QHash<QString, QRectF> mMapSceneFootprints;
    const void* mMapSceneStorageOrNull = nullptr;
    qsizetype mMapSceneObjectCount = -1;
    /// Refresh the light list from the World and the presented scene.
    void renderLights();
    /// Show the Scatter tab for a World-demo World and give it the open room and its sibling rooms.
    void renderScatter();
    /// Apply a light switch, Solo or Enable All from the light list as one undo step.
    void applyLightChange(const WorldLightChange& change, const QString& message);
    /// Commit the Environment tool's climate (undefined removes it) as one undoable edit; a refusal stays in the
    /// Environment tab with its repair.
    void applyClimateChange(const QJsonValue& climate);
    /// Ask to remove a starting weather that the climate being applied does not fit.
    [[nodiscard]] bool confirmWeatherStartRemoval();
    /// Whether the World can take an edit from the Compare tab now; otherwise the tab says why.
    [[nodiscard]] bool canEditEnvironment();
    /// Report an edit from the Compare tab: the refusal in the tab, or the refreshed World.
    void finishEnvironmentEdit(bool isAccepted, const QString& error, const QString& message);
    /// Read the request's terrain from the World draft and generate the Environment tool's draft climate.
    void generateClimate(const WorldClimateRequest& request);
    void editAmbience();
    void editAmbienceZones();
    /// Cook the open World's applied edits into cells and offer the repair for groups that are too large.
    void cookWorldCells();
    /// Save the Scatter tab's open-room record into the World as one undoable edit; a refusal is shown in the tab,
    /// which then resynchronises from the unchanged World.
    void applyScatterRecord(const QString& message);
    /// Draw the Environment draft's domain and regions in both viewports while the Environment tab is shown.
    void updateClimateOverlay();
    /// Show the properties of a light selected in the light list: select its first World entity, or, for a light
    /// without one, clear the entity selection so the inspector shows the light's own values.
    void selectLight(const WorldLightRow& row);
    /// Append the read-only Light group of the light list's selected light, which has no World entity.
    void addLightGroup(const WorldLightRow& row);
    /// Append the read-only Material group of the selected scene instance, read from the
    /// presented viewport scene; a placeholder until that scene has loaded.
    void addMaterialGroup();
    void
    addImportedRenderableRows(InspectorSection& inoutSection, QFormLayout& inoutRows, const WorldRenderable& meshSlot);
    void addSubstituteLight(bool isSpot);
    void linkSubstituteLights();
    void addSubstituteLightActions(QFormLayout& inoutRows);
    void addMaterialRepair(QFormLayout& inoutRows);
    /// Explain a slot whose material the World created from an unsupported import, and offer to edit it.
    void addCreatedMaterial(QFormLayout& inoutRows);
    /// Open the creation dialog for an imported material: a new draft from its imported values, or its existing
    /// created material. When preferredModel names a model (for example coated_diffuse) and the source has no created
    /// material yet, the new draft starts in that model. Applying it replaces the material for every slot that
    /// resolves to it in one edit.
    void createImportedMaterial(const QString& source, const QString& preferredModel = QString());
    /// Offer Make Coated Diffuse and Make Coated Conductor on an ordinary resolved slot: create and assign an ordered
    /// dielectric coat over a diffuse substrate (its base colour), or metallic paint (the coat over a conductor of
    /// its base colour), through the material-definition path that a coating instance then edits.
    void addMaterialModelControls(QFormLayout& inoutRows,
                                  const resources::SceneMaterial* materialOrNull,
                                  const QJsonObject& placement);
    /// Offer component in the Add Component menu.
    void addComponentChoice(const QString& label, const QString& component);
    /// Give a long Add Component menu its search field, once every choice is in.
    void finishComponentMenu();
    /// Fill a component section's "⋯" menu: Reset to Defaults, Copy Values and, unless the project requires the
    /// component, Remove Component.
    void addComponentActions(InspectorSection& inoutSection, const QJsonObject& component);
    /// A field's value as text, for telling whether it changed since the inspector was built.
    [[nodiscard]] static QString readFieldState(const QWidget& field);
    void recordAppliedFields();
    void addPropertyEditor();
    [[nodiscard]] foundation::int32 countUnappliedFields() const;
    /// Show the Apply and Reset footer, with how many fields changed, only while there are unapplied edits.
    void updateCommitFooter();
    void addProjectBrdfControls(QFormLayout& inoutRows,
                                const resources::SceneMaterial* materialOrNull,
                                const QJsonObject& placement);
    void assignProjectBrdf(const QString& material);
    /// Offer Make Hair Card on an ordinary slot, or the strand controls, mask cutoff and Use Inherited Material on a
    /// hair-card slot, with an inline message for a rejected strand edit.
    void addHairCardControls(QFormLayout& inoutRows,
                             const resources::SceneMaterial* materialOrNull,
                             const QJsonObject& placement);
    /// Give the selected slot a default hair card (isAssigned) or restore its inherited material, as one undoable
    /// edit. Replacing a slot coating asks first.
    void assignHairCard(bool isAssigned);
    /// Read the hair-card fields into inoutScene's "hair_card" object when any of them changed.
    [[nodiscard]] bool readHairCardFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull);
    /// Show error beside the hair-card controls when invalidOrNull is one of their fields; clear it otherwise.
    void showHairCardError(const QWidget* invalidOrNull, const QString& error);
    /// Offer Make Skin on an ordinary slot, or the scattering-distance fields and Use Inherited Material on a skin
    /// slot, with an inline message for a rejected distance.
    void addSkinControls(QFormLayout& inoutRows,
                         const resources::SceneMaterial* materialOrNull,
                         const QJsonObject& placement);
    /// Make the selected slot skin (isAssigned) or restore its inherited material, as one undoable edit. Replacing a
    /// slot coating asks first.
    void assignSkin(bool isAssigned);
    /// Read the skin fields, in millimetres, into inoutScene's "skin" object when any of them changed.
    [[nodiscard]] bool readSkinFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull);
    /// Show error beside the skin controls when invalidOrNull is one of their fields; clear it otherwise.
    void showSkinError(const QWidget* invalidOrNull, const QString& error);
    void addEyeControls(QFormLayout& inoutRows,
                        const resources::SceneMaterial* materialOrNull,
                        const QJsonObject& placement);
    void assignEye(bool isAssigned);
    [[nodiscard]] bool readEyeFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull);
    void showEyeError(const QWidget* invalidOrNull, const QString& error);
    [[nodiscard]] bool readProjectBrdfRoughness(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull);
    void mapImportedMaterial(const QString& source, const QString& replacement, const QString& label);
    void bindViewportInteraction();
    void frameEntity(const QString& id);
    void populateTransformParents(QMenu& inoutMenu);
    void showEntityMenu(const QPoint& positionGlobal, const QString& entityId);
    /// Hide or show entities as one undo step (SetWorldEntitiesVisible) and say what changed in the status line.
    /// Refused while inspector edits are pending.
    bool setEntitiesVisible(const QStringList& keys, bool isVisible);
    /// Hide or show one entity from its eye in the entity list; a row hidden by its parent names that parent.
    void toggleEntityVisibility(const QString& key);
    /// Name the Hide/Show command for the selection and enable it when every selected entity has a mesh.
    void updateEntityVisibilityAction();
    /// The World's Renderable binding from the shown preview (RenderScene::RenderableBinding).
    [[nodiscard]] QJsonObject getRenderableBinding();
    void updateViewportInteraction();
    void bindStripPanel(WorldStripPanel& inoutPanel);
    void refreshStripGuides();
    void commitStrip(const QString& id, const QJsonObject& screen, foundation::int32 selected);
    QPointer<WorldStripPanel> mStripPanelOrNull;
    void bindHumanPanel(WorldHumanPanel& inoutPanel);
    /// Apply a choice of the Generated Human panel as one undo step.
    void commitHuman(const QString& id, const QJsonObject& human);
    /// Show why the viewport could not cook the selected human beside its choices; empty clears it.
    void showHumanCookError(const QString& error);
    /// Show why a choice was not applied, wherever it was made.
    void showHumanError(const QString& error);
    /// Open the pictures of the selected human's hair styles, or bring them to the front.
    void openHumanPicker();
    /// Close the pictures unless they belong to the only selected entity, which is still a Generated Human.
    void closeStaleHumanPicker();
    QPointer<WorldHumanPanel> mHumanPanelOrNull;
    QPointer<WorldHumanPicker> mHumanPickerOrNull;
    StripSelection mStripSelection;
    QString mStripEntity;
    void initializeSequenceTimeline(QLayout& inoutFiles, QVBoxLayout& inoutHeader);
    void refreshSequenceTimeline(bool canEdit);
    void exploreFirstPerson();
    void commitViewportPlacement(const QString& id, const QJsonObject& placement);
    /// Undo history name for a viewport placement, from the active gizmo tool ("Move Entity", ...).
    [[nodiscard]] const char* getPlacementEditName() const;
    /// Undo name of the placement commitViewportPlacement is applying for another surface, such as the World Map;
    /// null names it after the viewport's gizmo tool.
    const char* mPlacementEditNameOrNull = nullptr;
    [[nodiscard]] QJsonObject findEditableProbeVolume(const QString& id) const;
    void commitProbeVolumeEdit(const QJsonObject& entity, const QJsonObject& components);
    void commitProbeSpacing(const QString& id, foundation::float64 spacingMetres);
    void commitProbeFace(const QString& id, foundation::int32 axis, foundation::uint32 count, bool isMinimumFace);
    void commitProbeSize(const QString& id, foundation::int32 axis, foundation::float64 sizeMetres, bool isMinimumFace);
    /// Offer to raise the selected volume's spacing so the probe limit reaches every edge, then apply it.
    void coverProbeVolume(foundation::float64 spacingMetres);
    /// Show the Absorbing Medium's attenuation distances and transmittance across the box as its fields are
    /// typed, and how to view the medium (an RT1 reference capture with the CPU oracle or GPU compute).
    void configureAbsorbingMediumFields(QWidget& inoutGroup, QFormLayout& inoutRows, const QString& cid);
    /// Show the GI Probe Volume's layout-dependent rows: counts for the counts layout, the derived grid and a
    /// spacing repair for the volume layout.
    void addProbeBakeStatus(QFormLayout& inoutRows, const QCheckBox& enabled);
    [[nodiscard]] bool isPresentingAppliedWorld() const;
    [[nodiscard]] QString describeProbeViewportUse();
    void configureProbeVolumeFields(QWidget& inoutGroup,
                                    QFormLayout& inoutRows,
                                    const QString& cid,
                                    const QJsonObject& components);
    /// A leading space and the coverage sentence when the probe limit leaves part of the volume unsampled.
    [[nodiscard]] QString describeProbeCoverage(const QJsonObject& components) const;
    /// Store the scene viewport's current perspective view as the level start view (one undo step).
    void saveStartView();
    /// Show the World's camera in the Camera tab.
    void renderCamera();
    /// Store the Camera tab's settings as one undo step, or explain the refusal there.
    void applyCameraSettings(const gameplay::camera::PhysicalCameraSettings& settings, const QString& message);
    /// Start the viewport gesture that focuses the World's camera on a clicked surface.
    void beginFocusPick();
    void finishFocusPick(foundation::float32 focusDistance, const QString& error);
    void Changed(const QString& message = {});
    /// Build the World Map panel in the splitter and its toggle in the header row.
    void initializeWorldMap(QSplitter& inoutSplitter, FlowLayout& inoutHeader);
    /// The map's visibility, extent, hidden layers and selected area for the editor session.
    [[nodiscard]] QJsonObject getMapSession() const;
    /// Restore getMapSession's state; unknown layers, invalid extents and areas no longer in the World are ignored.
    void restoreMapSession(const QJsonObject& state);
    /// Give the map the current features, areas, revision, selection and edit permission, and the 3D viewports the
    /// area outlines.
    void updateWorldMap();
    /// Show a map action's outcome in the map's status line and the window's status bar.
    void reportMapAction(const QString& message, bool isFailure);
    /// Whether the map may request edits now; outError says why not.
    [[nodiscard]] bool canEditFromMap(QString& outError) const;
    /// Commit a new map area list as one undoable edit; false reports the reason.
    [[nodiscard]] bool
    commitMapAreas(const QList<WorldMapArea>& areas, const char* commandName, const QString& message);
    void markInspectorPending();
    void markInspectorPendingWithoutPreview();
    void setInspectorPending(bool shouldPreview);
    /// Preview the colours this swatch's picker reports as pending inspector edits, and undo them when it reverts.
    void connectColourSwatch(ColourSwatch& inoutSwatch);
    /// A colour picker closed without a change: preview the fields as they were, pending only if they were before.
    void revertPickedColour();
    /// Offer Create Render Variable on a scalar field of the schema.
    void addRenderVariableMenu(QWidget& inoutField, const QString& component, const QString& property);
    void requestRenderVariable(const QString& component, const QString& property);
    /// Send the World draft to the project graph's variables and events.
    void connectRenderVariables(RendererWorkspace& inoutWorkspace);
    void PreviewDraft();
    [[nodiscard]] bool readDraft(WorldDocument& inoutDocument,
                                 QString& outError,
                                 QWidget*& outInvalidOrNull,
                                 bool shouldReadMaterial = true,
                                 bool* outHasInheritedEarthObserverOrNull = nullptr);
    [[nodiscard]] bool readCoatingFields(QJsonObject& inoutScene, QString& outError, QWidget*& outInvalidOrNull);
    /// Add a renderable coverage's mode row and one field per component of each authored per-draw value: the default
    /// World's built-in field, or a project schema's coverage-type property.
    void addCoverageRows(const QString& component,
                         const QString& property,
                         const QJsonValue& authored,
                         QWidget& inoutGroup,
                         QFormLayout& inoutRows);
    /// Write a coverage's rows back into its component values, leaving an untouched absent coverage absent.
    [[nodiscard]] bool readCoverageRows(const QString& component,
                                        const QString& property,
                                        QJsonObject& inoutValues,
                                        QString& outError,
                                        QWidget*& outInvalidOrNull);
    [[nodiscard]] bool openMaterialDocument(const QString& entityId, QString& outError);
    [[nodiscard]] bool setSlotCoating(const QString& entityId, const QJsonObject& coating, QString& outError);
    void restoreInheritedCoating();
    void applySharedCoating();
    /// Open the colour picker on the fields the preview binding maps to an entity's tint, with a live World preview.
    void PickTint(const QString& id, const QJsonObject& binding);
    void Snapshot();
    /// Create sun as one undoable edit and select it; the status gives the reason when the World cannot be edited.
    [[nodiscard]] bool addSun(const WorldSunPlacement& sun);
    [[nodiscard]] QByteArray RecoveryHeader() const;
    /// Write, or remove when the World is saved, the recovery snapshot of the applied edits.
    void updateRecovery();
    /// Record which viewport renderer the World shows and emit RenderPreviewChanged on change.
    void updateShownRenderPreview(bool isSceneShown);
    RenderPreview* mShownRenderPreviewOrNull = nullptr;
    /// Entity inspector column; TakePropertiesPanel moves it into a shell tool window.
    QWidget* mPropertiesPanel;
    /// File, import and render controls above the viewport; SetChromeVisible hides it.
    QWidget* mHeader;
    QWidget* mOpenProblem;
    QLabel* mOpenProblemText;
    QPushButton* mRetryOpen;
    QString mFailedOpenPath;
    /// Entity hierarchy column of the splitter; SetChromeVisible hides it.
    QWidget* mHierarchy;
    /// The "+" Add World Preset button beside the entity search; hidden for project schemas.
    QToolButton* mAddObjectButton;
    /// Light switches under the entity list, in the hierarchy column.
    WorldLightsPanel* mLightsPanel;
    QTabWidget* mWorldLists;
    /// Vertical divider between the entity list and the Lights / Materials tabs.
    QSplitter* mHierarchySectionsOrNull = nullptr;
    /// True once the user has dragged that divider; automatic sizing then leaves it alone.
    bool mHasUserMovedHierarchySections = false;
    /// Size the entity list to its rows and give leftover height to Lights / Materials.
    void updateHierarchySectionSizes();
    /// Height the entity section needs for its search row and visible rows.
    [[nodiscard]] foundation::int32 entitySectionContentHeight() const;
    /// Height the current Lights / Materials / Environment tab wants, tab bar included: Lights and Materials fit
    /// their rows and share the taller of the two, the other tabs keep a fixed minimum.
    [[nodiscard]] foundation::int32 worldListsPreferredHeight() const;
    WorldMaterialsPanel* mMaterialsPanel;
    WorldCameraPanel* mCameraPanel;
    WorldEnvironmentPanel* mEnvironmentPanel;
    WorldEnvironmentComparisonPanel* mComparisonPanel;
    /// The World Demo sample's Scatter tab; nullptr when the Editor was built without the sample.
    WorldDemoScatterTab* mScatterTabOrNull = nullptr;
    QPointer<WorldMaterialDocument> mMaterialDocumentOrNull;
    /// Splitter sizes captured when the chrome was hidden, restored when it is shown.
    QByteArray mSplitterStateBeforeChromeHidden;
    bool mIsChromeVisible = true;
    WorldDocument Document_;
    foundation::identity::EntropySource mEntropy = platform::GetSystemEntropySource();
    QPushButton* PlayButton_ = nullptr;
    QPushButton* mExploreFirstPersonButton;
    /// The open World's project-relative path when it is a saved built-in World inside the project.
    [[nodiscard]] bool getSavedBuiltInPlayWorld(QString& outWorld, QString& outError) const;
    void showPlayUnavailable(const QString& reason);
    void hidePlayUnavailable();
    QComboBox* mPlayModeBox;
    QLabel* mPlayUnavailableLabel;
    QPushButton* mPlayElsewhereButton;
    RenderPanel* Render_ = nullptr;
    LevelWorkspace* Scene_ = nullptr;
    QWidget* Viewport_ = nullptr;
    QWidget* BoundViewport_ = nullptr;
    QSplitter* Split_ = nullptr;
    QTimer DraftTimer_;
    bool DraftPreview_ = false;
    /// Apply was clicked while the draft preview assembled; it runs when that preview finishes.
    bool mIsApplyQueued = false;
    /// The inspector already had unapplied fields when a colour picker opened.
    bool mWasPendingBeforePick = false;
    /// The Apply button: apply now, or once a running draft preview finishes.
    void requestApply();
    QPushButton* Import_ = nullptr;
    QPushButton* CancelScene_ = nullptr;
    /// Dry-run preview of a pending import, with confirm and discard actions.
    QPlainTextEdit* ImportPreview_ = nullptr;
    QPushButton* mChooseImportEnvironmentOrNull = nullptr;
    QPushButton* mClearImportEnvironmentOrNull = nullptr;
    QPushButton* ConfirmImport_ = nullptr;
    QPushButton* DiscardImport_ = nullptr;
    QString PreviewedSource_;
    /// Import id the preview panel reimports; empty for a new import.
    QString mReimportId;
    /// Fill the World menu's Reimport scene submenu with one action per import of the World's scene.
    void populateReimportMenu(QMenu& inoutMenu);
    /// The preview panel's first line during a reimport: which import, and where its options came from.
    [[nodiscard]] QString describeReimportNotice() const;
    /// Block a reimport whose stored environment is missing: name the file and offer the two repairs.
    void showMissingImportOption(const QString& importId, const QString& source, const QString& environment);
    /// Stored import reports of the World's scene.
    QPlainTextEdit* ImportReport_ = nullptr;
    QToolButton* mImportReportToggleOrNull = nullptr;
    void ShowImportPreview(bool isAccepted);
    void ShowImportReports();
    /// Import source into the World; isPreviewed requires it to match the approved preview.
    [[nodiscard]] bool StartSceneImport(const QString& source, bool isPreviewed);
    /// Drop the previewed import and the report panel when the live World is replaced.
    void ClearImportState();
    bool Importing_ = false;
    bool SavePending_ = false;
    bool SaveValidated_ = false;
    // A nonzero generation identifies the open World whose save may launch Play.
    foundation::uint64 mPlaySaveGeneration = 0;
    PlayMode mPlaySaveMode = PlayMode::SeparateWindow;
    QJsonObject ValidatedScene_;
    QByteArray ValidatedWorld_;
    /// RefreshScene needs a full assembly that waits for the background placement cook to drain.
    bool mIsSceneRefreshDeferred = false;
    /// ResumePreview was asked while the scene was busy; the scene's next finished operation resumes the viewport.
    bool mIsPreviewResumePending = false;
    /// Encoded World and document generation of the latest placement LevelWorkspace published.
    QByteArray mPlacementWorld;
    foundation::uint64 mPlacementDocumentGeneration = 0;
    QString SceneError_;
    QString mConversionSource;
    bool mShouldDiscardOnConversion = false;
    QByteArray ConversionSchema_;
    foundation::uint64 SceneGeneration_ = 0;

    WorldSequenceTimeline* mSequenceTimelineOrNull = nullptr;
    QPushButton* mSequencerToggleOrNull = nullptr;
    QString Root_;
    QString Path_;
    WorldPropertyEditor* mPropertyEditorOrNull = nullptr;
    /// While RenderInspector builds one entity's rows: the Metadata section's form, which takes identifier rows.
    QFormLayout* mMetadataRowsOrNull = nullptr;
    WorldLightFlickerEditor* mLightFlickerEditorOrNull = nullptr;
    /// The Rendering workspace is connected and can declare variables.
    bool mCanCreateRenderVariables = false;
    /// World with the unapplied field edits that the viewport draws. Empty when it draws the applied World.
    QJsonObject mDrawnDraft;
    QString Selected_;
    /// Route last walked in the Ambience Zones dialog.
    QString mAmbienceRoute;
    WorldSwitchInspector mSwitchInspector;
    QString mSwitchPickOwner;
    void addSwitchInspector(QFormLayout& inoutRows, QComboBox& inoutTarget);
    void refreshSwitchTrace();
    [[nodiscard]] bool pickSwitchLight(const QString& target);
    void setSwitchLightPickOwner(const QString& entity);
    QStringList mSelectedEntities;
    QByteArray Disk_;
#if defined(Q_OS_WASM)
    // A folder-backed rename can update MEMFS before its disk write fails.
    QByteArray mUnpublishedBrowserSave;
#endif
    QByteArray SchemaDisk_;
    foundation::uint64 Epoch_ = ~foundation::uint64{0};
    foundation::uint64 DocumentGeneration_ = 0;
    bool Pending_ = false;
    bool Unsaved_ = false;
    bool Rendering_ = false;
    bool RecoveryFailed_ = false;
    QMap<QString, QWidget*> Fields_;
    QTreeWidget* mEntities;
    WorldEntitySearch* mEntitySearch;
    QLabel* Status_;
    QLabel* PathLabel_;
    QLineEdit* Name_ = nullptr;
    QPushButton* Attach_;
    QMenu* mComponentMenu;
    QWidget* mAttachRow;
    QWidget* mCommitFooter;
    QLabel* mPendingSummary;
    InspectorLabelColumn* mLabelColumn;
    /// Each inspector field's value when the inspector was built, by field key.
    QHash<QString, QString> mAppliedFields;
    QMenu* mEntityMenu;
    QAction* mAddEntity;
    QAction* mDuplicateEntities;
    /// Hide or Show for the selected entities; its data is the visibility it applies.
    QAction* mToggleEntityVisibility;
    QAction* mDeleteEntities;
    /// Frames the one selected entity in the viewport (F in the entity list, or a double-click on its row).
    QAction* mFrameSelectedEntity;
    QAction* mShowRenderParticipation;
    /// Moves focus to the selected entity's name in the inspector (F2 in the entity list).
    QAction* mRenameEntity;
    QPushButton* Apply_;
    QPushButton* Reset_;
    QPushButton* Recovery_;
    QVBoxLayout* Inspector_;
};
} // namespace ludus::editor
