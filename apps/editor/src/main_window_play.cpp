// MainWindow project Play: the Play action of a project without a custom GameHost game starts the
// project's saved Starting World with the built-in first-person player, and Set Up Play makes that
// choice the first time. The saved choice is owned by play_start; Set Up Play by PlaySetupDialog;
// the launch itself reuses the supervised PlayWorld job that Play This World already uses.
// See docs/architecture/playable-world-workflow.md#set-up-play-for-a-project.

#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/graph_bindings.h"
#include "internal/graph_bindings_document.h"
#include "internal/graphics_capture_panel.h"
#include "internal/main_window.h"

#include "internal/play_progress.h"
#include "internal/play_setup_dialog.h"
#include "internal/play_spawn_footing.h"
#include "internal/play_start.h"
#include "internal/playable_world.h"
#include "internal/profiling_panel.h"
#include "internal/render_scene.h"
#include "internal/setup_guidance.h"
#include "internal/tool_process.h"
#include "internal/world_ambience_zones.h"
#include "internal/world_celestial_light.h"
#include "internal/world_climate.h"
#include "internal/world_document.h"
#include "internal/world_play_behavior.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <ludus/gameplay/traversal/walking_controller.h>
#include <ludus/physics/collision/triangle_mesh.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>

#include <new>

#if !defined(Q_OS_WASM)
#    include <QFutureWatcher>
#    include <QtConcurrent/QtConcurrentRun>
#endif

namespace ludus::editor
{
namespace
{
/// How often project Play checks on a World it waits for: a viewport starting or a deferred save writing.
constexpr int PLAY_WAIT_POLL_MILLISECONDS = 100;
/// How long project Play waits for that viewport before asking it to host the game anyway. A viewport that is
/// still not running then refuses with its reason and the Play in a separate window offer.
constexpr foundation::int64 PLAY_VIEWPORT_WAIT_MILLISECONDS = 30'000;

/// The project folder with links in its own path resolved, as the World workspace compares paths it opens.
QString GetProjectRoot(const EditorController& controller)
{
    const QString root = QFileInfo(controller.State().DescriptorPath).absolutePath();
    const QString canonical = QFileInfo(root).canonicalFilePath();
    return canonical.isEmpty() == true ? root : canonical;
}

bool IsSameFile(const QString& first, const QString& second)
{
    const QString canonical = QFileInfo(first).canonicalFilePath();
    return canonical.isEmpty() == false && canonical == QFileInfo(second).canonicalFilePath();
}

QString GetWorldName(const QString& relativeWorld)
{
    QString name = QFileInfo(relativeWorld).fileName();
    name.chop(QStringLiteral(".world.json").size());
    return name.isEmpty() == true ? relativeWorld : name;
}

bool CreatePlaySnapshotDirectory(foundation::UniquePtr<QTemporaryDir>& outDirectory, QString& outError)
{
    foundation::UniquePtr<QTemporaryDir> directory;
    directory.Reset(new (std::nothrow)
                        QTemporaryDir(QDir::temp().filePath(QStringLiteral("ludus-play-snapshot-XXXXXX"))));
    if (directory.Get() == nullptr || directory->isValid() == false)
    {
        outError = QStringLiteral("Could not create temporary Play snapshot storage. Free disk space and try again.");
        return false;
    }
    outDirectory = foundation::Move(directory);
    outError.clear();
    return true;
}

bool WriteDraftSnapshotFile(const QString& path, const QByteArray& bytes, QString& outError)
{
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) == false || file.write(bytes) != bytes.size() || file.commit() == false)
    {
        outError = QStringLiteral("Could not write the applied World draft for Play. %1").arg(file.errorString());
        return false;
    }
    outError.clear();
    return true;
}

/// The entity's display name, or its key when it has none.
QString GetEntityName(const WorldDocument& world, const QString& entity)
{
    const QString name = world.Entity(entity).value(QStringLiteral("name")).toString();
    return name.isEmpty() == true ? entity : name;
}

/// Why Static Collider surfaces cannot be prepared for Play, with the fix.
QString DescribeCollisionProblem(gameplay::traversal::WalkingController::StartStatus status)
{
    using StartStatus = gameplay::traversal::WalkingController::StartStatus;
    constexpr foundation::float64 METRES_PER_KILOMETRE = 1000;
    const foundation::float64 rangeKilometres =
        static_cast<foundation::float64>(physics::collision::MAX_COORDINATE_METERS) / METRES_PER_KILOMETRE;
    switch (status)
    {
        case StartStatus::GeometryTooLarge:
            return QStringLiteral("The Static Collider surfaces have more than %1 triangles. Remove Static Collider "
                                  "from surfaces the player never touches.")
                .arg(QLocale().toString(physics::collision::MAX_TRIANGLE_MESH_TRIANGLES));
        case StartStatus::GeometryOutOfRange:
            return QStringLiteral("Static Collider geometry must lie within %1 km of the World origin. Move distant "
                                  "collider entities closer or remove their Static Collider.")
                .arg(rangeKilometres);
        case StartStatus::SpawnOutOfRange:
            return QStringLiteral("Move the First Person Player within %1 km of the World origin.")
                .arg(rangeKilometres);
        case StartStatus::InvalidDimensions:
            return QStringLiteral("Set valid standing and crouched player dimensions before playing.");
        case StartStatus::InvalidJumpSettings:
            return QStringLiteral("Set a jump takeoff speed from 0 to %1 m/s and a ledge grace from 0 to %2 s "
                                  "before playing.")
                .arg(gameplay::traversal::WalkingJumpSettings::MAX_TAKEOFF_SPEED_METRES_PER_SECOND)
                .arg(gameplay::traversal::WalkingJumpSettings::MAX_LEDGE_GRACE_SECONDS);
        case StartStatus::Ready:
        case StartStatus::NoGeometry:
        case StartStatus::GeometryUnavailable:
        case StartStatus::SpawnObstructed:
        case StartStatus::BodyObstructed:
            break;
    }
    return QStringLiteral("The World's collision geometry cannot be prepared. Remove Static Collider from unneeded "
                          "surfaces or reimport invalid geometry.");
}

QString DescribeSpawnFootingProblem(const QString& worldName, const QString& spawnName, const SpawnFooting& footing)
{
    switch (footing.Problem)
    {
        case SpawnFootingProblem::Obstructed:
            return QStringLiteral("%1 overlaps a Static Collider surface in %2, so the player would start stuck "
                                  "inside it.")
                .arg(spawnName, worldName);
        case SpawnFootingProblem::NoFloor:
            return QStringLiteral("Nothing the player can stand on lies below %1 in %2, so the player would fall.")
                .arg(spawnName, worldName);
        case SpawnFootingProblem::NoColliders:
            return QStringLiteral("No entity in %1 has Static Collider, so nothing holds the player up at %2.")
                .arg(worldName, spawnName);
        case SpawnFootingProblem::CollisionUnavailable:
            return DescribeCollisionProblem(footing.Collision);
        case SpawnFootingProblem::None:
            return {};
    }
    return {};
}
} // namespace

