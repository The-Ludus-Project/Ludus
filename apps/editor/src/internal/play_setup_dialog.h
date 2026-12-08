#pragma once

#include "internal/play_start.h"
#include "internal/playable_world.h"

#include <ludus/foundation/base/core.h>

#include <QDialog>
#include <QList>
#include <QString>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QPushButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Ask for a one-time First Person Player choice. Returns the chosen stable key or empty on cancellation.
/// The caller owns the parent and the spawn list until the modal dialog closes.
[[nodiscard]] QString AskForPlaySpawn(QWidget& inoutParent, const QString& world, const QList<PlaySpawn>& spawns);

/// What the editor knows when it opens Set Up Play.
struct PlaySetupContext final
{
    /// Native path of the project directory that holds `ludus.project.json`.
    QString Root;
    /// Project-relative path of the World open in the World workspace; empty when none is open or it is
    /// outside the project.
    QString OpenWorld;
    /// The entity selected in the open World, preferred as the spawn when it is a First Person Player.
    QString SelectedEntity;
    /// Whether the open World has changes that are not saved; Play uses the saved World.
    bool IsOpenWorldDirty = false;
};

/// Why Set Up Play closed.
enum class PlaySetupOutcome : foundation::uint8
{
    /// Cancel or Escape: nothing was written.
    Cancelled,
    /// The choices were validated and written to `ludus.start.json`.
    Saved,
    /// The Starting World has no First Person Player; the editor should open it and place one.
    PlaceSpawn,
};

/// @brief Set Up Play: choose the project's Starting World, controller, spawn and renderer.
///
/// The dialog reads saved Worlds only; it never edits a World. A choice that cannot start the game shows the
/// reason and its repair in the dialog: choose another World, choose a spawn, or **Place Player Spawn**, which
/// closes the dialog with PlaySetupOutcome::PlaceSpawn so the editor can add one as an undoable World edit.
/// The accept button writes `ludus.start.json` atomically; a failed write stays in the dialog with its cause.
/// GUI thread only.
class PlaySetupDialog final : public QDialog
{
    Q_OBJECT
public:
    /// The button that accepts the choices.
    enum class Purpose : foundation::uint8
    {
        /// Opened by Play in a project without a usable Play start: **Set Up & Play**.
        SetUpAndPlay,
        /// Opened by Play Settings...: **Save**.
        Settings,
    };

    /// @param context The project and open World.
    /// @param saved The project's current Play start; an empty World chooses the open World.
    /// @param purpose Which accept button to show.
    /// @param parentOrNull Owning widget.
    PlaySetupDialog(const PlaySetupContext& context,
                    const PlayStartSettings& saved,
                    Purpose purpose,
                    QWidget* parentOrNull = nullptr);

    /// Choose the Starting World by project-relative path and read its spawns from the saved file.
    /// Choose World... uses this after its file dialog. A World outside the project is refused in the dialog.
    void SetWorld(const QString& relativeWorld);
    /// Show an explanation above the choices, such as why a saved Play start could not be used.
    void SetNotice(const QString& notice);
    /// The saved Play start asked for a renderer the built-in player cannot draw (PlayStartReadStatus::
    /// UnsupportedRenderer). The Renderer row names it with **Use Raster for Play**, and the choices cannot be
    /// accepted until the author chooses that; problem is the explanation ReadPlayStartSettings returned.
    void RequireRendererRepair(const QString& requestedRenderer, const QString& problem);
    /// The choices in the dialog; complete only when CanAccept() is true.
    [[nodiscard]] PlayStartSettings GetSettings() const;
    /// True when the World, spawn and renderer can start the game.
    [[nodiscard]] bool CanAccept() const noexcept;
    /// The current problem and its repair, as the dialog shows it; empty when the choices can start the game.
    [[nodiscard]] QString GetProblemText() const;
    /// Why the dialog closed; Cancelled until it closes another way.
    [[nodiscard]] LUDUS_INLINE PlaySetupOutcome GetOutcome() const noexcept
    {
        return mOutcome;
    }

Q_SIGNALS:
    /// Show in World: open the World in the World workspace and select the spawn there. The dialog stays open.
    void ShowSpawnRequested(const QString& relativeWorld, const QString& spawn);

private:
    void chooseWorld();
    void refresh();
    void save();
    void useRaster();
    PlaySetupContext mContext;
    PlayStartSettings mSaved;
    QString mWorld;
    QString mWorldName;
    QString mLoadError;
    bool mIsBuiltInWorld = false;
    QList<PlaySpawn> mSpawns;
    /// What Engine Raster leaves out of the chosen World, shown under the Renderer row.
    QList<RasterPlayOmission> mOmissions;
    /// Why the saved renderer cannot be used; empty once Raster is chosen or when the saved start used Raster.
    QString mRendererProblem;
    PlaySetupOutcome mOutcome = PlaySetupOutcome::Cancelled;
    QLabel* mNotice;
    QLabel* mWorldLabel;
    QComboBox* mSpawn;
    QPushButton* mShowSpawn;
    QLabel* mRenderer;
    QPushButton* mUseRaster;
    QLabel* mRendererNote;
    QLabel* mProblem;
    QPushButton* mPlaceSpawn;
    QPushButton* mAccept;
};
} // namespace ludus::editor
