// MainWindow project Play: the Play action of a project without a custom GameHost game starts the
// project's saved Starting World with the built-in first-person player, and Set Up Play makes that
// choice the first time. The saved choice is owned by play_start; Set Up Play by PlaySetupDialog;
// the launch itself reuses the supervised PlayWorld job that Play saved World already uses.
// See docs/architecture/playable-world-workflow.md#set-up-play-for-a-project.

#include "internal/builtin_world.h"
#include "internal/controller.h"
#include "internal/document_well.h"
#include "internal/main_window.h"
#include "internal/play_setup_dialog.h"
#include "internal/play_start.h"
#include "internal/playable_world.h"
#include "internal/tool_process.h"
#include "internal/world_document.h"
#include "internal/world_workspace.h"

#include <ludus/foundation/base/core.h>

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>

namespace ludus::editor
{
namespace
{
/// How often project Play checks whether a World it just opened has its viewport running.
constexpr int PLAY_VIEWPORT_POLL_MILLISECONDS = 100;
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
    const PlayStartReadStatus status = ReadPlayStartSettings(root, saved, readError);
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
    PlaySetupDialog dialog(context,
                           status == PlayStartReadStatus::Ok ? saved : PlayStartSettings{},
                           shouldPlay == true ? PlaySetupDialog::Purpose::SetUpAndPlay
                                              : PlaySetupDialog::Purpose::Settings,
                           this);
    dialog.SetNotice(notice.isEmpty() == false ? notice : readError);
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
    if (World_->Dirty() == true)
    {
        QMessageBox box(QMessageBox::Question,
                        QStringLiteral("Save World Before Play"),
                        QStringLiteral("%1 has unsaved changes. Play starts the saved World. Save the changes, then "
                                       "play?")
                            .arg(name),
                        QMessageBox::NoButton,
                        this);
        box.setObjectName(QStringLiteral("playSaveWorld"));
        QPushButton* save = box.addButton(QStringLiteral("Save and Play"), QMessageBox::AcceptRole);
        QPushButton* cancel = box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(cancel);
        static_cast<void>(box.exec());
        if (box.clickedButton() != save || World_->Save() == false)
        {
            return true;
        }
    }
    launchBuiltInWorld(World_->GetPlayMode(), settings.Spawn, isOpen == false);
    return true;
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

void MainWindow::launchBuiltInWorld(PlayMode mode, const QString& spawn, bool shouldWaitForViewport)
{
    ToolLaunch launch;
    QString error;
    launch.EditorExecutable = QCoreApplication::applicationFilePath();
    launch.BuiltInPlayer =
        QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("ludus_first_person_player"));
    if (Controller_->CanPlayWorld() == false)
    {
        StatusLabel_->setText(QStringLiteral("Finish the active job and save Project settings before Play."));
        return;
    }
    if (World_->Document().Loaded() == false)
    {
        StatusLabel_->setText(QStringLiteral("Open a saved World and select its First Person Player to play it."));
        return;
    }
    if (QFileInfo(launch.BuiltInPlayer).isExecutable() == false)
    {
        StatusLabel_->setText(QStringLiteral("Install an Editor build with the Metal first-person player."));
        return;
    }
    const bool isResolved = spawn.isEmpty() == true
                                ? World_->GetBuiltInPlaySelection(launch.WorldPath, launch.SpawnEntity, error)
                                : World_->CheckBuiltInPlaySpawn(spawn, launch.WorldPath, error);
    if (isResolved == false)
    {
        StatusLabel_->setText(error);
        return;
    }
    if (spawn.isEmpty() == false)
    {
        launch.SpawnEntity = spawn;
    }
    const foundation::uint64 generation = ++mPlayWaitGeneration;
    auto start = [this, mode, launch, generation]() mutable {
        if (generation != mPlayWaitGeneration)
        {
            return;
        }
        const PlayWindow window = World_->PreparePlay(mode, launch.HostedWindowAddress);
        if (window == PlayWindow::Unavailable)
        {
            StatusLabel_->setText(World_->GetPlayUnavailableText());
            return;
        }
        launchAfterPreview(LaunchAction::BuiltInWorld, {}, false, launch.HostedWindowAddress, launch);
    };
    if (shouldWaitForViewport == false || mode == PlayMode::SeparateWindow || World_->PreviewRunning() == true)
    {
        start();
        return;
    }
    // The World Play just opened is still starting its viewport; host the game once it runs.
    StatusLabel_->setText(QStringLiteral("Starting the World viewport for Play..."));
    const QString world = World_->Path();
    const foundation::uint64 epoch = Controller_->State().ProjectEpoch;
    QElapsedTimer waited;
    waited.start();
    QTimer* timer = new QTimer(this);
    timer->setInterval(PLAY_VIEWPORT_POLL_MILLISECONDS);
    connect(timer, &QTimer::timeout, this, [this, timer, waited, world, epoch, generation, start]() mutable {
        const bool isCurrent =
            generation == mPlayWaitGeneration && epoch == Controller_->State().ProjectEpoch && World_->Path() == world;
        if (isCurrent == true && World_->PreviewRunning() == false &&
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
    });
    timer->start();
}
} // namespace ludus::editor
