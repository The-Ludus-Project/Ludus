#include "internal/play_setup_dialog.h"

#include "internal/playable_world.h"
#include "internal/world_document.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
QString GetRasterRendererText()
{
    return QStringLiteral("Engine Raster");
}

/// The World's display name: its file name without `.world.json`.
QString GetWorldName(const QString& relativeWorld)
{
    QString name = QFileInfo(relativeWorld).fileName();
    name.chop(QStringLiteral(".world.json").size());
    return name.isEmpty() == true ? relativeWorld : name;
}
QString GetPlaySpawnChoiceName(const PlaySpawn& spawn)
{
    return spawn.Name.isEmpty() == true ? QStringLiteral("First Person Player") : spawn.Name;
}

void PopulatePlaySpawnChoices(QComboBox& inoutChoices, const QList<PlaySpawn>& spawns)
{
    inoutChoices.clear();
    QSet<QString> names;
    QSet<QString> repeated;
    for (const PlaySpawn& spawn : spawns)
    {
        const QString name = GetPlaySpawnChoiceName(spawn);
        if (names.contains(name) == true)
        {
            repeated.insert(name);
        }
        names.insert(name);
    }
    for (const PlaySpawn& spawn : spawns)
    {
        const QString name = GetPlaySpawnChoiceName(spawn);
        inoutChoices.addItem(repeated.contains(name) == true ? QStringLiteral("%1 (%2)").arg(name, spawn.Key) : name,
                             spawn.Key);
        inoutChoices.setItemData(inoutChoices.count() - 1, spawn.Key, Qt::ToolTipRole);
    }
}
} // namespace