bool MainWindow::hasCustomGamePlay() const
{
    return Controller_->State().Document == DocumentState::ProjectLoaded &&
           QFileInfo::exists(QDir(GetProjectRoot(*Controller_)).filePath(QStringLiteral("ludus.play.json"))) == true;
}

bool MainWindow::canPlayBuiltInWorld() const
{
#if defined(Q_OS_MACOS)
    return Controller_->State().Document == DocumentState::ProjectLoaded && Controller_->CanPlayWorld() == true;
#else
    return false;
#endif
}

void MainWindow::playProject()
{
    if (canPlayBuiltInWorld() == false)
    {
        StatusLabel_->setText(QStringLiteral("Finish the active job and save Project settings before Play. The "
                                             "built-in first-person player runs on macOS."));
        return;
    }
    PlayStartSettings settings;
    QString problem;
    if (ReadPlayStartSettings(GetProjectRoot(*Controller_), settings, problem) == PlayStartReadStatus::Ok &&
        playFromStart(settings, problem) == true)
    {
        return;
    }
    runPlaySetup(true, problem);
}

void MainWindow::runPlaySetup(bool shouldPlay, const QString& notice)
{
    if (Controller_->State().Document != DocumentState::ProjectLoaded)
    {
        return;
    }
    const QString root = GetProjectRoot(*Controller_);
    PlayStartSettings saved;
    QString readError;
    QString unsupportedRenderer;
    const PlayStartReadStatus status = ReadPlayStartSettings(root, saved, readError, &unsupportedRenderer);
    const bool isRendererUnsupported = status == PlayStartReadStatus::UnsupportedRenderer;
    QString openWorld;
    if (World_->Document().Loaded() == true && World_->Path().isEmpty() == false)
    {
        const QString relative = QDir(root).relativeFilePath(World_->Path());
        openWorld = IsValidPlayStartWorld(relative) == true ? relative : QString();
    }
    const PlaySetupContext context
    {
        .Root = root,
        .OpenWorld = openWorld,
        .SelectedEntity = World_->GetSelectedEntity(),
        .IsOpenWorldDirty = World_->Dirty(),
    };
    PlaySetupDialog dialog(
        context,
        status == PlayStartReadStatus::Ok || isRendererUnsupported == true ? saved : PlayStartSettings{},
        shouldPlay == true ? PlaySetupDialog::Purpose::SetUpAndPlay : PlaySetupDialog::Purpose::Settings,
        this);
    if (isRendererUnsupported == true)
    {
        // The dialog keeps the saved World and spawn and offers Use Raster for Play beside the Renderer.
        dialog.RequireRendererRepair(unsupportedRenderer, readError);
        dialog.SetNotice(notice == readError ? QString() : notice);
    }
    else
    {
        dialog.SetNotice(notice.isEmpty() == false ? notice : readError);
    }
    connect(&dialog, &PlaySetupDialog::ShowSpawnRequested, this, [this](const QString& world, const QString& spawn) {
        if (openProjectWorld(world) == true && World_->SelectEntity(spawn) == false)
        {
            StatusLabel_->setText(
                QStringLiteral("The open World has no entity %1; save the World and retry.").arg(spawn));
        }
    });
    static_cast<void>(dialog.exec());
    switch (dialog.GetOutcome())
    {
        case PlaySetupOutcome::Cancelled:
            return;
        case PlaySetupOutcome::PlaceSpawn:
            if (openProjectWorld(dialog.GetSettings().World) == true)
            {
                static_cast<void>(World_->PlacePlayerSpawn());
            }
            return;
        case PlaySetupOutcome::Saved: {
            StatusLabel_->setText(
                QStringLiteral("Saved the Play start in %1.").arg(QString::fromLatin1(PLAY_START_FILE_NAME)));
            QString problem;
            if (shouldPlay == true && playFromStart(dialog.GetSettings(), problem) == false)
            {
                StatusLabel_->setText(problem);
            }
            return;
        }
    }
}

bool MainWindow::playFromStart(const PlayStartSettings& settings, QString& outProblem)
{
    const QString root = GetProjectRoot(*Controller_);
    const QString path = QDir(root).filePath(settings.World);
    const QString name = GetWorldName(settings.World);
    const bool isOpen = World_->Document().Loaded() == true && IsSameFile(World_->Path(), path) == true;
    // The open draft decides for the open World, so a spawn placed but not yet saved is not reported missing:
    // Play saves it first, after asking.
    WorldDocument savedWorld;
    QString error;
    if (isOpen == false && LoadSavedProjectWorld(root, settings.World, savedWorld, error) == false)
    {
        outProblem = QStringLiteral("The saved Starting World %1 cannot be read: %2 Choose another World or "
                                    "restore this one.")
                         .arg(settings.World, error);
        return false;
    }
    const WorldDocument& world = isOpen == true ? World_->Document() : savedWorld;
    if (world.HasBuiltInSchema() == false)
    {
        outProblem = QStringLiteral("The saved Starting World %1 uses a project World schema, which the built-in "
                                    "player cannot play. Choose a default World.")
                         .arg(name);
        return false;
    }
    if (HasWorldFirstPersonPlayer(world, settings.Spawn) == false)
    {
        outProblem = QStringLiteral("The saved spawn %1 is no longer a First Person Player in %2. Choose where the "
                                    "player starts.")
                         .arg(settings.Spawn, name);
        return false;
    }
    if (isOpen == false && openProjectWorld(settings.World) == false)
    {
        // The author kept the other World's changes, or the workspace reported why the World did not open.
        return true;
    }
    playOpenWorldFromSpawn(World_->GetPlayMode(), settings.Spawn, isOpen == false);
    return true;
}

void MainWindow::playOpenWorld(PlayMode mode)
{
    const WorldDocument& world = World_->Document();
    const QList<PlaySpawn> spawns = CollectPlaySpawns(world);
    if (spawns.isEmpty() == true)
    {
        QMessageBox::information(this,
                                 QStringLiteral("Play This World"),
                                 world.Loaded() == true
                                     ? QStringLiteral("Add a First Person Player to this World, save it, then play.")
                                     : QStringLiteral("Open a saved World to play it."));
        return;
    }

    QString spawn = ChoosePlaySpawn(spawns, {}, World_->GetSelectedEntity());
    if (spawn.isEmpty() == true)
    {
        spawn = AskForPlaySpawn(*this, GetWorldName(World_->Path()), spawns);
    }
    if (spawn.isEmpty() == false)
    {
        playOpenWorldFromSpawn(mode, spawn, false);
    }
}

