#include "internal/world_human_picker.h"
#include "internal/editor_icons.h"
#include "internal/world_human_cook.h"
#include "internal/world_human_panel.h"

#include <QAbstractButton>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTabBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <optional>

namespace ludus::editor
{
using namespace foundation;
using content::procedural::HUMAN_HAIR_REGION_COUNT;
using content::procedural::HumanHairDye;
using content::procedural::HumanHairRegion;

namespace
{
/// Logical pixels.
constexpr int32 PICTURE_SIDE = 144;
constexpr int32 CELL_WIDTH = 168;
constexpr int32 CELL_HEIGHT = 196;
constexpr int32 PICKER_WIDTH = 760;
constexpr int32 PICKER_HEIGHT = 560;
/// Behind every picture, in a light and in a dark theme: black and blonde hair both stand out from it.
constexpr QColor BACKDROP{150, 155, 162}; // ludus-style: magic-number sRGB codes of one colour
/// About one reading per displayed frame.
constexpr int32 CONTROLLER_INTERVAL_MILLISECONDS = 16;

struct ControllerBinding final
{
    ControllerButton Button;
    HumanPickerCommand Command;
};
constexpr StaticArray<ControllerBinding, CONTROLLER_BUTTON_COUNT> CONTROLLER_BINDINGS{
    {{ControllerButton::Up, HumanPickerCommand::Up},
     {ControllerButton::Down, HumanPickerCommand::Down},
     {ControllerButton::Left, HumanPickerCommand::Left},
     {ControllerButton::Right, HumanPickerCommand::Right},
     {ControllerButton::South, HumanPickerCommand::Choose},
     {ControllerButton::East, HumanPickerCommand::Close},
     {ControllerButton::West, HumanPickerCommand::Reroll},
     {ControllerButton::North, HumanPickerCommand::ToggleLock},
     {ControllerButton::LeftShoulder, HumanPickerCommand::PreviousRegion},
     {ControllerButton::RightShoulder, HumanPickerCommand::NextRegion},
     {ControllerButton::LeftTrigger, HumanPickerCommand::PreviousDye},
     {ControllerButton::RightTrigger, HumanPickerCommand::NextDye},
     {ControllerButton::Options, HumanPickerCommand::Undo},
     {ControllerButton::Menu, HumanPickerCommand::Redo}}};

/// The command of a key pressed in the pictures. Arrow keys, Escape and the undo shortcuts keep Qt's own handling.
std::optional<HumanPickerCommand> FindKeyCommand(const QKeyEvent& event)
{
    const Qt::KeyboardModifiers modifiers = event.modifiers() & ~Qt::KeypadModifier;
    if (modifiers == Qt::ShiftModifier && event.key() == Qt::Key_D)
    {
        return HumanPickerCommand::PreviousDye;
    }
    if (modifiers != Qt::NoModifier)
    {
        return std::nullopt;
    }
    switch (event.key())
    {
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space:
            return HumanPickerCommand::Choose;
        case Qt::Key_PageUp:
            return HumanPickerCommand::PreviousRegion;
        case Qt::Key_PageDown:
            return HumanPickerCommand::NextRegion;
        case Qt::Key_D:
            return HumanPickerCommand::NextDye;
        case Qt::Key_L:
            return HumanPickerCommand::ToggleLock;
        case Qt::Key_R:
            return HumanPickerCommand::Reroll;
        default:
            return std::nullopt;
    }
}

QString ToText(const content::ResourceId& id)
{
    return QString::fromUtf8(id.View().data(), static_cast<qsizetype>(id.View().size()));
}

/// Move the focus to the button beside the marked one as the question shows them, around the ends.
void MarkNextButton(QMessageBox& inoutQuestion, bool isRightward)
{
    const QWidget* markedOrNull = inoutQuestion.focusWidget();
    QAbstractButton* nextOrNull = nullptr;
    QAbstractButton* farthestOrNull = nullptr;
    // Positions grow in the direction of the move.
    const auto getPlace = [isRightward](const QWidget& button) {
        return isRightward == true ? button.x() : -button.x();
    };
    for (QAbstractButton* button : inoutQuestion.buttons())
    {
        if (farthestOrNull == nullptr || getPlace(*button) < getPlace(*farthestOrNull))
        {
            farthestOrNull = button;
        }
        const bool isAhead = markedOrNull != nullptr && getPlace(*button) > getPlace(*markedOrNull);
        if (isAhead == true && (nextOrNull == nullptr || getPlace(*button) < getPlace(*nextOrNull)))
        {
            nextOrNull = button;
        }
    }
    QAbstractButton* targetOrNull = nextOrNull != nullptr ? nextOrNull : farthestOrNull;
    if (targetOrNull != nullptr)
    {
        targetOrNull->setFocus(isRightward == true ? Qt::TabFocusReason : Qt::BacktabFocusReason);
    }
}

QLabel* MakeLabel(QWidget& inoutParent, const QString& name)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}
} // namespace

