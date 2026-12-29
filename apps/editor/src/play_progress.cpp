// The Play notice: the stages built-in World Play passes through before the game takes input, with Cancel, then
// how to control and stop the game. See docs/architecture/playable-world-workflow.md#follow-play-as-it-starts.

#include "internal/play_progress.h"
#include "../../first_person_player/player_bindings.h"
#include "design_tokens.h"
#include "internal/play_sky_controls.h"

#include <ludus/input/key.h>

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QSize>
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

/// A wrapping text label for a toolbar row: it is as tall as its text needs at its current width, and no taller.
///
/// A word-wrapped QLabel reports a minimum height for its narrowest width, one word to a line, and a toolbar row
/// takes that as its height. The stage text then made the notice a band of about 40 lines. A toolbar does not ask
/// a widget for its height at a given width, so this label turns the wrapped height into its size hint and asks
/// the toolbar for a new height only when a resize changes the line count.
class NoticeTextLabel final : public QLabel
{
public:
    explicit NoticeTextLabel(QWidget* parent) : QLabel(parent)
    {
        setWordWrap(true);
        // The row gives the label its width; its words never ask for more.
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }

    [[nodiscard]] bool hasHeightForWidth() const override
    {
        return false;
    }

    [[nodiscard]] QSize sizeHint() const override
    {
        return QSize(0, wrappedHeight());
    }

    [[nodiscard]] QSize minimumSizeHint() const override
    {
        return QSize(0, wrappedHeight());
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QLabel::resizeEvent(event);
        const int height = wrappedHeight();
        if (height != mWrappedHeight)
        {
            mWrappedHeight = height;
            updateGeometry();
        }
    }

private:
    /// The height of the text wrapped to the label's width; one line before the label has a width.
    [[nodiscard]] int wrappedHeight() const
    {
        const int line = fontMetrics().lineSpacing() + contentsMargins().top() + contentsMargins().bottom();
        return width() > 0 && text().isEmpty() == false ? qMax(line, QLabel::heightForWidth(width())) : line;
    }

    int mWrappedHeight = 0;
};
} // namespace

bool IsPlayWaitStage(PlayProgressStage stage) noexcept
{
    return stage == PlayProgressStage::SavingWorld || stage == PlayProgressStage::WaitingForViewport ||
           stage == PlayProgressStage::CheckingSpawn;
}

QString DescribePlayControls(bool isInViewport)
{
    using namespace first_person::bindings;
    const auto label = [](input::Key key) {
        const QString physical = QString::fromLatin1(input::DebugLabel(key));
        return physical.startsWith(QStringLiteral("Key")) == true ? physical.sliced(QStringLiteral("Key").size())
                                                                  : physical;
    };
    const QString movement = label(FORWARD) + label(LEFT) + label(BACKWARD) + label(RIGHT);
    const QString look = isInViewport == true ? QStringLiteral("the mouse looks around")
                                              : QStringLiteral("%1 turns on mouse look").arg(label(CAPTURE));
    return QStringLiteral("%1 moves, %2 jumps and %3.").arg(movement, label(JUMP), look);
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
                       ? QStringLiteral("Playing %1 in the viewport. Click the viewport, then %2 Shift+F1 gives the "
                                        "pointer and keyboard back to the editor; Stop or Shift+F6 ends the game.")
                             .arg(world, DescribePlayControls(true))
                       : QStringLiteral("Playing %1 in its own window. Click the game window, then %2 %3 gives the "
                                        "pointer back. Stop here, or Shift+F6 in the editor, ends the game.")
                             .arg(world,
                                  DescribePlayControls(false),
                                  QString::fromLatin1(input::DebugLabel(first_person::bindings::RELEASE)));
    }
    return {};
}