void MainWindow::playOpenWorldFromSpawn(PlayMode mode, const QString& spawn, bool shouldWaitForViewport)
{
    if (World_->HasPendingInspectorEdits() == true)
    {
        StatusLabel_->setText(World_->FocusPendingInspectorEdit());
        return;
    }
    if (World_->NeedsSavePath() == true)
    {
        promptSavePathAndPlay(mode, spawn, shouldWaitForViewport);
        return;
    }
    launchBuiltInWorld(mode, spawn, shouldWaitForViewport);
}

void MainWindow::promptSavePathAndPlay(PlayMode mode, const QString& spawn, bool shouldWaitForViewport)
{
    const QString initialPath = World_->Path().isEmpty() == false
                                    ? World_->Path()
                                    : QDir(GetProjectRoot(*Controller_)).filePath(QStringLiteral("world.world.json"));
    QFileDialog dialog(this,
                       QStringLiteral("Save New World Before Play"),
                       initialPath,
                       QStringLiteral("World documents (*.world.json *.lulevel *.json)"));
    dialog.setObjectName(QStringLiteral("playSaveNewWorld"));
    dialog.setAcceptMode(QFileDialog::AcceptSave);
    dialog.setFileMode(QFileDialog::AnyFile);
    dialog.setDefaultSuffix(QStringLiteral("world.json"));
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    const QStringList selectedFiles = dialog.selectedFiles();
    if (selectedFiles.isEmpty() == true)
    {
        return;
    }
    const QString chosenPath = selectedFiles.front();
    if (chosenPath != World_->Path())
    {
        QString error;
        if (World_->SetNewWorldSavePath(chosenPath, error) == false)
        {
            StatusLabel_->setText(error);
            return;
        }
    }
    playAfterSave(mode, spawn, shouldWaitForViewport);
}

void MainWindow::playAfterSave(PlayMode mode, const QString& spawn, bool shouldWaitForViewport)
{
    const foundation::uint64 generation = ++mPlayWaitGeneration;
    mPlayWorldName = GetWorldName(World_->Path());
    mPlaySpawnName = GetEntityName(World_->Document(), spawn);
    // The launch describes the saved World once the save finishes.
    mPlayRasterNote.clear();
    showPlayStage(PlayProgressStage::SavingWorld);
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    const QString world = World_->Path();
    QTimer* timer = new QTimer(this);
    timer->setInterval(PLAY_WAIT_POLL_MILLISECONDS);
    // An edit such as a spawn repair keeps an imported World busy re-checking its scene for a while, and its save
    // then waits for asset validation; follow both before starting the game.
    connect(
        timer,
        &QTimer::timeout,
        this,
        [this, timer, generation, epoch, world, mode, spawn, shouldWaitForViewport, isSaveRequested = false]() mutable {
            const bool isCurrent = generation == mPlayWaitGeneration && epoch == Controller_->State().ProjectEpoch &&
                                   World_->Path() == world;
            if (isCurrent == true && (World_->CanSave() == false || World_->IsSavePending() == true))
            {
                return;
            }
            if (isCurrent == true && World_->Dirty() == true && isSaveRequested == false)
            {
                isSaveRequested = true;
                if (World_->Save() == true)
                {
                    return;
                }
            }
            timer->stop();
            timer->deleteLater();
            if (generation != mPlayWaitGeneration)
            {
                // A newer Play, Stop or Cancel owns the Play notice now.
                return;
            }
            if (isCurrent == false)
            {
                showPlayStage(PlayProgressStage::Hidden);
                StatusLabel_->setText(QStringLiteral("Another World or project opened while Play waited to save, so "
                                                     "Play did not start."));
                return;
            }
            if (World_->Dirty() == true)
            {
                showPlayStage(PlayProgressStage::Hidden);
                StatusLabel_->setText(QStringLiteral("The World was not saved, so Play did not start. Repair what "
                                                     "the World reports, save it, then choose Play again."));
                return;
            }
            launchBuiltInWorld(mode, spawn, shouldWaitForViewport);
        });
    timer->start();
}

bool MainWindow::openProjectWorld(const QString& relativeWorld)
{
    const QString path = QDir(GetProjectRoot(*Controller_)).filePath(relativeWorld);
    static_cast<void>(mDocuments->OpenDocument(World_));
    if (World_->Document().Loaded() == true && IsSameFile(World_->Path(), path) == true)
    {
        return true;
    }
    return World_->ConfirmDiscard() == true && World_->Open(path) == true;
}

void MainWindow::openStartingWorld()
{
    const QString root = GetProjectRoot(*Controller_);
    PlayStartSettings settings;
    QString error;
    if (ReadPlayStartSettings(root, settings, error) == PlayStartReadStatus::Ok &&
        QFileInfo::exists(QDir(root).filePath(settings.World)) == true)
    {
        // A World that cannot be read reports its cause in the World document.
        static_cast<void>(openProjectWorld(settings.World));
    }
}

void MainWindow::checkSpawnThenPlay(PlayMode mode, const ToolLaunch& launch, foundation::uint64 generation)
{
#if !defined(Q_OS_WASM)
    RenderScene scene;
    foundation::math::Vector3d eyeWorld;
    if (World_->GetPlaySpawnCheck(launch.SpawnEntity, scene, eyeWorld) == true)
    {
        // Cooking the Static Collider surfaces of a large World takes seconds; keep the editor responsive.
        showPlayStage(PlayProgressStage::CheckingSpawn);
        const QString world = World_->Path();
        // The draft shares its storage, so keeping it to compare afterwards costs no copy.
        const QJsonObject draft = World_->Document().Draft();
        QFutureWatcher<SpawnFooting>* watcher = new QFutureWatcher<SpawnFooting>(this);
        connect(watcher,
                &QFutureWatcherBase::finished,
                this,
                [this, watcher, mode, launch, generation, world, draft]() {
                    const SpawnFooting footing = watcher->result();
                    watcher->deleteLater();
                    if (generation != mPlayWaitGeneration)
                    {
                        return;
                    }
                    if (World_->Path() != world || World_->HasPendingInspectorEdits() == true ||
                        World_->Document().Draft() != draft)
                    {
                        showPlayStage(PlayProgressStage::Hidden);
                        StatusLabel_->setText(QStringLiteral("The World changed while Play checked the spawn. Apply "
                                                             "your edits and choose Play again."));
                        return;
                    }
                    // The check is over; what follows reports its own outcome.
                    StatusLabel_->clear();
                    if (footing.Problem != SpawnFootingProblem::None)
                    {
                        // The repair message box is the Play surface now; Play stops here.
                        showPlayStage(PlayProgressStage::Hidden);
                    }
                    if (confirmPlaySpawnFooting(launch.SpawnEntity, footing) == true)
                    {
                        prepareBuiltInPlay(mode, launch);
                    }
                });
        watcher->setFuture(QtConcurrent::run([scene, eyeWorld]() { return CheckSpawnFooting(scene, eyeWorld); }));
        return;
    }
#else
    static_cast<void>(generation);
#endif
    prepareBuiltInPlay(mode, launch);
}

