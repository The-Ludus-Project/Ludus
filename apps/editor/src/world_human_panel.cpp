#include "internal/world_human_panel.h"
#include "internal/editor_icons.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>

namespace ludus::editor
{
using namespace foundation;
using content::procedural::HUMAN_HAIR_REGION_COUNT;
using content::procedural::HumanHairDye;
using content::procedural::HumanHairRegion;

namespace
{
/// Object-name suffixes in HumanHairRegion order.
constexpr StaticArray<QLatin1StringView, HUMAN_HAIR_REGION_COUNT> REGION_NAMES{
    {QLatin1StringView("Hair"), QLatin1StringView("Brows"), QLatin1StringView("Lashes"), QLatin1StringView("Beard")}};
/// Characters a choice shows at least; the list itself is as wide as its longest entry.
constexpr int32 CHOICE_CHARACTERS = 4;

QLabel* MakeMessage(QWidget& inoutParent, const QString& name)
{
    QLabel* label = new QLabel(&inoutParent);
    label->setObjectName(name);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    label->hide();
    return label;
}

QComboBox* MakeChoice(QWidget& inoutParent, const QString& objectName, const QString& accessibleName)
{
    QComboBox* choice = new QComboBox(&inoutParent);
    choice->setObjectName(objectName);
    choice->setAccessibleName(accessibleName);
    choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    choice->setMinimumContentsLength(CHOICE_CHARACTERS);
    return choice;
}

/// Select the stored ID, and keep one that the folder no longer has visible as missing.
void SelectStored(QComboBox& inoutChoice, const QString& id, const QString& name)
{
    int32 index = inoutChoice.findData(id);
    if (index < 0)
    {
        inoutChoice.addItem(QObject::tr("%1 — missing").arg(name), id);
        index = inoutChoice.count() - 1;
    }
    inoutChoice.setCurrentIndex(index);
}

void ShowMessage(QLabel& inoutLabel, const QString& message)
{
    inoutLabel.setText(message);
    inoutLabel.setVisible(message.isEmpty() == false);
}
} // namespace

QMessageBox& AskHumanConflict(QWidget& inoutParent,
                              const HumanHairProposal& proposal,
                              const std::function<void(const HumanRecipe&)>& apply)
{
    const QString question =
        proposal.Repairs.isEmpty() == true
            ? QObject::tr("%1\n\nNothing changed. Unlock the other part or choose another style.").arg(proposal.Problem)
            : proposal.Problem;
    QMessageBox* confirm = new QMessageBox(QMessageBox::Question,
                                           QObject::tr("These parts do not fit together"),
                                           question,
                                           QMessageBox::Cancel,
                                           &inoutParent);
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // A controller moves between the buttons, which the system's own alert does not show.
    confirm->setOption(QMessageBox::Option::DontUseNativeDialog);
#endif
    confirm->setObjectName(QStringLiteral("humanConflict"));
    confirm->setAttribute(Qt::WA_DeleteOnClose);
    confirm->setDefaultButton(QMessageBox::Cancel);
    for (qsizetype i = 0; i < proposal.Repairs.size(); ++i)
    {
        QPushButton* repair = confirm->addButton(proposal.Repairs[i].Action, QMessageBox::AcceptRole);
        repair->setObjectName(QStringLiteral("humanRepair%1").arg(i));
        QObject::connect(repair, &QPushButton::clicked, &inoutParent, [apply, recipe = proposal.Repairs[i].Recipe]() {
            apply(recipe);
        });
    }
    confirm->open();
    return *confirm;
}

WorldHumanPanel::WorldHumanPanel(QWidget& inoutParent,
                                 const QString& projectRoot,
                                 const QString& person,
                                 const QJsonObject& human)
    : QWidget(&inoutParent), mProjectRoot(projectRoot), mPerson(person), mRecipe(ReadHumanRecipe(human)),
      mMessage(MakeMessage(*this, QStringLiteral("humanMessage"))),
      mCookMessage(MakeMessage(*this, QStringLiteral("humanCookMessage")))
{
    setObjectName(QStringLiteral("worldHumanPanel"));
    QFormLayout* rows = new QFormLayout(this);
    rows->setContentsMargins(0, 0, 0, 0);
    // Each label stays beside its choices: in a narrow panel the lists shorten instead.
    rows->setRowWrapPolicy(QFormLayout::DontWrapRows);
    rows->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    addFolderRow(*rows);
    QString error;
    if (mRecipe.Folder.isEmpty() == true)
    {
        ShowMessage(*mMessage, tr("Choose a folder with a human's face, surface and hair files to draw this human."));
    }
    else if (HumanHairLibrary::Load(mProjectRoot, mRecipe.Folder, mLibrary, error) == false)
    {
        ShowMessage(*mMessage, error);
    }
    else
    {
        addFileRow(*rows, tr("Face"), QStringLiteral("faces"), &HumanRecipe::Face);
        addFileRow(*rows, tr("Appearance"), QStringLiteral("appearances"), &HumanRecipe::Appearance);
        addHairlineRow(*rows);
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            addRegionRow(*rows, static_cast<HumanHairRegion>(i));
        }
        addHairActions(*rows);
        addStoredProblem(*rows);
    }
    rows->addRow(mMessage);
    rows->addRow(mCookMessage);
}