WorldHumanPicker::WorldHumanPicker(QWidget& inoutParent, const QString& projectRoot, const QString& person)
    : QDialog(&inoutParent, Qt::Tool), mProjectRoot(projectRoot), mPerson(person),
      mPictures(*this, projectRoot, qRound(PICTURE_SIDE * inoutParent.devicePixelRatioF())),
      mRegions(new QTabBar(this)), mStyles(new QListWidget(this)),
      mDetails(MakeLabel(*this, QStringLiteral("humanPickerDetails"))),
      mMessage(MakeLabel(*this, QStringLiteral("humanPickerMessage"))),
      mHint(MakeLabel(*this, QStringLiteral("humanPickerHint"))), mDye(new QComboBox(this)),
      mLock(new QToolButton(this))
{
    setObjectName(QStringLiteral("worldHumanPicker"));
    setAttribute(Qt::WA_DeleteOnClose);
    resize(PICKER_WIDTH, PICKER_HEIGHT);
    mRegions->setObjectName(QStringLiteral("humanPickerRegions"));
    mRegions->setAccessibleName(tr("Hair region"));
    for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
    {
        mRegions->addTab(GetHumanRegionName(static_cast<HumanHairRegion>(i)));
    }
    mStyles->setObjectName(QStringLiteral("humanPickerStyles"));
    mStyles->setAccessibleName(tr("Styles"));
    mStyles->setViewMode(QListView::IconMode);
    mStyles->setMovement(QListView::Static);
    mStyles->setResizeMode(QListView::Adjust);
    mStyles->setWordWrap(true);
    mStyles->setIconSize({PICTURE_SIDE, PICTURE_SIDE});
    mStyles->setGridSize({CELL_WIDTH, CELL_HEIGHT});
    mStyles->installEventFilter(this);
    mDye->setObjectName(QStringLiteral("humanPickerDye"));
    mDye->setAccessibleName(tr("Dye"));
    mLock->setObjectName(QStringLiteral("humanPickerLock"));
    mLock->setCheckable(true);
    QPushButton* rerollButton = new QPushButton(tr("Reroll Unlocked Hair"), this);
    rerollButton->setObjectName(QStringLiteral("humanPickerReroll"));
    rerollButton->setAutoDefault(false);
    rerollButton->setToolTip(tr("Draw another style and dye for every region that has a style and no lock."));

    QHBoxLayout* controls = new QHBoxLayout;
    controls->addWidget(new QLabel(tr("Dye"), this));
    controls->addWidget(mDye);
    controls->addWidget(mLock);
    controls->addStretch(1);
    controls->addWidget(rerollButton);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(mRegions);
    layout->addWidget(mStyles, 1);
    layout->addWidget(mDetails);
    layout->addWidget(mMessage);
    layout->addLayout(controls);
    layout->addWidget(mHint);
    mMessage->hide();
    showHint(false);
    mStyles->setFocus();

    connect(mRegions, &QTabBar::currentChanged, this, [this]() {
        ShowError({});
        refreshFiles();
        showRegion();
    });
    connect(mStyles, &QListWidget::currentRowChanged, this, &WorldHumanPicker::showDetails);
    connect(mStyles, &QListWidget::itemClicked, this, &WorldHumanPicker::choose);
    connect(mDye, &QComboBox::activated, this, [this]() {
        HumanRecipe recipe = mRecipe;
        recipe.Hair[static_cast<usize>(mRegions->currentIndex())].Dye = mDye->currentData().toString();
        request(recipe);
    });
    connect(mLock, &QToolButton::clicked, this, &WorldHumanPicker::toggleLock);
    connect(rerollButton, &QPushButton::clicked, this, &WorldHumanPicker::reroll);
    connect(&mPictures, &HumanPictures::PictureFinished, this, [this](const QByteArray& key) {
        for (qsizetype i = 0; i < mEntries.size(); ++i)
        {
            if (mEntries[i].Picture.MakeKey() == key)
            {
                showEntry(static_cast<int32>(i));
            }
        }
        showDetails();
    });
    mControllerTimer.setInterval(CONTROLLER_INTERVAL_MILLISECONDS);
    connect(&mControllerTimer, &QTimer::timeout, this, &WorldHumanPicker::pollController);
    mControllerClock.start();
    mControllerTimer.start();
}

