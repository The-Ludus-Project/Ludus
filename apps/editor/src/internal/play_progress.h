#pragma once

#include <ludus/foundation/base/types.h>

#include <QString>
#include <QToolBar>

QT_BEGIN_NAMESPACE
class QLabel;
class QProgressBar;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Where built-in World Play stands, from the Play request to the first frame the author can control.
/// The order is the order a Play passes through; a Play skips the waits it does not need.
enum class PlayProgressStage : foundation::uint8
{
    /// No Play is starting or running; the notice is hidden.
    Hidden,
    /// **Save and Play** waits for the World to finish checking its scene and to save.
    SavingWorld,
    /// Play opened the Starting World and waits for its viewport to start, so the game can play in it.
    WaitingForViewport,
    /// The player's collision box is tested at the spawn against the World's Static Collider surfaces.
    CheckingSpawn,
    /// The PlayWorld job writes the private World snapshot the player reads.
    PreparingWorld,
    /// The PlayWorld job starts the first-person player process.
    StartingPlayer,
    /// The player runs; its first frame has not been shown yet.
    WaitingForFirstFrame,
    /// The game showed its first frame and takes input; the notice says how to control and stop it.
    Controllable,
};

/// Whether the stage comes before the PlayWorld job starts: Stop and Cancel retire it without a job to cancel.
[[nodiscard]] bool IsPlayWaitStage(PlayProgressStage stage) noexcept;

/// Movement, jump and look instructions for the built-in player's physical bindings.
[[nodiscard]] QString DescribePlayControls(bool isInViewport);

/// What the Play notice says at stage, naming what happens.
/// @param world The Starting World's display name.
/// @param spawn The First Person Player's display name; read by CheckingSpawn only.
/// @param isInViewport Whether the game plays in the World viewport rather than its own window; read by
/// Controllable only.
/// @return The notice text; empty for Hidden.
[[nodiscard]] QString
DescribePlayProgress(PlayProgressStage stage, const QString& world, const QString& spawn, bool isInViewport);

/// @brief The main window's Play notice: the stage built-in World Play has reached, with **Cancel** until the
/// game is controllable, then how to control the game, release the pointer and **Stop** it.
///
/// It shows only what it is told; MainWindow owns the Play state and decides each stage. Cancel and Stop both
/// emit StopRequested, which the window answers with the same Stop path as **Play → Stop**. GUI thread only.
class PlaySkyControls;

class PlayProgressNotice final : public QToolBar
{
    Q_OBJECT
public:
    explicit PlayProgressNotice(QWidget* parent);

    /// Show stage for the given World and spawn; Hidden hides the notice. The busy indicator shows until
    /// Controllable, and the button reads **Cancel** before it and **Stop** from then on.
    void ShowStage(PlayProgressStage stage, const QString& world, const QString& spawn, bool isInViewport);
    /// Show or hide **Playing unsaved edits** beside the session status while an unsaved World snapshot runs.
    void SetUnsavedEdits(bool isUnsaved);
    /// Whether **Playing unsaved edits** is currently shown on the notice.
    [[nodiscard]] bool IsShowingUnsavedEdits() const noexcept;
    /// Show whether a **Play With Latest Edits** replacement is being prepared while the accepted session keeps
    /// running.
    void SetReplacementBusy(bool isBusy);
    /// Show note under the stage, such as what Engine Raster leaves out of the World; empty hides it.
    void SetNote(const QString& note);
    [[nodiscard]] QString BeginSessionControls(bool hasSky, bool hasClimate = false);
    /// The note shown under the stage; empty when none.
    [[nodiscard]] QString GetNote() const;
    /// The stage last shown; Hidden while the notice is hidden.
    [[nodiscard]] PlayProgressStage GetStage() const noexcept;
    /// Show the notice again if it has a stage. QMainWindow::restoreState restores toolbar visibility from a
    /// saved layout, so call this after each restore.
    void RestoreVisibility();

Q_SIGNALS:
    /// The author chose Cancel or Stop on the notice.
    void StopRequested();
    /// The author chose Restart to replay the same accepted snapshot.
    void RestartRequested();
    /// The author chose Play With Latest Edits to prepare a replacement snapshot.
    void PlayWithLatestRequested();
    /// The notice finished updating, including dismissal on cancellation, failure or Stop.
    void StageShown(PlayProgressStage stage, bool isInViewport);

private:
    QLabel* mText;
    QLabel* mUnsavedBadge;
    QLabel* mNote;
    QProgressBar* mBusy;
    QPushButton* mRestart;
    QPushButton* mPlayLatest;
    QPushButton* mStop;
    PlaySkyControls* mSkyControls;
    PlayProgressStage mStage = PlayProgressStage::Hidden;
    bool mIsUnsaved = false;
    bool mIsReplacementBusy = false;
};
} // namespace ludus::editor