QJsonObject WorldHumanPanel::GetHuman() const
{
    return MakeHumanComponent(mRecipe);
}

void WorldHumanPanel::ChooseFolder(const QString& folderPath)
{
    const QString root = QFileInfo(mProjectRoot).canonicalFilePath();
    const QString folder = QDir(root).relativeFilePath(QFileInfo(folderPath).canonicalFilePath());
    if (folder == QStringLiteral("..") || folder.startsWith(QStringLiteral("../")) == true ||
        QDir::isAbsolutePath(folder) == true)
    {
        ShowError(tr("Choose a folder inside this project. Copy the human's folder into %1 first.").arg(root));
        return;
    }
    HumanRecipe recipe;
    QString error;
    if (MakeInitialHumanRecipe(root, folder.isEmpty() == true ? QStringLiteral(".") : folder, recipe, error) == false)
    {
        ShowError(error);
        return;
    }
    request(recipe);
}

void WorldHumanPanel::ShowError(const QString& message)
{
    ShowMessage(*mMessage, message);
}

void WorldHumanPanel::ShowCookError(const QString& message)
{
    ShowMessage(*mCookMessage,
                message.isEmpty() == true
                    ? message
                    : tr("%1 The viewport keeps the last view until this is fixed.").arg(message));
}

void WorldHumanPanel::addFolderRow(QFormLayout& inoutRows)
{
    QPushButton* choose = new QPushButton(tr("Choose Human Folder…"), this);
    choose->setObjectName(QStringLiteral("humanFolder"));
    choose->setToolTip(mRecipe.Folder.isEmpty() == true ? tr("No folder chosen yet.")
                                                        : tr("Project folder: %1").arg(mRecipe.Folder));
    connect(choose, &QPushButton::clicked, this, [this]() {
        const QString start = QDir(mProjectRoot).absoluteFilePath(mRecipe.Folder);
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Choose Human Folder"), start);
        if (folder.isEmpty() == false)
        {
            ChooseFolder(folder);
        }
    });
    inoutRows.addRow(choose);
}

