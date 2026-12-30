#pragma once

#include "internal/game_controller.h"
#include "internal/human_pictures.h"
#include "internal/world_human.h"

#include <ludus/foundation/base/types.h>
#include <ludus/foundation/containers/static_array.hpp>

#include <QDialog>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QPointer>
#include <QString>
#include <QStringList>
#include <QTimer>

QT_BEGIN_NAMESPACE
class QComboBox;
class QLabel;
class QListWidget;
class QMessageBox;
class QTabBar;
class QToolButton;
QT_END_NAMESPACE

namespace ludus::editor
{
/// What a person can do in the hair picker. The keyboard and the controller both give these commands, so neither can do
/// more than the other.
enum class HumanPickerCommand : foundation::uint8
{
    Left,
    Right,
    Up,
    Down,
    /// Take the style under the cursor, or press the marked button of a question.
    Choose,
    PreviousRegion,
    NextRegion,
    PreviousDye,
    NextDye,
    ToggleLock,
    Reroll,
    Undo,
    Redo,
    /// Leave a question unanswered, or close the picker.
    Close,
};

/// Pictures of every style of a hair region on one Generated Human. Styles stay selectable by name while their pictures
/// are made or when one cannot be. Like the Properties panel, the picker only asks: the workspace commits a choice and
/// answers with SetHuman.
class WorldHumanPicker final : public QDialog
{
    Q_OBJECT
public:
    /// @param person Entity key of the human.
    WorldHumanPicker(QWidget& inoutParent, const QString& projectRoot, const QString& person);
    [[nodiscard]] LUDUS_INLINE const QString& GetPerson() const noexcept
    {
        return mPerson;
    }
    /// Show a committed component. The cursor stays on its style, and pictures that no longer match are made again
    /// while the earlier ones stay visible.
    void SetHuman(const QJsonObject& human);
    /// Show why the last choice was not applied; empty hides it.
    void ShowError(const QString& message);
    void Execute(HumanPickerCommand command);
    /// Act on a controller reading, as the picker does on its own while its window has the input.
    /// @param elapsedMilliseconds Time since the previous reading.
    void AdvanceController(const ControllerState& state, foundation::int64 elapsedMilliseconds);
    /// Whether every picture of the shown region is finished.
    [[nodiscard]] bool HasEveryPicture() const;
Q_SIGNALS:
    /// A component to commit as one undo step.
    void HumanRequested(const QJsonObject& human);
    void UndoRequested();
    void RedoRequested();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;
    /// Files may have been edited in another program while the picker was not active.
    void changeEvent(QEvent* event) override;

private:
    /// A style of the shown region; the first one is None.
    struct Entry final
    {
        QString Style;
        HumanHairProposal Proposal;
        HumanPictureRequest Picture;
        QString PictureNote;
    };
    /// Read the library again when a file of the human changed since the pictures were asked for.
    void refreshFiles();
    void showRegion();
    void showEntry(foundation::int32 row);
    void showDetails();
    void showControls();
    void showHint(bool hasController);
    void choose();
    void changeDye(foundation::int32 step);
    void toggleLock();
    void reroll();
    void request(const HumanRecipe& recipe);
    void pollController();
    [[nodiscard]] bool executeInQuestion(HumanPickerCommand command);
    [[nodiscard]] HumanHairPick& getPick() noexcept;

    QString mProjectRoot;
    QString mPerson;
    HumanRecipe mRecipe;
    HumanHairLibrary mLibrary;
    bool mHasLibrary = false;
    /// DescribeHumanFiles when mLibrary was read.
    QByteArray mFiles;
    QList<Entry> mEntries;
    HumanPictures mPictures;
    QTabBar* mRegions;
    QListWidget* mStyles;
    QLabel* mDetails;
    QLabel* mMessage;
    QLabel* mHint;
    QComboBox* mDye;
    QToolButton* mLock;
    QPointer<QMessageBox> mQuestionOrNull;
    ControllerPresses mPresses;
    QTimer mControllerTimer;
    QElapsedTimer mControllerClock;
};
} // namespace ludus::editor