void MainWindow::prepareBuiltInPlay(PlayMode mode, ToolLaunch launch)
{
    const PlayWindow window = World_->PreparePlay(mode, launch.HostedWindowAddress);
    if (window == PlayWindow::Unavailable)
    {
        showPlayStage(PlayProgressStage::Hidden);
        StatusLabel_->setText(World_->GetPlayUnavailableText());
        return;
    }
    mIsPlayProgressInViewport = window == PlayWindow::InViewport;
    const bool hasSky = launch.CaptureNextFrameDirectory.isEmpty() == true && mAcceptedPlay.HasSkyControls == true;
    const bool hasClimate =
        launch.CaptureNextFrameDirectory.isEmpty() == true && mAcceptedPlay.HasClimateControls == true;
    const bool hasHostedAmbience = mIsPlayProgressInViewport == true && mAcceptedPlay.HasHostedAmbienceControls == true;
    if (hasSky == true || hasClimate == true || hasHostedAmbience == true)
    {
        launch.SkyControlDirectory = mPlayProgressOrNull->BeginSessionControls(hasSky, hasClimate);
    }
    // The job's first stage writes the World snapshot; the notice follows the job from here (renderPlayProgress).
    showPlayStage(PlayProgressStage::PreparingWorld);
    launchAfterPreview(LaunchAction::BuiltInWorld, {}, false, launch.HostedWindowAddress, launch);
    renderPlayProgress();
}

bool MainWindow::confirmPlaySpawnFooting(const QString& spawn, const SpawnFooting& footing)
{
    if (footing.Problem == SpawnFootingProblem::None)
    {
        return true;
    }
    const WorldDocument& world = World_->Document();
    const QString spawnName = GetEntityName(world, spawn);
    const QString worldName = GetWorldName(World_->Path());
    const bool canMakeSolid =
        footing.FloorObjectId.isEmpty() == false && CanAttachWorldStaticCollider(world.Entity(footing.FloorObjectId));
    const QString text = DescribeSpawnFootingProblem(worldName, spawnName, footing);
    QStringList repairs;
    if (footing.HasClearEye == true)
    {
        repairs.append(QStringLiteral("Move Spawn moves %1 %2 m to (%3, %4, %5), standing on the floor.")
                           .arg(spawnName)
                           .arg(footing.ClearEyeDistanceMetres, 0, 'f', 2)
                           .arg(footing.ClearEyeWorld.X, 0, 'f', 2)
                           .arg(footing.ClearEyeWorld.Y, 0, 'f', 2)
                           .arg(footing.ClearEyeWorld.Z, 0, 'f', 2));
    }
    if (canMakeSolid == true)
    {
        repairs.append(QStringLiteral("Make Solid adds Static Collider to %1, the surface below the spawn.")
                           .arg(GetEntityName(world, footing.FloorObjectId)));
    }
    if (footing.Problem == SpawnFootingProblem::NoColliders && canMakeSolid == false)
    {
        repairs.append(QStringLiteral("Add Static Collider to the floor and walls the player should touch."));
    }
    else if (repairs.isEmpty() == true && footing.Problem != SpawnFootingProblem::CollisionUnavailable)
    {
        repairs.append(QStringLiteral("No clear place with a floor lies within %1 m. Show in World selects the spawn "
                                      "so you can move it.")
                           .arg(SPAWN_FOOTING_SEARCH_RADIUS_METRES));
    }
    if (footing.HasClearEye == true || canMakeSolid == true)
    {
        repairs.append(QStringLiteral("The repair is one World edit that Undo reverts. Save the World, then choose "
                                      "Play again."));
    }
    QMessageBox box(QMessageBox::Warning,
                    QStringLiteral("Player Spawn Needs a Repair"),
                    text,
                    QMessageBox::NoButton,
                    this);
    box.setObjectName(QStringLiteral("playSpawnRepair"));
    box.setInformativeText(repairs.join(QLatin1Char(' ')));
    QPushButton* moveOrNull = nullptr;
    QPushButton* solidOrNull = nullptr;
    if (footing.HasClearEye == true)
    {
        moveOrNull = box.addButton(QStringLiteral("Move Spawn"), QMessageBox::AcceptRole);
        moveOrNull->setObjectName(QStringLiteral("playSpawnMove"));
    }
    if (canMakeSolid == true)
    {
        solidOrNull = box.addButton(QStringLiteral("Make Solid"), QMessageBox::AcceptRole);
        solidOrNull->setObjectName(QStringLiteral("playSpawnMakeSolid"));
    }
    QPushButton* show = box.addButton(QStringLiteral("Show in World"), QMessageBox::ActionRole);
    show->setObjectName(QStringLiteral("playSpawnShow"));
    QPushButton* cancel = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cancel);
    static_cast<void>(box.exec());
    const QAbstractButton* clicked = box.clickedButton();
    const QString repaired = QStringLiteral("Save the World, then choose Play to start from the repaired spawn.");
    if (clicked != nullptr && clicked == moveOrNull)
    {
        StatusLabel_->setText(World_->MovePlayerSpawn(spawn, footing.ClearEyeWorld) == true ? repaired : text);
    }
    else if (clicked != nullptr && clicked == solidOrNull)
    {
        StatusLabel_->setText(World_->MakeEntitySolid(footing.FloorObjectId) == true ? repaired : text);
    }
    else if (clicked == show)
    {
        static_cast<void>(World_->SelectEntity(spawn));
        StatusLabel_->setText(text);
    }
    else
    {
        StatusLabel_->setText(text);
    }
    return false;
}

void MainWindow::captureStandalone(const QString& directory)
{
    GraphicsCaptureController& capture = mProfilingPanel->GetCapturePanel().GetController();
    if (canPlayBuiltInWorld() == false)
    {
        capture.EndStandaloneLaunch(QStringLiteral("Finish the active job and save Project settings before capturing. "
                                                   "The built-in first-person player runs on macOS."));
        return;
    }
    PlayStartSettings settings;
    QString problem;
    if (ReadPlayStartSettings(GetProjectRoot(*Controller_), settings, problem) != PlayStartReadStatus::Ok)
    {
        capture.EndStandaloneLaunch(QStringLiteral("Choose the World and spawn Play starts from (Play Settings), then "
                                                   "capture again."));
        return;
    }
    mStandaloneCaptureDirectory = directory;
    if (playFromStart(settings, problem) == false)
    {
        endStandaloneCapture(problem);
    }
}

void MainWindow::endStandaloneCapture(const QString& refusal)
{
    if (mStandaloneCaptureDirectory.isEmpty() == true && mStandaloneCaptureJob == 0)
    {
        return;
    }
    mStandaloneCaptureDirectory.clear();
    mStandaloneCaptureJob = 0;
    mProfilingPanel->GetCapturePanel().GetController().EndStandaloneLaunch(refusal);
}