void WorldHumanPicker::SetHuman(const QJsonObject& human)
{
    mRecipe = ReadHumanRecipe(human);
    ShowError({});
    mFiles.clear();
    refreshFiles();
    showRegion();
}

void WorldHumanPicker::refreshFiles()
{
    // Described before it is read, so that an edit in between is found the next time.
    const QByteArray files = DescribeHumanFiles(mProjectRoot, mRecipe);
    if (files == mFiles)
    {
        return;
    }
    mFiles = files;
    QString error;
    mHasLibrary = HumanHairLibrary::Load(mProjectRoot, mRecipe.Folder, mLibrary, error);
    ShowError(error);
}

void WorldHumanPicker::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() != QEvent::ActivationChange || isActiveWindow() == false)
    {
        return;
    }
    const QByteArray shown = mFiles;
    refreshFiles();
    if (mFiles != shown)
    {
        showRegion();
    }
}

void WorldHumanPicker::ShowError(const QString& message)
{
    mMessage->setText(message);
    mMessage->setVisible(message.isEmpty() == false);
}

bool WorldHumanPicker::HasEveryPicture() const
{
    for (const Entry& entry : mEntries)
    {
        if (mPictures.FindOrNull(entry.Picture.MakeKey()) == nullptr)
        {
            return false;
        }
    }
    return mEntries.isEmpty() == false;
}

HumanHairPick& WorldHumanPicker::getPick() noexcept
{
    return mRecipe.Hair[static_cast<usize>(mRegions->currentIndex())];
}

void WorldHumanPicker::showRegion()
{
    const HumanHairRegion region = static_cast<HumanHairRegion>(mRegions->currentIndex());
    QStringList styles;
    if (mHasLibrary == true)
    {
        styles = QStringList{QString()} + mLibrary.GetStyles(region);
    }
    QStringList shown;
    for (const Entry& entry : mEntries)
    {
        shown.append(entry.Style);
    }
    mEntries.clear();
    QList<HumanPictureRequest> requests;
    for (const QString& style : styles)
    {
        const HumanPictureRecipe picture = MakeHumanPictureRecipe(mLibrary, mRecipe, region, style);
        const Entry entry
        {
            .Style = style,
            .Proposal = ProposeHumanStyle(mLibrary, mRecipe, region, style),
            .Picture = { .Recipe = picture.Recipe, .Region = region, .Files = mFiles },
            .PictureNote = picture.Note,
        };
        mEntries.append(entry);
        requests.append(entry.Picture);
    }
    {
        const QSignalBlocker blocker(mStyles);
        if (shown != styles || mStyles->count() != styles.size())
        {
            // Another region or library: no item, and so no earlier picture, carries over.
            mStyles->clear();
            QPixmap blank(PICTURE_SIDE, PICTURE_SIDE);
            blank.fill(Qt::transparent);
            for (qsizetype i = 0; i < styles.size(); ++i)
            {
                QListWidgetItem* item = new QListWidgetItem(QIcon(blank), QString(), mStyles);
                item->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
                // The second line comes and goes; the cell keeps room for it.
                item->setSizeHint({CELL_WIDTH, CELL_HEIGHT});
            }
        }
        mStyles->setCurrentRow(static_cast<int32>(styles.indexOf(getPick().Style)));
    }
    mPictures.Request(requests);
    for (qsizetype i = 0; i < mEntries.size(); ++i)
    {
        showEntry(static_cast<int32>(i));
    }
    showControls();
    showDetails();
}