QString AskForPlaySpawn(QWidget& inoutParent, const QString& world, const QList<PlaySpawn>& spawns)
{
    QDialog dialog(&inoutParent);
    dialog.setObjectName(QStringLiteral("worldPlayChooseSpawn"));
    dialog.setWindowTitle(QStringLiteral("Choose a Player Spawn"));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QLabel* help = new QLabel(QStringLiteral("Choose where to start playing %1.").arg(world), &dialog);
    help->setTextFormat(Qt::PlainText);
    help->setWordWrap(true);
    layout->addWidget(help);
    QComboBox* choices = new QComboBox(&dialog);
    choices->setObjectName(QStringLiteral("worldPlaySpawn"));
    choices->setAccessibleName(QStringLiteral("Player Spawn"));
    choices->setPlaceholderText(QStringLiteral("Select a Player Spawn"));
    PopulatePlaySpawnChoices(*choices, spawns);
    choices->setCurrentIndex(-1);
    layout->addWidget(choices);
    QDialogButtonBox* buttons = new QDialogButtonBox(&dialog);
    QPushButton* cancel = buttons->addButton(QDialogButtonBox::Cancel);
    QPushButton* play = buttons->addButton(QStringLiteral("Play"), QDialogButtonBox::AcceptRole);
    play->setObjectName(QStringLiteral("worldPlayConfirmSpawn"));
    play->setEnabled(false);
    cancel->setDefault(true);
    layout->addWidget(buttons);
    QObject::connect(choices, &QComboBox::currentIndexChanged, &dialog, [play](int index) {
        play->setEnabled(index >= 0);
        play->setDefault(index >= 0);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    choices->setFocus();
    return dialog.exec() == QDialog::Accepted ? choices->currentData().toString() : QString();
}

PlaySetupDialog::PlaySetupDialog(const PlaySetupContext& context,
                                 const PlayStartSettings& saved,
                                 Purpose purpose,
                                 QWidget* parentOrNull)
    : QDialog(parentOrNull), mContext(context), mSaved(saved), mNotice(new QLabel(this)), mWorldLabel(new QLabel(this)),
      mSpawn(new QComboBox(this)), mShowSpawn(new QPushButton(QStringLiteral("Show in World"), this)),
      mRenderer(new QLabel(this)), mUseRaster(new QPushButton(QStringLiteral("Use Raster for Play"), this)),
      mRendererNote(new QLabel(this)), mProblem(new QLabel(this)),
      mPlaceSpawn(new QPushButton(QStringLiteral("Place Player Spawn"), this)),
      mAccept(new QPushButton(purpose == Purpose::Settings ? QStringLiteral("Save") : QStringLiteral("Set Up && Play"),
                              this))
{
    setObjectName(QStringLiteral("playSetup"));
    setWindowTitle(purpose == Purpose::Settings ? QStringLiteral("Play Settings") : QStringLiteral("Set Up Play"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    mNotice->setObjectName(QStringLiteral("playSetupNotice"));
    mNotice->setWordWrap(true);
    mNotice->hide();
    layout->addWidget(mNotice);

    QFormLayout* form = new QFormLayout;
    QHBoxLayout* worldRow = new QHBoxLayout;
    mWorldLabel->setObjectName(QStringLiteral("playSetupWorld"));
    mWorldLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    QPushButton* chooseWorld = new QPushButton(QStringLiteral("Choose World..."), this);
    chooseWorld->setObjectName(QStringLiteral("playSetupChooseWorld"));
    chooseWorld->setAutoDefault(false);
    chooseWorld->setToolTip(QStringLiteral("Choose the saved World the game starts in. It must be in this project."));
    connect(chooseWorld, &QPushButton::clicked, this, &PlaySetupDialog::chooseWorld);
    worldRow->addWidget(mWorldLabel, 1);
    worldRow->addWidget(chooseWorld);
    form->addRow(QStringLiteral("Starting World"), worldRow);

    QLabel* controller = new QLabel(QStringLiteral("First Person"), this);
    controller->setObjectName(QStringLiteral("playSetupController"));
    controller->setToolTip(QStringLiteral("Walk with WASD, look with the mouse and jump with Space. The built-in "
                                          "first-person player is the only controller so far."));
    form->addRow(QStringLiteral("How the player moves"), controller);

    QHBoxLayout* spawnRow = new QHBoxLayout;
    mSpawn->setObjectName(QStringLiteral("playSetupSpawn"));
    mSpawn->setAccessibleName(QStringLiteral("Player Spawn"));
    mSpawn->setPlaceholderText(QStringLiteral("Choose where the player starts"));
    mSpawn->setToolTip(QStringLiteral("A First Person Player in the Starting World. Its Transform is where the "
                                      "game starts and which way the player looks."));
    connect(mSpawn, &QComboBox::currentIndexChanged, this, &PlaySetupDialog::refresh);
    mShowSpawn->setObjectName(QStringLiteral("playSetupShowSpawn"));
    mShowSpawn->setAutoDefault(false);
    mShowSpawn->setToolTip(QStringLiteral("Open the Starting World and select this spawn, so you can see where "
                                          "the player starts. This dialog stays open."));
    connect(mShowSpawn, &QPushButton::clicked, this, [this]() {
        const QString spawn = mSpawn->currentData().toString();
        if (spawn.isEmpty() == false)
        {
            Q_EMIT ShowSpawnRequested(mWorld, spawn);
        }
    });
    spawnRow->addWidget(mSpawn, 1);
    spawnRow->addWidget(mShowSpawn);
    form->addRow(QStringLiteral("Player Spawn"), spawnRow);

    mRenderer->setObjectName(QStringLiteral("playSetupRenderer"));
    mRenderer->setText(GetRasterRendererText());
    mRenderer->setWordWrap(true);
    mRenderer->setToolTip(QStringLiteral("The built-in player draws with the engine Raster configuration: material "
                                         "maps, analytic lights, shadows and static Atmosphere. The project's own "
                                         "render graph is not replaced."));
    mUseRaster->setObjectName(QStringLiteral("playSetupUseRaster"));
    mUseRaster->setAutoDefault(false);
    mUseRaster->setToolTip(QStringLiteral("Play the game with Engine Raster, the renderer the built-in player draws. "
                                          "The project's render graph and Worlds are not changed."));
    mUseRaster->hide();
    connect(mUseRaster, &QPushButton::clicked, this, &PlaySetupDialog::useRaster);
    mRendererNote->setObjectName(QStringLiteral("playSetupRendererNote"));
    mRendererNote->setWordWrap(true);
    mRendererNote->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mRendererNote->hide();
    QHBoxLayout* rendererRow = new QHBoxLayout;
    rendererRow->addWidget(mRenderer, 1);
    rendererRow->addWidget(mUseRaster, 0, Qt::AlignTop);
    QVBoxLayout* rendererColumn = new QVBoxLayout;
    rendererColumn->addLayout(rendererRow);
    rendererColumn->addWidget(mRendererNote);
    form->addRow(QStringLiteral("Renderer"), rendererColumn);
    layout->addLayout(form);

    QHBoxLayout* problemRow = new QHBoxLayout;
    mProblem->setObjectName(QStringLiteral("playSetupProblem"));
    mProblem->setWordWrap(true);
    mProblem->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mPlaceSpawn->setObjectName(QStringLiteral("playSetupPlaceSpawn"));
    mPlaceSpawn->setAutoDefault(false);
    mPlaceSpawn->setToolTip(QStringLiteral("Open the Starting World and add a First Person Player as an undoable "
                                           "edit. Move it where the game should start and save the World."));
    connect(mPlaceSpawn, &QPushButton::clicked, this, [this]() {
        mOutcome = PlaySetupOutcome::PlaceSpawn;
        done(QDialog::Rejected);
    });
    problemRow->addWidget(mProblem, 1);
    problemRow->addWidget(mPlaceSpawn, 0, Qt::AlignTop);
    layout->addLayout(problemRow);

    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
    buttons->addButton(mAccept, QDialogButtonBox::AcceptRole);
    mAccept->setObjectName(QStringLiteral("playSetupAccept"));
    mAccept->setDefault(true);
    mAccept->setToolTip(QStringLiteral("Save these choices in %1 beside the project file, so Play and Release "
                                       "start the same World. Play Settings... in the Play menu changes them.")
                            .arg(QString::fromLatin1(PLAY_START_FILE_NAME)));
    connect(buttons, &QDialogButtonBox::accepted, this, &PlaySetupDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    layout->addWidget(buttons);

    SetWorld(saved.World.isEmpty() == false ? saved.World : context.OpenWorld);
}

void PlaySetupDialog::SetWorld(const QString& relativeWorld)
{
    mWorld = relativeWorld;
    mWorldName = GetWorldName(relativeWorld);
    mLoadError.clear();
    mIsBuiltInWorld = false;
    mSpawns.clear();
    mOmissions.clear();
    if (relativeWorld.isEmpty() == true)
    {
        mWorldName.clear();
    }
    else if (IsValidPlayStartWorld(relativeWorld) == false)
    {
        mLoadError = QStringLiteral("Choose a .world.json file inside this project.");
    }
    else
    {
        WorldDocument world;
        QString error;
        if (LoadSavedProjectWorld(mContext.Root, relativeWorld, world, error) == false)
        {
            mLoadError = QStringLiteral("Cannot read the saved %1: %2 Choose another World or repair this one.")
                             .arg(mWorldName, error);
        }
        else
        {
            mIsBuiltInWorld = world.HasBuiltInSchema();
            mSpawns = CollectPlaySpawns(world);
            if (mIsBuiltInWorld == true)
            {
                mOmissions = CollectRasterPlayOmissions(world);
            }
        }
    }
    const QString preferred =
        ChoosePlaySpawn(mSpawns,
                        relativeWorld == mSaved.World ? mSaved.Spawn : QString(),
                        relativeWorld == mContext.OpenWorld ? mContext.SelectedEntity : QString());
    {
        const QSignalBlocker blocker(mSpawn);
        PopulatePlaySpawnChoices(*mSpawn, mSpawns);
        mSpawn->setCurrentIndex(mSpawn->findData(preferred));
    }
    refresh();
}

void PlaySetupDialog::SetNotice(const QString& notice)
{
    mNotice->setText(notice);
    mNotice->setVisible(notice.isEmpty() == false);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): a renderer name, then the sentence about it.
void PlaySetupDialog::RequireRendererRepair(const QString& requestedRenderer, const QString& problem)
{
    mRendererProblem = problem;
    mRenderer->setText(QStringLiteral("\"%1\" (the built-in player cannot draw it)").arg(requestedRenderer));
    mUseRaster->show();
    refresh();
}

PlayStartSettings PlaySetupDialog::GetSettings() const
{
    return
    {
        .World = mWorld,
        .Controller = PlayController::FirstPerson,
        .Spawn = mSpawn->currentData().toString(),
        .Renderer = PlayRenderer::Raster,
    };
}

bool PlaySetupDialog::CanAccept() const noexcept
{
    return mWorld.isEmpty() == false && mLoadError.isEmpty() == true && mIsBuiltInWorld == true &&
           mSpawn->currentData().toString().isEmpty() == false && mRendererProblem.isEmpty() == true;
}

QString PlaySetupDialog::GetProblemText() const
{
    return mProblem->isHidden() == true ? QString() : mProblem->text();
}

void PlaySetupDialog::chooseWorld()
{
    const QString path = QFileDialog::getOpenFileName(this,
                                                      QStringLiteral("Starting World"),
                                                      mContext.Root,
                                                      QStringLiteral("Worlds (*.world.json)"));
    if (path.isEmpty() == false)
    {
        SetWorld(QDir(mContext.Root).relativeFilePath(path));
    }
}

void PlaySetupDialog::refresh()
{
    mWorldLabel->setText(mWorld.isEmpty() == true ? QStringLiteral("No World chosen")
                                                  : QStringLiteral("%1  (%2)").arg(mWorldName, mWorld));
    QString problem;
    bool canPlaceSpawn = false;
    const QString spawn = mSpawn->currentData().toString();
    if (mWorld.isEmpty() == true)
    {
        problem = QStringLiteral("Choose World... to pick the saved World the game starts in.");
    }
    else if (mLoadError.isEmpty() == false)
    {
        problem = mLoadError;
    }
    else if (mIsBuiltInWorld == false)
    {
        problem = QStringLiteral("%1 uses a project World schema. The built-in first-person player plays default "
                                 "Worlds; choose another World, or set up a custom game launch in Project settings.")
                      .arg(mWorldName);
    }
    else if (mSpawns.isEmpty() == true)
    {
        problem = QStringLiteral("%1 has no First Person Player, so the game has nowhere to start. Place one, move "
                                 "it where the player should stand, save the World and choose Play again.")
                      .arg(mWorldName);
        canPlaceSpawn = true;
    }
    else if (spawn.isEmpty() == true)
    {
        problem = mWorld == mSaved.World && mSaved.Spawn.isEmpty() == false
                      ? QStringLiteral("The saved spawn %1 is no longer in %2. Choose where the player starts.")
                            .arg(mSaved.Spawn, mWorldName)
                      : QStringLiteral("%1 has %2 First Person Players. Choose where the player starts; Show in "
                                       "World selects it in the viewport.")
                            .arg(mWorldName)
                            .arg(mSpawns.size());
    }
    else if (mRendererProblem.isEmpty() == false)
    {
        problem = mRendererProblem;
    }
    else if (mWorld == mContext.OpenWorld && mContext.IsOpenWorldDirty == true)
    {
        // Not a blocker: Play offers to save first. Say so here so the choice is not a surprise.
        problem =
            QStringLiteral("%1 has unsaved changes. Play saves the World first, after you confirm.").arg(mWorldName);
    }
    mProblem->setText(problem);
    mProblem->setVisible(problem.isEmpty() == false);
    const QString note = DescribeRasterPlayOmissions(mWorldName, mOmissions);
    mRendererNote->setText(note);
    mRendererNote->setVisible(note.isEmpty() == false);
    mPlaceSpawn->setVisible(canPlaceSpawn == true);
    mSpawn->setEnabled(mSpawns.isEmpty() == false);
    mShowSpawn->setEnabled(spawn.isEmpty() == false);
    mAccept->setEnabled(CanAccept() == true);
}

void PlaySetupDialog::useRaster()
{
    mRendererProblem.clear();
    mRenderer->setText(GetRasterRendererText());
    mUseRaster->hide();
    refresh();
}

void PlaySetupDialog::save()
{
    if (CanAccept() == false)
    {
        return;
    }
    QString error;
    if (WritePlayStartSettings(mContext.Root, GetSettings(), error) == false)
    {
        mProblem->setText(error);
        mProblem->show();
        return;
    }
    mOutcome = PlaySetupOutcome::Saved;
    accept();
}
} // namespace ludus::editor