void MainWindow::launchBuiltInWorld(PlayMode mode, const QString& spawn, bool shouldWaitForViewport)
{
    // A standalone capture plays the World in its own window, never in the viewport.
    const QString captureDirectory = mStandaloneCaptureDirectory;
    if (captureDirectory.isEmpty() == false)
    {
        mode = PlayMode::SeparateWindow;
    }
    // A refusal ends the Play a World save may have started on the notice; a running session keeps its notice.
    const auto refuse = [this](const QString& reason) {
        if (IsPlayWaitStage(mPlayProgressOrNull->GetStage()) == true)
        {
            showPlayStage(PlayProgressStage::Hidden);
        }
        StatusLabel_->setText(reason);
        endStandaloneCapture(reason);
    };
    ToolLaunch launch;
    QString error;
    launch.EditorExecutable = Controller_->Tooling().EditorExecutablePath;
    if (launch.EditorExecutable.isEmpty() == true)
    {
        launch.EditorExecutable = QCoreApplication::applicationFilePath();
    }
    launch.BuiltInPlayer = Controller_->Tooling().BuiltInPlayerPath;
    if (launch.BuiltInPlayer.isEmpty() == true)
    {
        launch.BuiltInPlayer =
            QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_first_person_player"));
    }
    if (Controller_->CanPlayWorld() == false)
    {
        refuse(QStringLiteral("Finish the active job and save Project settings before Play."));
        return;
    }
    if (World_->Document().Loaded() == false)
    {
        refuse(QStringLiteral("Open a saved World and select its First Person Player to play it."));
        return;
    }
    if (QFileInfo(launch.BuiltInPlayer).isExecutable() == false)
    {
        refuse(QStringLiteral("Install an Editor build with the Metal first-person player."));
        return;
    }
    if (World_->HasPendingInspectorEdits() == true)
    {
        refuse(World_->FocusPendingInspectorEdit());
        return;
    }
    if (World_->CheckBuiltInPlaySpawn(spawn, launch.WorldPath, error) == false)
    {
        refuse(error);
        return;
    }
    QString flashlightField;
    const QString flashlightOwner = FindFlashlightProblem(World_->Document(), flashlightField, error);
    if (flashlightOwner.isEmpty() == false)
    {
        World_->RevealFlashlightField(flashlightOwner, flashlightField);
        refuse(error);
        return;
    }
    const QString switchNeedingRepair = FindWorldSwitchProblem(World_->Document(), error);
    if (switchNeedingRepair.isEmpty() == false)
    {
        World_->RevealSwitchRule(switchNeedingRepair, error);
        refuse(error);
        return;
    }
    const bool isUnsaved = World_->HasUnsavedAppliedEdits();
    AcceptedPlaySnapshot accepted;
    if (CreatePlaySnapshotDirectory(accepted.Directory, error) == false)
    {
        refuse(error);
        return;
    }
    accepted.SnapshotPath = accepted.Directory->filePath(QStringLiteral("world.luplay"));
    if (isUnsaved == true)
    {
        const QString draftPath = accepted.Directory->filePath(QStringLiteral("draft.world.json"));
        if (WriteDraftSnapshotFile(draftPath, World_->Document().Encode(), error) == false)
        {
            refuse(error);
            return;
        }
        launch.WorldDraftPath = draftPath;
    }
    launch.SnapshotOutputPath = accepted.SnapshotPath;
    launch.SpawnEntity = spawn;
    launch.CaptureNextFrameDirectory = captureDirectory;
    // A one-run choice applies to this launch only; the next Play starts with the World's bound default again.
    launch.WorldGraph = mNextPlayGraph;
    mNextPlayGraph.clear();
    mLastPlayMode = mode;
    mLastPlaySpawn = spawn;
    accepted.WorldPath = launch.WorldPath;
    accepted.SpawnEntity = launch.SpawnEntity;
    accepted.Mode = mode;
    accepted.WorldName = GetWorldName(launch.WorldPath);
    accepted.SpawnName = GetEntityName(World_->Document(), launch.SpawnEntity);
    accepted.RasterNote =
        DescribeRasterPlayOmissions(accepted.WorldName, CollectRasterPlayOmissions(World_->Document()));
    const QJsonObject draft = World_->Document().Draft();
    accepted.WorldGraph = launch.WorldGraph;
    accepted.IsUnsaved = isUnsaved;
    accepted.HasSkyControls = GetWorldEarthObserver(draft).value(WORLD_DAY_NIGHT_CYCLE).toBool() == true;
    accepted.HasClimateControls = draft.contains(WORLD_CLIMATE) == true;
    accepted.HasHostedAmbienceControls =
        mode == PlayMode::InViewport &&
        (draft.contains(QStringLiteral("ambience")) == true || draft.contains(WORLD_AMBIENCE_ZONES) == true);
    mAcceptedPlay = foundation::Move(accepted);
    mPlayReplacementNote.clear();
    const foundation::uint64 generation = ++mPlayWaitGeneration;
    mPlayWorldName = mAcceptedPlay.WorldName;
    mPlaySpawnName = mAcceptedPlay.SpawnName;
    // Play prepares the World's latest applied draft (saved or unsaved).
    mPlayRasterNote = mAcceptedPlay.RasterNote;
    mIsPlayUnsaved = mAcceptedPlay.IsUnsaved;
    mIsPlayProgressInViewport = mode == PlayMode::InViewport;
    auto start = [this, mode, launch, generation]() {
        if (generation != mPlayWaitGeneration)
        {
            return;
        }
        checkSpawnThenPlay(mode, launch, generation);
    };
    if (shouldWaitForViewport == false || mode == PlayMode::SeparateWindow || World_->IsPlayViewportReady() == true)
    {
        start();
        return;
    }
    // The World Play just opened is still starting its viewport; host the game once it runs.
    showPlayStage(PlayProgressStage::WaitingForViewport);
    const QString world = World_->Path();
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    QElapsedTimer waited;
    waited.start();
    QTimer* timer = new QTimer(this);
    timer->setInterval(PLAY_WAIT_POLL_MILLISECONDS);
    connect(timer, &QTimer::timeout, this, [this, timer, waited, world, epoch, generation, start, refuse]() mutable {
        const bool isCurrent =
            generation == mPlayWaitGeneration && epoch == Controller_->State().ProjectEpoch && World_->Path() == world;
        // Running alone is too early: the game shares frames through the viewport's device, admitted after it runs.
        if (isCurrent == true && World_->IsPlayViewportReady() == false &&
            waited.elapsed() < PLAY_VIEWPORT_WAIT_MILLISECONDS)
        {
            return;
        }
        timer->stop();
        timer->deleteLater();
        if (isCurrent == true)
        {
            start();
        }
        else if (generation == mPlayWaitGeneration)
        {
            refuse(QStringLiteral("Another World or project opened before the World viewport started, so Play did "
                                  "not start."));
        }
    });
    timer->start();
}