void WorldHumanPicker::showEntry(int32 row)
{
    const Entry& entry = mEntries[row];
    QListWidgetItem& item = *mStyles->item(row);
    const HumanPicture* pictureOrNull = mPictures.FindOrNull(entry.Picture.MakeKey());
    if (pictureOrNull != nullptr)
    {
        QPixmap pixmap(PICTURE_SIDE, PICTURE_SIDE);
        pixmap.fill(Qt::transparent);
        if (pictureOrNull->Image.isNull() == false)
        {
            pixmap = QPixmap(pictureOrNull->Image.size());
            pixmap.fill(BACKDROP);
            QPainter(&pixmap).drawImage(0, 0, pictureOrNull->Image);
            pixmap.setDevicePixelRatio(static_cast<qreal>(pictureOrNull->Image.width()) / PICTURE_SIDE);
        }
        QIcon icon(pixmap);
        // Without its own pixmap, a selected picture would be tinted, which changes the dye.
        icon.addPixmap(pixmap, QIcon::Selected);
        item.setIcon(icon);
    }
    const QString name = entry.Style.isEmpty() == true ? tr("None") : GetHumanChoiceName(entry.Style);
    QString state;
    if (entry.Style == getPick().Style)
    {
        state = tr("in use");
    }
    else if (entry.Proposal.Note.isEmpty() == false)
    {
        state = entry.Proposal.Note;
    }
    else if (pictureOrNull == nullptr)
    {
        state = tr("drawing…");
    }
    else if (pictureOrNull->Image.isNull() == true)
    {
        state = tr("no picture");
    }
    item.setText(state.isEmpty() == true ? name : name + u'\n' + state);
}

void WorldHumanPicker::showDetails()
{
    const int32 row = mStyles->currentRow();
    if (row < 0 || row >= mEntries.size())
    {
        mDetails->clear();
        return;
    }
    const Entry& entry = mEntries[row];
    const HumanPicture* pictureOrNull = mPictures.FindOrNull(entry.Picture.MakeKey());
    QStringList sentences{tr("None leaves the region bare.")};
    if (entry.Style.isEmpty() == false)
    {
        const QString name = GetHumanChoiceName(entry.Style);
        sentences = {entry.Style == getPick().Style ? tr("%1 is in use.").arg(name) : name + u'.'};
    }
    if (entry.Style != getPick().Style && entry.Proposal.Problem.isEmpty() == false)
    {
        sentences.append(entry.Proposal.Problem);
    }
    if (pictureOrNull == nullptr)
    {
        sentences.append(tr("Its picture is being drawn."));
    }
    else if (pictureOrNull->Image.isNull() == true)
    {
        sentences.append(tr("It has no picture: %1").arg(pictureOrNull->Problem));
    }
    else if (entry.PictureNote.isEmpty() == false)
    {
        sentences.append(entry.PictureNote);
    }
    mDetails->setText(sentences.join(u' '));
}