void WorldHumanPanel::addFileRow(QFormLayout& inoutRows,
                                 const QString& label,
                                 const QString& kind,
                                 QString HumanRecipe::* file)
{
    QComboBox* choice = MakeChoice(*this, QStringLiteral("human") + label, label);
    for (const QString& path : ListHumanFiles(mProjectRoot, mRecipe.Folder, kind))
    {
        choice->addItem(GetHumanChoiceName(QFileInfo(path).completeBaseName()), path);
    }
    const QString stored = mRecipe.*file;
    SelectStored(*choice, stored, GetHumanChoiceName(QFileInfo(stored).completeBaseName()));
    connect(choice, &QComboBox::activated, this, [this, choice, file]() {
        HumanRecipe recipe = mRecipe;
        recipe.*file = choice->currentData().toString();
        request(recipe);
    });
    inoutRows.addRow(label, choice);
}

void WorldHumanPanel::addHairlineRow(QFormLayout& inoutRows)
{
    QComboBox* choice = MakeChoice(*this, QStringLiteral("humanHairline"), tr("Hairline"));
    for (const content::ResourceId& hairline : mLibrary.GetCatalogue().Hairlines)
    {
        const QString id = QString::fromUtf8(hairline.View().data(), static_cast<qsizetype>(hairline.View().size()));
        choice->addItem(GetHumanChoiceName(id), id);
    }
    SelectStored(*choice, mRecipe.Hairline, GetHumanChoiceName(mRecipe.Hairline));
    connect(choice, &QComboBox::activated, this, [this, choice, previous = choice->currentIndex()]() {
        apply(ProposeHumanHairline(mLibrary, mRecipe, choice->currentData().toString()), *choice, previous);
    });
    inoutRows.addRow(tr("Hairline"), choice);
}

QComboBox* WorldHumanPanel::makeDyeChoice(QWidget& inoutParent, HumanHairRegion region)
{
    const usize index = static_cast<usize>(region);
    const HumanHairPick& pick = mRecipe.Hair[index];
    QComboBox* dye = MakeChoice(inoutParent,
                                QStringLiteral("humanDye") + REGION_NAMES[index],
                                tr("%1 dye").arg(GetHumanRegionName(region)));
    for (const HumanHairDye& entry : mLibrary.GetCatalogue().Dyes)
    {
        const QString id = QString::fromUtf8(entry.Id.View().data(), static_cast<qsizetype>(entry.Id.View().size()));
        dye->addItem(GetHumanChoiceName(id), id);
    }
    if (pick.Style.isEmpty() == true)
    {
        // A bare region has nothing to dye.
        dye->setEnabled(false);
        dye->setCurrentIndex(-1);
        return dye;
    }
    SelectStored(*dye, pick.Dye, GetHumanChoiceName(pick.Dye));
    connect(dye, &QComboBox::activated, this, [this, dye, index]() {
        HumanRecipe recipe = mRecipe;
        recipe.Hair[index].Dye = dye->currentData().toString();
        request(recipe);
    });
    return dye;
}