void MainWindow::restartBuiltInPlay()
{
    if (mAcceptedPlay.SnapshotPath.isEmpty() == true || QFileInfo(mAcceptedPlay.SnapshotPath).isFile() == false ||
        Controller_->State().ActiveAction != ActionKind::PlayWorld)
    {
        StatusLabel_->setText(QStringLiteral("Start Play before restarting."));
        return;
    }
    cancelPlayReplacement();
    mPlayReplacementNote.clear();
    mIsPlayTransitioning = true;
    const foundation::uint64 generation = ++mPlayWaitGeneration;
    stopActivePlaySession();
    transitionToAcceptedPlay(generation);
}

void MainWindow::cancelPlayReplacement()
{
    ++mCandidatePlayGeneration;
    mCandidatePlay = {};
    if (mCandidatePlayToolOrNull != nullptr)
    {
        mCandidatePlayToolOrNull->Cancel();
        mCandidatePlayToolOrNull = nullptr;
    }
    if (mPlayProgressOrNull != nullptr)
    {
        mPlayProgressOrNull->SetReplacementBusy(false);
    }
}

void MainWindow::playWithLatestEdits()
{
    if (mAcceptedPlay.SnapshotPath.isEmpty() == true || Controller_->State().ActiveAction != ActionKind::PlayWorld ||
        mPlayProgressOrNull->GetStage() != PlayProgressStage::Controllable)
    {
        return;
    }
    if (mCandidatePlayToolOrNull != nullptr)
    {
        return;
    }
    const auto showReplacementFailure = [this](const QString& reason) {
        mPlayReplacementNote =
            QStringLiteral("Could not prepare the latest edits: %1 The current session keeps running.").arg(reason);
        mPlayProgressOrNull->SetNote(mPlayReplacementNote);
        StatusLabel_->setText(mPlayReplacementNote);
    };
    if (World_->HasPendingInspectorEdits() == true)
    {
        showReplacementFailure(World_->FocusPendingInspectorEdit());
        return;
    }
    QString relativeWorld;
    QString error;
    if (World_->CheckBuiltInPlaySpawn(mAcceptedPlay.SpawnEntity, relativeWorld, error) == false)
    {
        showReplacementFailure(error);
        return;
    }
    QString flashlightField;
    const QString flashlightOwner = FindFlashlightProblem(World_->Document(), flashlightField, error);
    if (flashlightOwner.isEmpty() == false)
    {
        World_->RevealFlashlightField(flashlightOwner, flashlightField);
        showReplacementFailure(error);
        return;
    }
    const QString switchNeedingRepair = FindWorldSwitchProblem(World_->Document(), error);
    if (switchNeedingRepair.isEmpty() == false)
    {
        World_->RevealSwitchRule(switchNeedingRepair, error);
        showReplacementFailure(error);
        return;
    }
    AcceptedPlaySnapshot candidate;
    if (CreatePlaySnapshotDirectory(candidate.Directory, error) == false)
    {
        showReplacementFailure(error);
        return;
    }
    candidate.SnapshotPath = candidate.Directory->filePath(QStringLiteral("world.luplay"));
    const bool isUnsaved = World_->HasUnsavedAppliedEdits();
    QString draftPath;
    if (isUnsaved == true)
    {
        draftPath = candidate.Directory->filePath(QStringLiteral("draft.world.json"));
        if (WriteDraftSnapshotFile(draftPath, World_->Document().Encode(), error) == false)
        {
            showReplacementFailure(error);
            return;
        }
    }
    candidate.WorldPath = relativeWorld;
    candidate.SpawnEntity = mAcceptedPlay.SpawnEntity;
    candidate.Mode = mAcceptedPlay.Mode;
    candidate.WorldName = GetWorldName(relativeWorld);
    candidate.SpawnName = GetEntityName(World_->Document(), candidate.SpawnEntity);
    candidate.RasterNote =
        DescribeRasterPlayOmissions(candidate.WorldName, CollectRasterPlayOmissions(World_->Document()));
    const QJsonObject draft = World_->Document().Draft();
    candidate.WorldGraph = mAcceptedPlay.WorldGraph;
    candidate.IsUnsaved = isUnsaved;
    candidate.HasSkyControls = GetWorldEarthObserver(draft).value(WORLD_DAY_NIGHT_CYCLE).toBool() == true;
    candidate.HasClimateControls = draft.contains(WORLD_CLIMATE) == true;
    candidate.HasHostedAmbienceControls =
        candidate.Mode == PlayMode::InViewport &&
        (draft.contains(QStringLiteral("ambience")) == true || draft.contains(WORLD_AMBIENCE_ZONES) == true);
    const ToolingPaths& tooling = Controller_->Tooling();
    ToolLaunch launch;
    launch.Operation = ToolOperation::PlayWorld;
    launch.PythonPath = tooling.PythonPath;
    launch.AdapterPath = tooling.AdapterPath;
    launch.ToolingRoot = tooling.ToolingRoot;
    launch.EditorExecutable = tooling.EditorExecutablePath.isEmpty() == true ? QCoreApplication::applicationFilePath()
                                                                             : tooling.EditorExecutablePath;
    launch.BuiltInPlayer =
        tooling.BuiltInPlayerPath.isEmpty() == true
            ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_first_person_player"))
            : tooling.BuiltInPlayerPath;
    launch.ProjectPath = Controller_->State().DescriptorPath;
    launch.ExpectedSha256 = Controller_->State().SavedDigest;
    launch.WorldPath = candidate.WorldPath;
    launch.SpawnEntity = candidate.SpawnEntity;
    launch.WorldDraftPath = draftPath;
    launch.SnapshotOutputPath = candidate.SnapshotPath;
    launch.WorldGraph = candidate.WorldGraph;
    launch.IsPrepareOnly = true;
    launch.Job = ++mCandidatePlayGeneration;
    mCandidatePlay = foundation::Move(candidate);
    const foundation::uint64 candidateGeneration = mCandidatePlayGeneration;
    const foundation::uint64 waitGeneration = mPlayWaitGeneration;
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    mPlayReplacementNote.clear();
    mHasCandidatePlayResult = false;
    mIsCandidatePlaySucceeded = false;
    mCandidatePlayMessage.clear();
    mPlayProgressOrNull->SetNote(QStringLiteral("Preparing latest applied edits..."));
    mPlayProgressOrNull->SetReplacementBusy(true);
    const auto startReplacementTool = [this, launch, candidateGeneration, waitGeneration, epoch]() {
        if (candidateGeneration != mCandidatePlayGeneration)
        {
            return;
        }
        const bool isSessionStillActive = waitGeneration == mPlayWaitGeneration &&
                                          epoch == Controller_->State().ProjectEpoch &&
                                          Controller_->State().ActiveAction == ActionKind::PlayWorld &&
                                          mPlayProgressOrNull->GetStage() == PlayProgressStage::Controllable;
        if (isSessionStillActive == false)
        {
            mCandidatePlay = {};
            mPlayProgressOrNull->SetReplacementBusy(false);
            return;
        }
        ToolProcess* tool = new ToolProcess(this);
        mCandidatePlayToolOrNull = tool;
        connect(tool, &ToolProcess::Event, this, [this, candidateGeneration](const ProtocolEvent& event) {
            if (candidateGeneration == mCandidatePlayGeneration && event.Kind == ProtocolEvent::Type::Result)
            {
                mHasCandidatePlayResult = true;
                mIsCandidatePlaySucceeded = event.Outcome == QStringLiteral("success");
                mCandidatePlayMessage = event.Message;
            }
        });
        connect(tool, &ToolProcess::Finished, this, [this, tool, candidateGeneration, waitGeneration, epoch]() {
            tool->deleteLater();
            if (candidateGeneration != mCandidatePlayGeneration)
            {
                return;
            }
            const bool hasResult = mHasCandidatePlayResult;
            const bool isOk = mIsCandidatePlaySucceeded;
            const QString message = mCandidatePlayMessage;
            mCandidatePlayToolOrNull = nullptr;
            mPlayProgressOrNull->SetReplacementBusy(false);
            const bool isStillActive = waitGeneration == mPlayWaitGeneration &&
                                       epoch == Controller_->State().ProjectEpoch &&
                                       Controller_->State().ActiveAction == ActionKind::PlayWorld &&
                                       mPlayProgressOrNull->GetStage() == PlayProgressStage::Controllable;
            if (isStillActive == false)
            {
                mCandidatePlay = {};
                return;
            }
            if (hasResult == false || isOk == false || QFileInfo(mCandidatePlay.SnapshotPath).isFile() == false)
            {
                mCandidatePlay = {};
                const QString reason = message.isEmpty() == true
                                           ? QStringLiteral("Preparation did not produce a replacement snapshot.")
                                           : message;
                mPlayReplacementNote =
                    QStringLiteral("Could not prepare the latest edits: %1 The current session keeps running.")
                        .arg(reason);
                mPlayProgressOrNull->SetNote(mPlayReplacementNote);
                StatusLabel_->setText(mPlayReplacementNote);
                return;
            }
            mPromotedPlay = foundation::Move(mCandidatePlay);
            mCandidatePlay = {};
            mPlayReplacementNote.clear();
            mIsPlayTransitioning = true;
            const foundation::uint64 transitionGeneration = ++mPlayWaitGeneration;
            stopActivePlaySession();
            transitionToAcceptedPlay(transitionGeneration);
        });
        if (tool->Start(launch) == false)
        {
            tool->deleteLater();
            mCandidatePlayToolOrNull = nullptr;
            mCandidatePlay = {};
            mPlayProgressOrNull->SetReplacementBusy(false);
            mPlayReplacementNote = QStringLiteral(
                "Could not prepare the latest edits: The preparation helper could not start. The current session "
                "keeps running.");
            mPlayProgressOrNull->SetNote(mPlayReplacementNote);
            StatusLabel_->setText(mPlayReplacementNote);
        }
    };
#if !defined(Q_OS_WASM)
    RenderScene spawnScene;
    foundation::math::Vector3d spawnEyeWorld;
    bool hasSpawnScene = World_->GetPlaySpawnCheck(launch.SpawnEntity, spawnScene, spawnEyeWorld);
    if (hasSpawnScene == false && World_->Document().SceneLevel().isEmpty() == true)
    {
        gameplay::camera::CameraSample camera;
        foundation::float32 speed = 0;
        QString sceneError;
        if (RenderScene::Load(GetProjectRoot(*Controller_), World_->Document(), spawnScene, sceneError, false) ==
                true &&
            ReadWorldFirstPersonPlayer(World_->Document(), launch.SpawnEntity, camera, speed, sceneError) == true)
        {
            spawnEyeWorld = camera.Pose.Position;
            hasSpawnScene = true;
        }
    }
    if (hasSpawnScene == true)
    {
        const QString worldName = mCandidatePlay.WorldName;
        const QString spawnName = mCandidatePlay.SpawnName;
        QFutureWatcher<SpawnFooting>* watcher = new QFutureWatcher<SpawnFooting>(this);
        connect(
            watcher,
            &QFutureWatcherBase::finished,
            this,
            [this, watcher, candidateGeneration, waitGeneration, epoch, worldName, spawnName, startReplacementTool]() {
                const SpawnFooting footing = watcher->result();
                watcher->deleteLater();
                if (candidateGeneration != mCandidatePlayGeneration)
                {
                    return;
                }
                const bool isStillActive = waitGeneration == mPlayWaitGeneration &&
                                           epoch == Controller_->State().ProjectEpoch &&
                                           Controller_->State().ActiveAction == ActionKind::PlayWorld &&
                                           mPlayProgressOrNull->GetStage() == PlayProgressStage::Controllable;
                if (isStillActive == false)
                {
                    mCandidatePlay = {};
                    mPlayProgressOrNull->SetReplacementBusy(false);
                    return;
                }
                if (footing.Problem != SpawnFootingProblem::None)
                {
                    mCandidatePlay = {};
                    mPlayProgressOrNull->SetReplacementBusy(false);
                    const QString reason = DescribeSpawnFootingProblem(worldName, spawnName, footing);
                    mPlayReplacementNote =
                        QStringLiteral("Could not prepare the latest edits: %1 The current session keeps running.")
                            .arg(reason);
                    mPlayProgressOrNull->SetNote(mPlayReplacementNote);
                    StatusLabel_->setText(mPlayReplacementNote);
                    return;
                }
                startReplacementTool();
            });
        watcher->setFuture(
            QtConcurrent::run([spawnScene, spawnEyeWorld]() { return CheckSpawnFooting(spawnScene, spawnEyeWorld); }));
        return;
    }
#endif
    startReplacementTool();
}