void WorldHumanPicker::showControls()
{
    const HumanHairPick& pick = getPick();
    const bool hasStyle = mHasLibrary == true && pick.Style.isEmpty() == false;
    mDye->clear();
    if (mHasLibrary == true)
    {
        for (const HumanHairDye& dye : mLibrary.GetCatalogue().Dyes)
        {
            mDye->addItem(GetHumanChoiceName(ToText(dye.Id)), ToText(dye.Id));
        }
    }
    // A bare region has nothing to dye or lock.
    mDye->setCurrentIndex(hasStyle == true ? mDye->findData(pick.Dye) : -1);
    mDye->setEnabled(hasStyle);
    const QString name = GetHumanRegionName(static_cast<HumanHairRegion>(mRegions->currentIndex()));
    mLock->setEnabled(hasStyle);
    mLock->setChecked(pick.IsLocked);
    mLock->setIcon(GetEditorIcon(pick.IsLocked == true ? EditorIcon::Locked : EditorIcon::Unlocked));
    mLock->setAccessibleName(tr("Lock %1").arg(name));
    mLock->setToolTip(pick.IsLocked == true
                          ? tr("%1 is locked: no reroll and no other choice changes it.").arg(name)
                          : tr("Lock %1 so that no reroll and no other choice changes it.").arg(name));
}

void WorldHumanPicker::showHint(bool hasController)
{
    mHint->setText(
        hasController == true
            ? tr("Direction pad: move · A/✕: choose · LB/RB: region · LT/RT: dye · Y/△: lock · X/□: reroll · "
                 "View/Menu: undo and redo · B/○: close")
            : tr("Arrow keys: move · Return: choose · Page Up/Down: region · D, Shift+D: dye · L: lock · "
                 "R: reroll · Escape: close"));
}

void WorldHumanPicker::Execute(HumanPickerCommand command)
{
    if (executeInQuestion(command) == true)
    {
        return;
    }
    const auto move = [this](Qt::Key key) {
        // The list owns what is beside and below an entry, whichever device asks.
        QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
        QCoreApplication::sendEvent(mStyles, &press);
    };
    const int32 regions = mRegions->count();
    switch (command)
    {
        case HumanPickerCommand::Left:
            move(Qt::Key_Left);
            break;
        case HumanPickerCommand::Right:
            move(Qt::Key_Right);
            break;
        case HumanPickerCommand::Up:
            move(Qt::Key_Up);
            break;
        case HumanPickerCommand::Down:
            move(Qt::Key_Down);
            break;
        case HumanPickerCommand::Choose:
            choose();
            break;
        case HumanPickerCommand::PreviousRegion:
            mRegions->setCurrentIndex((mRegions->currentIndex() + regions - 1) % regions);
            break;
        case HumanPickerCommand::NextRegion:
            mRegions->setCurrentIndex((mRegions->currentIndex() + 1) % regions);
            break;
        case HumanPickerCommand::PreviousDye:
            changeDye(-1);
            break;
        case HumanPickerCommand::NextDye:
            changeDye(1);
            break;
        case HumanPickerCommand::ToggleLock:
            toggleLock();
            break;
        case HumanPickerCommand::Reroll:
            reroll();
            break;
        case HumanPickerCommand::Undo:
            Q_EMIT UndoRequested();
            break;
        case HumanPickerCommand::Redo:
            Q_EMIT RedoRequested();
            break;
        case HumanPickerCommand::Close:
            close();
            break;
    }
}

bool WorldHumanPicker::executeInQuestion(HumanPickerCommand command)
{
    // An answered question closes at once and is deleted later.
    if (mQuestionOrNull == nullptr || mQuestionOrNull->isVisible() == false)
    {
        return false;
    }
    QWidget* markedOrNull = mQuestionOrNull->focusWidget();
    switch (command)
    {
        case HumanPickerCommand::Left:
        case HumanPickerCommand::Up:
            MarkNextButton(*mQuestionOrNull, false);
            break;
        case HumanPickerCommand::Right:
        case HumanPickerCommand::Down:
            MarkNextButton(*mQuestionOrNull, true);
            break;
        case HumanPickerCommand::Choose:
            if (QAbstractButton* buttonOrNull = qobject_cast<QAbstractButton*>(markedOrNull); buttonOrNull != nullptr)
            {
                buttonOrNull->click();
            }
            break;
        case HumanPickerCommand::Close:
            mQuestionOrNull->reject();
            break;
        default:
            // Nothing else applies until the question is answered.
            break;
    }
    return true;
}