void WorldHumanPanel::addRegionRow(QFormLayout& inoutRows, HumanHairRegion region)
{
    const usize index = static_cast<usize>(region);
    const HumanHairPick& pick = mRecipe.Hair[index];
    const QString name = GetHumanRegionName(region);
    QWidget* field = new QWidget(this);
    QHBoxLayout* layout = new QHBoxLayout(field);
    layout->setContentsMargins(0, 0, 0, 0);

    QComboBox* style = MakeChoice(*field, QStringLiteral("humanStyle") + REGION_NAMES[index], tr("%1 style").arg(name));
    style->addItem(tr("None"), QString());
    for (const QString& id : mLibrary.GetStyles(region))
    {
        const HumanHairProposal proposal = ProposeHumanStyle(mLibrary, mRecipe, region, id);
        const QString text = GetHumanChoiceName(id);
        style->addItem(proposal.Note.isEmpty() == true ? text : tr("%1 — %2").arg(text, proposal.Note), id);
        style->setItemData(style->count() - 1, proposal.Problem, Qt::ToolTipRole);
    }
    SelectStored(*style, pick.Style, GetHumanChoiceName(pick.Style));
    connect(style, &QComboBox::activated, this, [this, style, region, previous = style->currentIndex()]() {
        const QString id = style->currentData().toString();
        if (id != mRecipe.Hair[static_cast<usize>(region)].Style)
        {
            apply(ProposeHumanStyle(mLibrary, mRecipe, region, id), *style, previous);
        }
    });

    QToolButton* lock = new QToolButton(field);
    lock->setObjectName(QStringLiteral("humanLock") + REGION_NAMES[index]);
    lock->setAccessibleName(tr("Lock %1").arg(name));
    lock->setIcon(GetEditorIcon(pick.IsLocked == true ? EditorIcon::Locked : EditorIcon::Unlocked));
    lock->setCheckable(true);
    lock->setChecked(pick.IsLocked);
    lock->setEnabled(pick.Style.isEmpty() == false);
    lock->setToolTip(pick.IsLocked == true ? tr("%1 is locked: no other choice changes it.").arg(name)
                                           : tr("Lock %1 so that no other choice changes it.").arg(name));
    connect(lock, &QToolButton::toggled, this, [this, index](bool isLocked) {
        HumanRecipe recipe = mRecipe;
        recipe.Hair[index].IsLocked = isLocked;
        request(recipe);
    });
    layout->addWidget(style, 1);
    layout->addWidget(makeDyeChoice(*field, region), 1);
    layout->addWidget(lock);
    inoutRows.addRow(name, field);
}

void WorldHumanPanel::addHairActions(QFormLayout& inoutRows)
{
    QPushButton* pictures = new QPushButton(tr("Choose Hair from Pictures…"), this);
    pictures->setObjectName(QStringLiteral("humanPictures"));
    pictures->setToolTip(tr("See every style on this human. Works with a mouse, the keyboard or a controller."));
    connect(pictures, &QPushButton::clicked, this, &WorldHumanPanel::PicturesRequested);
    inoutRows.addRow(pictures);
    QPushButton* reroll = new QPushButton(tr("Reroll Unlocked Hair"), this);
    reroll->setObjectName(QStringLiteral("humanReroll"));
    reroll->setToolTip(tr("Draw another style and dye for every region that has a style and no lock."));
    connect(reroll, &QPushButton::clicked, this, [this]() {
        const HumanHairProposal proposal = RerollHumanHair(mLibrary, mRecipe, mPerson);
        if (proposal.Problem.isEmpty() == true)
        {
            request(proposal.Recipe);
        }
        else
        {
            ShowError(proposal.Problem);
        }
    });
    inoutRows.addRow(reroll);
}

void WorldHumanPanel::addStoredProblem(QFormLayout& inoutRows)
{
    const HumanHairProposal stored = InspectHumanHair(mLibrary, mRecipe);
    ShowMessage(*mMessage, stored.Problem);
    for (qsizetype i = 0; i < stored.Repairs.size(); ++i)
    {
        QPushButton* repair = new QPushButton(stored.Repairs[i].Action, this);
        repair->setObjectName(QStringLiteral("humanStoredRepair%1").arg(i));
        connect(repair, &QPushButton::clicked, this, [this, recipe = stored.Repairs[i].Recipe]() { request(recipe); });
        inoutRows.addRow(repair);
    }
}

void WorldHumanPanel::apply(const HumanHairProposal& proposal, QComboBox& inoutChoice, int previousIndex)
{
    if (proposal.Problem.isEmpty() == true)
    {
        request(proposal.Recipe);
        return;
    }
    // The list shows the stored choice again; an accepted repair rebuilds the panel.
    inoutChoice.setCurrentIndex(previousIndex);
    static_cast<void>(AskHumanConflict(*this, proposal, [this](const HumanRecipe& recipe) { request(recipe); }));
}

void WorldHumanPanel::request(const HumanRecipe& recipe)
{
    QTimer::singleShot(0, this, [this, human = MakeHumanComponent(recipe)]() { Q_EMIT HumanRequested(human); });
}
} // namespace ludus::editor