void MainWindow::transitionToAcceptedPlay(foundation::uint64 generation)
{
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    QTimer* timer = new QTimer(this);
    timer->setInterval(PLAY_WAIT_POLL_MILLISECONDS);
    connect(timer, &QTimer::timeout, this, [this, timer, generation, epoch]() {
        if (generation != mPlayWaitGeneration || epoch != Controller_->State().ProjectEpoch)
        {
            timer->stop();
            timer->deleteLater();
            return;
        }
        if (Controller_->State().OperationPhase != Phase::Idle || Controller_->CanPlayWorld() == false)
        {
            return;
        }
        timer->stop();
        timer->deleteLater();
        if (mPromotedPlay.SnapshotPath.isEmpty() == false)
        {
            mAcceptedPlay = foundation::Move(mPromotedPlay);
            mPromotedPlay = {};
        }
        mIsPlayTransitioning = false;
        launchAcceptedPlaySnapshot();
    });
    timer->start();
}

void MainWindow::launchAcceptedPlaySnapshot()
{
    if (mAcceptedPlay.SnapshotPath.isEmpty() == true || QFileInfo(mAcceptedPlay.SnapshotPath).isFile() == false)
    {
        showPlayStage(PlayProgressStage::Hidden);
        StatusLabel_->setText(QStringLiteral("The accepted Play snapshot is no longer available. Choose Play again."));
        return;
    }
    const ToolingPaths& tooling = Controller_->Tooling();
    ToolLaunch launch;
    launch.EditorExecutable = tooling.EditorExecutablePath.isEmpty() == true ? QCoreApplication::applicationFilePath()
                                                                             : tooling.EditorExecutablePath;
    launch.BuiltInPlayer =
        tooling.BuiltInPlayerPath.isEmpty() == true
            ? QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_first_person_player"))
            : tooling.BuiltInPlayerPath;
    launch.WorldPath = mAcceptedPlay.WorldPath;
    launch.SpawnEntity = mAcceptedPlay.SpawnEntity;
    launch.SnapshotOutputPath = mAcceptedPlay.SnapshotPath;
    launch.ShouldReuseSnapshot = true;
    launch.WorldGraph = mAcceptedPlay.WorldGraph;
    mPlayWorldName = mAcceptedPlay.WorldName;
    mPlaySpawnName = mAcceptedPlay.SpawnName;
    mPlayRasterNote = mAcceptedPlay.RasterNote;
    mIsPlayUnsaved = mAcceptedPlay.IsUnsaved;
    mPlayReplacementNote.clear();
    mIsPlayProgressInViewport = mAcceptedPlay.Mode == PlayMode::InViewport;
    prepareBuiltInPlay(mAcceptedPlay.Mode, launch);
}