PlayProgressNotice::PlayProgressNotice(QWidget* parent)
    : QToolBar(QStringLiteral("Play progress"), parent), mText(new NoticeTextLabel(this)),
      mUnsavedBadge(new QLabel(QStringLiteral("Playing unsaved edits"), this)), mNote(new NoticeTextLabel(this)),
      mBusy(new QProgressBar(this)), mRestart(new QPushButton(QStringLiteral("Restart"), this)),
      mPlayLatest(new QPushButton(QStringLiteral("Play With Latest Edits"), this)),
      mStop(new QPushButton(QStringLiteral("Cancel"), this)), mSkyControls(new PlaySkyControls(this))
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
    mUnsavedBadge->setParent(row);
    mUnsavedBadge->setObjectName(QStringLiteral("playProgressUnsaved"));
    mUnsavedBadge->setTextFormat(Qt::PlainText);
    mUnsavedBadge->setProperty("visualRole", QStringLiteral("warning"));
    mUnsavedBadge->setToolTip(QStringLiteral("This Play session started from applied World edits that have not been "
                                             "saved to disk yet. The World file stays unchanged."));
    QFont badgeFont = mUnsavedBadge->font();
    badgeFont.setBold(true);
    mUnsavedBadge->setFont(badgeFont);
    mUnsavedBadge->hide();
    mNote->setParent(row);
    mNote->setObjectName(QStringLiteral("playProgressNote"));
    mNote->setTextFormat(Qt::PlainText);
    mNote->hide();
    QVBoxLayout* text = new QVBoxLayout;
    text->setContentsMargins(0, 0, 0, 0);
    text->addWidget(mText);
    text->addWidget(mNote);
    layout->addLayout(text, 1);
    layout->addWidget(mUnsavedBadge);
    mBusy->setParent(row);
    mBusy->setObjectName(QStringLiteral("playProgressBusy"));
    mBusy->setTextVisible(false);
    // No stage reports a fraction, so the bar only shows that Play is working.
    mBusy->setRange(0, 0);
    mBusy->setFixedSize(BUSY_WIDTH, BUSY_HEIGHT);
    layout->addWidget(mBusy);
    mRestart->setParent(row);
    mRestart->setObjectName(QStringLiteral("playProgressRestart"));
    mRestart->setToolTip(QStringLiteral("Restart this session from the same accepted World snapshot."));
    mRestart->hide();
    layout->addWidget(mRestart);
    mPlayLatest->setParent(row);
    mPlayLatest->setObjectName(QStringLiteral("playProgressPlayLatest"));
    mPlayLatest->setToolTip(QStringLiteral("Prepare a replacement from the latest applied World edits. Keeps this "
                                           "session running if preparation fails."));
    mPlayLatest->hide();
    layout->addWidget(mPlayLatest);
    mStop->setParent(row);
    mStop->setObjectName(QStringLiteral("playProgressStop"));
    layout->addWidget(mStop);
    QWidget* content = new QWidget(this);
    content->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QVBoxLayout* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->addWidget(row);
    contentLayout->addWidget(mSkyControls);
    addWidget(content);
    connect(mRestart, &QPushButton::clicked, this, &PlayProgressNotice::RestartRequested);
    connect(mPlayLatest, &QPushButton::clicked, this, &PlayProgressNotice::PlayWithLatestRequested);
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
        mIsUnsaved = false;
        mIsReplacementBusy = false;
        mText->clear();
        mUnsavedBadge->hide();
        mRestart->hide();
        mPlayLatest->hide();
        mPlayLatest->setEnabled(true);
        mSkyControls->End();
        hide();
        Q_EMIT StageShown(stage, isInViewport);
        return;
    }
    const bool isControllable = stage == PlayProgressStage::Controllable;
    mSkyControls->SetControllable(isControllable);
    mText->setText(DescribePlayProgress(stage, world, spawn, isInViewport));
    mUnsavedBadge->setVisible(mIsUnsaved == true && IsPlayWaitStage(stage) == false);
    mRestart->setVisible(isControllable == true);
    mPlayLatest->setVisible(isControllable == true);
    mPlayLatest->setEnabled(mIsReplacementBusy == false);
    mBusy->setVisible(isControllable == false || mIsReplacementBusy == true);
    mStop->setText(isControllable == true ? QStringLiteral("Stop") : QStringLiteral("Cancel"));
    mStop->setToolTip(isControllable == true
                          ? QStringLiteral("Close the game and return to the editor view (Shift+F6).")
                          : QStringLiteral("Stop starting the game and return to the editor view (Shift+F6). Cancel "
                                           "writes nothing; a World save that has already begun still finishes."));
    show();
    Q_EMIT StageShown(stage, isInViewport);
}

void PlayProgressNotice::SetUnsavedEdits(bool isUnsaved)
{
    mIsUnsaved = isUnsaved;
    mUnsavedBadge->setVisible(mIsUnsaved == true && mStage != PlayProgressStage::Hidden &&
                              IsPlayWaitStage(mStage) == false);
}

bool PlayProgressNotice::IsShowingUnsavedEdits() const noexcept
{
    return mIsUnsaved == true && mStage != PlayProgressStage::Hidden && IsPlayWaitStage(mStage) == false;
}

void PlayProgressNotice::SetReplacementBusy(bool isBusy)
{
    mIsReplacementBusy = isBusy;
    const bool isControllable = mStage == PlayProgressStage::Controllable;
    mPlayLatest->setEnabled(isBusy == false);
    mBusy->setVisible(mStage != PlayProgressStage::Hidden && (isControllable == false || isBusy == true));
}

QString PlayProgressNotice::BeginSessionControls(bool hasSky, bool hasClimate)
{
    return mSkyControls->Begin(hasSky, hasClimate);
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