void WorldHumanPicker::choose()
{
    const int32 row = mStyles->currentRow();
    if (row < 0 || row >= mEntries.size() || mEntries[row].Style == getPick().Style)
    {
        return;
    }
    const HumanHairProposal proposal = mEntries[row].Proposal;
    if (proposal.Problem.isEmpty() == true)
    {
        request(proposal.Recipe);
        return;
    }
    mQuestionOrNull = &AskHumanConflict(*this, proposal, [this](const HumanRecipe& recipe) { request(recipe); });
}

void WorldHumanPicker::changeDye(int32 step)
{
    if (mDye->isEnabled() == false)
    {
        ShowError(tr("This region is bare. Choose a style before its dye."));
        return;
    }
    const int32 count = mDye->count();
    HumanRecipe recipe = mRecipe;
    recipe.Hair[static_cast<usize>(mRegions->currentIndex())].Dye =
        mDye->itemData((qMax(mDye->currentIndex(), 0) + count + step) % count).toString();
    request(recipe);
}

void WorldHumanPicker::toggleLock()
{
    if (mLock->isEnabled() == false)
    {
        ShowError(tr("This region is bare. Choose a style before you lock it."));
        return;
    }
    HumanRecipe recipe = mRecipe;
    HumanHairPick& pick = recipe.Hair[static_cast<usize>(mRegions->currentIndex())];
    pick.IsLocked = pick.IsLocked == false;
    request(recipe);
}

void WorldHumanPicker::reroll()
{
    if (mHasLibrary == false)
    {
        return;
    }
    const HumanHairProposal proposal = RerollHumanHair(mLibrary, mRecipe, mPerson);
    if (proposal.Problem.isEmpty() == false)
    {
        ShowError(proposal.Problem);
        return;
    }
    request(proposal.Recipe);
}

void WorldHumanPicker::request(const HumanRecipe& recipe)
{
    ShowError({});
    Q_EMIT HumanRequested(MakeHumanComponent(recipe));
    // A refused choice leaves the committed recipe; show its dye and lock again.
    showControls();
}

void WorldHumanPicker::pollController()
{
    const int64 elapsed = mControllerClock.restart();
    const bool hasInput =
        isActiveWindow() == true || (mQuestionOrNull != nullptr && mQuestionOrNull->isActiveWindow() == true);
    if (hasInput == false)
    {
        // What another window was told must not act here.
        mPresses.Reset();
        return;
    }
    AdvanceController(ReadGameController(), elapsed);
}

void WorldHumanPicker::AdvanceController(const ControllerState& state, int64 elapsedMilliseconds)
{
    showHint(state.IsConnected);
    const ControllerButtons pressed = mPresses.Advance(state, elapsedMilliseconds);
    for (const ControllerBinding& binding : CONTROLLER_BINDINGS)
    {
        if (pressed.Has(binding.Button) == true)
        {
            Execute(binding.Command);
        }
    }
}

bool WorldHumanPicker::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == mStyles && (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride))
    {
        const QKeyEvent& key = static_cast<const QKeyEvent&>(*event);
        const std::optional<HumanPickerCommand> command = FindKeyCommand(key);
        if (command.has_value() == true)
        {
            // Claimed first as an override: a tool window otherwise also triggers the main window's shortcuts.
            event->accept();
            if (event->type() == QEvent::KeyPress)
            {
                Execute(*command);
            }
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}
} // namespace ludus::editor