void MainWindow::showPlayStage(PlayProgressStage stage)
{
    if (stage == mPlayProgressOrNull->GetStage() && stage != PlayProgressStage::Hidden)
    {
        return;
    }
    if (stage == PlayProgressStage::Hidden && mIsPlayTransitioning == false)
    {
        mIsPlayUnsaved = false;
        mPlayReplacementNote.clear();
    }
    mPlayProgressOrNull->SetUnsavedEdits(stage != PlayProgressStage::Hidden && IsPlayWaitStage(stage) == false &&
                                         mIsPlayUnsaved == true);
    mPlayProgressOrNull->ShowStage(stage, mPlayWorldName, mPlaySpawnName, mIsPlayProgressInViewport);
    const QString note = stage == PlayProgressStage::Hidden
                             ? QString()
                             : (mPlayReplacementNote.isEmpty() == false ? mPlayReplacementNote : mPlayRasterNote);
    mPlayProgressOrNull->SetNote(note);
    // The status line names a game that is playing; a stage change is its cue.
    RenderStatus();
    // Stop and Cancel retire a Play that is still waiting, before any job exists to stop.
    RenderCapabilities();
}

void MainWindow::onWorldGraphUnavailable(const QString& world, QStringView graph, const QString& message)
{
    GraphBindingScope scope;
    scope.Kind = GraphBindingTarget::World;
    scope.Path = world;
    const GraphBindingChoice& choice = mGraphBindingsOrNull->GetSaved().GetEffectiveChoice(scope);
    // Offer Engine Raster only where the binding admits it, and never again after it was the refused choice.
    const bool canPlayRaster = mGraphBindingsOrNull->GetSaved().IsPresent == true &&
                               choice.Allowed.contains(GetEngineRasterGraphKey()) == true &&
                               graph != GetEngineRasterGraphKey();
    QMessageBox* dialog =
        new QMessageBox(QMessageBox::Warning,
                        QStringLiteral("Render Graph Unavailable"),
                        QStringLiteral("%1 can't start with its bound render graph.").arg(GetWorldName(world)),
                        QMessageBox::Cancel,
                        this);
    dialog->setObjectName(QStringLiteral("worldGraphUnavailableDialog"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setInformativeText(
        ReplaceResultCodeNames(message) +
        (canPlayRaster == true ? QStringLiteral("\n\nEngine Raster is allowed for this World. Play Once with Engine "
                                                "Raster keeps the binding unchanged.")
         : graph == GetEngineRasterGraphKey()
             ? QStringLiteral("\n\nEngine Raster itself could not start. Repair the World or its bindings.")
             : QStringLiteral("\n\nEngine Raster is not among this World's graphs, so Play cannot substitute it.")));
    QPushButton* rasterOrNull = nullptr;
    if (canPlayRaster == true)
    {
        rasterOrNull = dialog->addButton(QStringLiteral("Play Once with Engine Raster"), QMessageBox::AcceptRole);
        rasterOrNull->setObjectName(QStringLiteral("playOnceWithRasterButton"));
    }
    QPushButton* repair = dialog->addButton(QStringLiteral("Open Render Graph Bindings"), QMessageBox::ActionRole);
    repair->setObjectName(QStringLiteral("openGraphBindingsButton"));
    dialog->setDefaultButton(QMessageBox::Cancel);
    const QString spawn = mLastPlaySpawn;
    const PlayMode mode = mLastPlayMode;
    connect(dialog, &QMessageBox::finished, this, [this, dialog, rasterOrNull, repair, scope, spawn, mode](int) {
        if (rasterOrNull != nullptr && dialog->clickedButton() == rasterOrNull)
        {
            mNextPlayGraph = GetEngineRasterGraphKey();
            launchBuiltInWorld(mode, spawn, false);
        }
        else if (dialog->clickedButton() == repair)
        {
            showGraphBindings(scope);
        }
    });
    dialog->open();
}

void MainWindow::renderPlayProgress()
{
    const PlayProgressStage stage = mPlayProgressOrNull->GetStage();
    if (stage == PlayProgressStage::Hidden || IsPlayWaitStage(stage) == true || AudioLaunchPending_ == true)
    {
        // Nothing to follow yet: the waits report themselves, and the job is not requested until audio stops.
        return;
    }
    const WorkspaceState& state = Controller_->State();
    if (state.ActiveAction != ActionKind::PlayWorld)
    {
        showPlayStage(PlayProgressStage::Hidden);
        return;
    }
    switch (state.OperationPhase)
    {
        case Phase::Starting:
        case Phase::Configuring:
            showPlayStage(PlayProgressStage::PreparingWorld);
            return;
        case Phase::Launching:
            showPlayStage(PlayProgressStage::StartingPlayer);
            return;
        case Phase::Running: {
            // In the viewport the editor sees the game's first frame itself; a separate window's player reports it.
            const bool isControllable =
                mIsPlayProgressInViewport == true ? World_->IsShowingPlayFrames() : Controller_->IsRuntimeReady();
            showPlayStage(isControllable == true ? PlayProgressStage::Controllable
                                                 : PlayProgressStage::WaitingForFirstFrame);
            return;
        }
        case Phase::Idle:
        case Phase::Building:
        case Phase::Publishing:
        case Phase::Debugging:
        case Phase::Stopping:
        case Phase::CleanupUnknown:
            // The session ended, was cancelled or failed; the status bar and Output say how.
            showPlayStage(PlayProgressStage::Hidden);
            return;
    }
}
} // namespace ludus::editor
