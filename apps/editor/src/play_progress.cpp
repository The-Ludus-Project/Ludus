// The Play notice: the stages built-in World Play passes through before the game takes input, with Cancel, then
// how to control and stop the game. See docs/architecture/playable-world-workflow.md#follow-play-as-it-starts.

#include "internal/play_progress.h"
#include "design_tokens.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QSizePolicy>
#include <QVBoxLayout>
#include <QWidget>

namespace ludus::editor
{
namespace
{
/// The busy indicator's size beside the stage text.
constexpr int BUSY_WIDTH = 120;
constexpr int BUSY_HEIGHT = design::SPACING_SMALL;
} // namespace

bool IsPlayWaitStage(PlayProgressStage stage) noexcept
{
    return stage == PlayProgressStage::SavingWorld || stage == PlayProgressStage::WaitingForViewport ||
           stage == PlayProgressStage::CheckingSpawn;
}

QString DescribePlayProgress(PlayProgressStage stage, const QString& world, const QString& spawn, bool isInViewport)
{
    switch (stage)
    {
        case PlayProgressStage::Hidden:
            return {};
        case PlayProgressStage::SavingWorld:
            return QStringLiteral("Play: saving %1, then starting the saved World...").arg(world);
        case PlayProgressStage::WaitingForViewport:
            return QStringLiteral("Play: starting the %1 viewport so the game can play in it...").arg(world);
        case PlayProgressStage::CheckingSpawn:
            return QStringLiteral("Play: checking that the player can stand at %1 in %2...").arg(spawn, world);
        case PlayProgressStage::PreparingWorld:
            return QStringLiteral("Play: preparing a snapshot of %1 for the player...").arg(world);
        case PlayProgressStage::StartingPlayer:
            return QStringLiteral("Play: starting the first-person player...");
        case PlayProgressStage::WaitingForFirstFrame:
            return isInViewport == true
                       ? QStringLiteral("Play: waiting for the game's first frame in the viewport...")
                       : QStringLiteral("Play: waiting for the game's first frame in its own window...");
        case PlayProgressStage::Controllable:
            return isInViewport == true
                       ? QStringLiteral("Playing %1 in the viewport. Click the viewport, then WASD moves, Space jumps "
                                        "and the mouse looks around. Shift+F1 gives the pointer and keyboard back to "
                                        "the editor; Stop or Shift+F6 ends the game.")
                             .arg(world)
                       : QStringLiteral("Playing %1 in its own window. Click the game window, then WASD moves, Space "
                                        "jumps and Enter turns on mouse look; Escape gives the pointer back. Stop "
                                        "here, or Shift+F6 in the editor, ends the game.")
                             .arg(world);
    }
    return {};
}

PlayProgressNotice::PlayProgressNotice(QWidget* parent)
    : QToolBar(QStringLiteral("Play progress"), parent), mText(new QLabel(this)), mNote(new QLabel(this)),
      mBusy(new QProgressBar(this)), mStop(new QPushButton(QStringLiteral("Cancel"), this))
{
    setObjectName(QStringLiteral("playProgress"));
    setMovable(false);
    setFloatable(false);
    QWidget* row = new QWidget(this);
    row->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QHBoxLayout* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(design::SPACING_SMALL);
    mText->setParent(row);
    mText->setObjectName(QStringLiteral("playProgressText"));
    mText->setTextFormat(Qt::PlainText);
    mText->setWordWrap(true);
    mText->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mNote->setParent(row);
    mNote->setObjectName(QStringLiteral("playProgressNote"));
    mNote->setTextFormat(Qt::PlainText);
    mNote->setWordWrap(true);
    mNote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mNote->hide();
    QVBoxLayout* text = new QVBoxLayout;
    text->setContentsMargins(0, 0, 0, 0);
    text->addWidget(mText);
    text->addWidget(mNote);
    layout->addLayout(text, 1);
    mBusy->setParent(row);
    mBusy->setObjectName(QStringLiteral("playProgressBusy"));
    mBusy->setTextVisible(false);
    // No stage reports a fraction, so the bar only shows that Play is working.
    mBusy->setRange(0, 0);
    mBusy->setFixedSize(BUSY_WIDTH, BUSY_HEIGHT);
    layout->addWidget(mBusy);
    mStop->setParent(row);
    mStop->setObjectName(QStringLiteral("playProgressStop"));
    layout->addWidget(mStop);
    addWidget(row);
    connect(mStop, &QPushButton::clicked, this, &PlayProgressNotice::StopRequested);
    hide();
}

void PlayProgressNotice::ShowStage(PlayProgressStage stage,
                                   const QString& world,
                                   const QString& spawn,
                                   bool isInViewport)
{
    mStage = stage;
    if (stage == PlayProgressStage::Hidden)
    {
        mText->clear();
        hide();
        return;
    }
    const bool isControllable = stage == PlayProgressStage::Controllable;
    mText->setText(DescribePlayProgress(stage, world, spawn, isInViewport));
    mBusy->setVisible(isControllable == false);
    mStop->setText(isControllable == true ? QStringLiteral("Stop") : QStringLiteral("Cancel"));
    mStop->setToolTip(isControllable == true
                          ? QStringLiteral("Close the game and return to the editor view (Shift+F6).")
                          : QStringLiteral("Stop starting the game and return to the editor view (Shift+F6). Cancel "
                                           "writes nothing; a World save that has already begun still finishes."));
    show();
}

void PlayProgressNotice::SetNote(const QString& note)
{
    mNote->setText(note);
    mNote->setVisible(note.isEmpty() == false);
}

QString PlayProgressNotice::GetNote() const
{
    return mNote->text();
}

PlayProgressStage PlayProgressNotice::GetStage() const noexcept
{
    return mStage;
}

void PlayProgressNotice::RestoreVisibility()
{
    setVisible(mStage != PlayProgressStage::Hidden);
}
} // namespace ludus::editor
