#include "internal/world_human_panel.h"
#include "internal/biome_files.h"
#include "internal/editor_icons.h"
#include "internal/inspector_fields.h"
#include "internal/inspector_section.h"
#include "internal/world_human_files.h"
#include "internal/world_human_repair.h"

#include <ludus/foundation/containers/static_array.hpp>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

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
/// Keyboard steps of a slider that come this close together are one change.
constexpr int32 SLIDER_SETTLE_MILLISECONDS = 300;
/// Smallest change of a control by its slider; the field takes finer numbers.
constexpr float64 CONTROL_STEP = 0.01;
/// Object names by which HasDraft finds an open question and the timer that collects keyboard steps.
constexpr QLatin1StringView CONFLICT_NAME("humanConflict");
constexpr QLatin1StringView SETTLE_NAME("humanSettle");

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
                              const HumanProposal& proposal,
                              const std::function<void(const HumanRecipe&)>& apply)
{
    const QString question =
        proposal.Repairs.isEmpty() == true
            ? QObject::tr("%1\n\nNothing changed. Unlock the other part or make another choice.").arg(proposal.Problem)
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
    confirm->setObjectName(CONFLICT_NAME);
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
      mCookMessage(MakeMessage(*this, QStringLiteral("humanCookMessage"))), mCookRepairs(new QWidget(this)),
      mPending(new QWidget(this)), mPendingMessage(new QLabel(mPending))
{
    setObjectName(QStringLiteral("worldHumanPanel"));
    QFormLayout* rows = new QFormLayout(this);
    rows->setContentsMargins(0, 0, 0, 0);
    // Each label stays beside its choices: in a narrow panel the lists shorten instead.
    rows->setRowWrapPolicy(QFormLayout::DontWrapRows);
    rows->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    QVBoxLayout* repairs = new QVBoxLayout(mCookRepairs);
    repairs->setContentsMargins(0, 0, 0, 0);
    mPending->hide();
    addFolderRow(*rows);
    QString error;
    const bool hasFolder = mRecipe.Folder.isEmpty() == false;
    const bool isReady =
        hasFolder == true && HumanHairLibrary::Load(mProjectRoot, mRecipe.Folder, mLibrary, error) == true;
    if (isReady == true)
    {
        const bool hasShape = HumanShapeLibrary::Load(mProjectRoot, mRecipe.Folder, mShape, mShapeProblem);
        addRosterRow(*rows);
        if (mShape.HasBody() == true || mRecipe.Build.isEmpty() == false || mRecipe.BuildChanges.isEmpty() == false)
        {
            addShapeRow(*rows, HumanShapePart::Body);
        }
        addShapeRow(*rows, HumanShapePart::Face);
        addAppearanceRow(*rows);
        addHairlineRow(*rows);
        for (usize i = 0; i < HUMAN_HAIR_REGION_COUNT; ++i)
        {
            addRegionRow(*rows, static_cast<HumanHairRegion>(i));
        }
        addHairActions(*rows);
        addStoredProblems(*rows);
        rows->addRow(mMessage);
        rows->addRow(mCookMessage);
        rows->addRow(mCookRepairs);
        if (hasShape == true && mShape.HasBody() == true)
        {
            addShapeControls(*rows, HumanShapePart::Body);
        }
        if (hasShape == true)
        {
            addShapeControls(*rows, HumanShapePart::Face);
        }
        return;
    }
    ShowMessage(*mMessage,
                hasFolder == true
                    ? error
                    : tr("Choose a folder with a human's body, face, surface and hair files to draw this human."));
    rows->addRow(mMessage);
    rows->addRow(mCookMessage);
    rows->addRow(mCookRepairs);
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

void WorldHumanPanel::SetHuman(const QJsonObject& human)
{
    mRecipe = ReadHumanRecipe(human);
}

bool WorldHumanPanel::HasDraft() const
{
    bool hasDraft = findChild<QMessageBox*>(CONFLICT_NAME) != nullptr;
    for (const QLineEdit* field : findChildren<QLineEdit*>())
    {
        hasDraft = hasDraft == true || (field->hasFocus() == true && field->isModified() == true);
    }
    for (const QTimer* settle : findChildren<QTimer*>(SETTLE_NAME))
    {
        hasDraft = hasDraft == true || settle->isActive() == true;
    }
    return hasDraft;
}

void WorldHumanPanel::ShowError(const QString& message)
{
    ShowMessage(*mMessage, message);
}

void WorldHumanPanel::ShowCookError(const QString& message, bool isSearching)
{
    ShowCookRepairs({});
    const QString shown = message.isEmpty() == true
                              ? message
                              : tr("%1 The viewport keeps the last view until this is fixed.").arg(message);
    ShowMessage(*mCookMessage, isSearching == true ? tr("%1 Looking for a repair…").arg(shown) : shown);
}

void WorldHumanPanel::ShowCookRepairs(const HumanProposal& failed)
{
    for (QPushButton* repair : mCookRepairs->findChildren<QPushButton*>())
    {
        delete repair;
    }
    for (qsizetype i = 0; i < failed.Repairs.size(); ++i)
    {
        mCookRepairs->layout()->addWidget(
            makeRepair(*mCookRepairs, QStringLiteral("humanCookRepair%1").arg(i), failed.Recipe, failed.Repairs[i]));
    }
}

void WorldHumanPanel::ShowMemberPending(const QString& name)
{
    mPendingMessage->setText(tr("Choosing %1…").arg(name));
    // Rows that moved up under a held click would take its button from it, so the row stays as a gap until the commit
    // after the click. A form layout drops the space of a hidden row, whatever its size policy says.
    const bool isPending = name.isEmpty() == false;
    const bool isGap =
        isPending == false && mPending->isVisible() == true && QApplication::mouseButtons() != Qt::NoButton;
    mPending->setMinimumHeight(isGap == true ? mPending->height() : 0);
    for (QWidget* content : mPending->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
    {
        content->setVisible(isPending);
    }
    mPending->setVisible(isPending == true || isGap == true);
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

void WorldHumanPanel::addRosterRow(QFormLayout& inoutRows)
{
    const QList<HumanRosterMember> members = ListHumanRosterMembers(mProjectRoot, mRecipe.Folder, mRosterProblem);
    if (members.isEmpty() == true && mRecipe.Roster.isEmpty() == true)
    {
        return;
    }
    const auto makeData = [](const HumanRosterMember& member) { return QStringList{member.Roster, member.Person}; };
    QComboBox* choice = MakeChoice(*this, QStringLiteral("humanRoster"), tr("Roster member"));
    choice->setToolTip(tr("Take the body, face and appearance of a person in the folder's rosters. Hair stays."));
    choice->addItem(tr("None"));
    bool hasOneRoster = true;
    for (const HumanRosterMember& member : members)
    {
        hasOneRoster = hasOneRoster == true && member.Roster == members.first().Roster;
    }
    for (const HumanRosterMember& member : members)
    {
        const QString roster = GetHumanChoiceName(QFileInfo(member.Roster).completeBaseName());
        choice->addItem(hasOneRoster == true ? member.Name : tr("%1 — %2").arg(member.Name, roster), makeData(member));
    }
    int32 previous = 0;
    if (mRecipe.Roster.isEmpty() == false)
    {
        const QStringList stored{mRecipe.Roster, mRecipe.RosterPerson};
        previous = choice->findData(stored);
        if (previous < 0)
        {
            previous = choice->count();
            choice->addItem(tr("Person %1 — missing").arg(mRecipe.RosterPerson), stored);
        }
    }
    choice->setCurrentIndex(previous);
    connect(choice, &QComboBox::activated, this, [this, choice, previous, members](int index) {
        // Until the person is resolved, the list shows the stored one.
        choice->setCurrentIndex(previous);
        if (index == 0)
        {
            HumanRecipe recipe = mRecipe;
            recipe.Roster.clear();
            recipe.RosterPerson.clear();
            request(recipe);
        }
        else if (index <= members.size())
        {
            Q_EMIT MemberRequested(members[index - 1]);
        }
    });
    inoutRows.addRow(tr("Roster member"), choice);

    QHBoxLayout* layout = new QHBoxLayout(mPending);
    layout->setContentsMargins(0, 0, 0, 0);
    mPending->setObjectName(QStringLiteral("humanMemberPending"));
    mPendingMessage->setWordWrap(true);
    mPendingMessage->setTextFormat(Qt::PlainText);
    QPushButton* cancel = new QPushButton(tr("Cancel"), mPending);
    cancel->setObjectName(QStringLiteral("humanCancelMember"));
    connect(cancel, &QPushButton::clicked, this, &WorldHumanPanel::MemberCancelled);
    layout->addWidget(mPendingMessage, 1);
    layout->addWidget(cancel);
    inoutRows.addRow(mPending);
}

void WorldHumanPanel::fillFiles(QComboBox& inoutChoice, const QString& kind, const QString& stored, bool isChanged)
{
    for (const QString& path : ListHumanFiles(mProjectRoot, mRecipe.Folder, kind))
    {
        inoutChoice.addItem(GetHumanChoiceName(QFileInfo(path).completeBaseName()), path);
    }
    SelectStored(inoutChoice, stored, GetHumanChoiceName(QFileInfo(stored).completeBaseName()));
    if (isChanged == true)
    {
        inoutChoice.setItemText(inoutChoice.currentIndex(), tr("%1 — changed").arg(inoutChoice.currentText()));
    }
}

void WorldHumanPanel::addAppearanceRow(QFormLayout& inoutRows)
{
    QComboBox* choice = MakeChoice(*this, QStringLiteral("humanAppearance"), tr("Appearance"));
    fillFiles(*choice, QStringLiteral("appearances"), mRecipe.Appearance, false);
    connect(choice, &QComboBox::activated, this, [this, choice]() {
        HumanRecipe recipe = mRecipe;
        recipe.Appearance = choice->currentData().toString();
        request(recipe);
    });
    inoutRows.addRow(tr("Appearance"), choice);
}

void WorldHumanPanel::addShapeRow(QFormLayout& inoutRows, HumanShapePart part)
{
    const bool isBody = part == HumanShapePart::Body;
    const QString name = isBody == true ? tr("Body") : tr("Face");
    const QString stored = isBody == true ? mRecipe.Build : mRecipe.Face;
    const bool isChanged = (isBody == true ? mRecipe.BuildChanges : mRecipe.FaceChanges).isEmpty() == false;
    QWidget* field = new QWidget(this);
    QHBoxLayout* layout = new QHBoxLayout(field);
    layout->setContentsMargins(0, 0, 0, 0);

    QComboBox* choice =
        MakeChoice(*field, isBody == true ? QStringLiteral("humanBuild") : QStringLiteral("humanFace"), name);
    if (isBody == true)
    {
        choice->addItem(tr("Family's Own"), QString());
    }
    fillFiles(*choice, isBody == true ? QStringLiteral("builds") : QStringLiteral("faces"), stored, isChanged);
    connect(choice, &QComboBox::activated, this, [this, choice, isBody, stored]() {
        const QString file = choice->currentData().toString();
        if (file == stored)
        {
            // The same recipe keeps its changes; the button beside it forgets them.
            return;
        }
        HumanRecipe recipe = mRecipe;
        (isBody == true ? recipe.Build : recipe.Face) = file;
        (isBody == true ? recipe.BuildChanges : recipe.FaceChanges).clear();
        request(recipe);
    });
    layout->addWidget(choice, 1);

    QToolButton* reset = new QToolButton(field);
    reset->setObjectName(isBody == true ? QStringLiteral("humanResetBuild") : QStringLiteral("humanResetFace"));
    reset->setIcon(GetEditorIcon(EditorIcon::Undo));
    reset->setAccessibleName(tr("Forget the changes to the %1").arg(name.toLower()));
    reset->setToolTip(tr("Return every control of the %1 to the value of this recipe.").arg(name.toLower()));
    reset->setVisible(isChanged);
    connect(reset, &QToolButton::clicked, this, [this, isBody]() {
        HumanRecipe recipe = mRecipe;
        (isBody == true ? recipe.BuildChanges : recipe.FaceChanges).clear();
        request(recipe);
    });
    layout->addWidget(reset);
    if (isBody == false)
    {
        layout->addWidget(makeLock(*field, name, name, mRecipe.IsFaceLocked, [](HumanRecipe& outRecipe, bool isLocked) {
            outRecipe.IsFaceLocked = isLocked;
        }));
    }
    inoutRows.addRow(name, field);
}

void WorldHumanPanel::addShapeControls(QFormLayout& inoutRows, HumanShapePart part)
{
    const bool isBody = part == HumanShapePart::Body;
    // A rejected shape still shows what is stored, so that it can be changed back.
    content::procedural::HumanShapeControls resolved;
    HumanProposal problem;
    const bool isResolved = mShape.Resolve(mRecipe, resolved, problem);
    const content::procedural::HumanShapeControls& listed = isResolved == true ? resolved : mShape.GetNeutral();
    const HumanControlValues& changes = isBody == true ? mRecipe.BuildChanges : mRecipe.FaceChanges;
    InspectorSection* section = new InspectorSection(isBody == true ? tr("Body Shape") : tr("Face Shape"),
                                                     isBody == true ? QStringLiteral("generatedHuman/body")
                                                                    : QStringLiteral("generatedHuman/face"),
                                                     this);
    section->setObjectName(isBody == true ? QStringLiteral("humanBodyShape") : QStringLiteral("humanFaceShape"));
    QFormLayout* rows = new QFormLayout(&section->GetFields());
    rows->setContentsMargins(0, 0, 0, 0);
    rows->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    for (const content::procedural::HumanShapeControl& control : isBody == true ? listed.Body : listed.Face)
    {
        const QString id = ToQString(control.Id.View());
        const QString name = GetHumanChoiceName(id);
        const float64 value = changes.value(id, control.Value);
        const QString shown = FormatCompactInspectorNumber(value);
        QLineEdit* field = new QLineEdit(shown, this);
        field->setObjectName(QStringLiteral("humanControl-") + id);
        field->setAccessibleName(name);
        field->setAlignment(Qt::AlignRight);
        QString tip = tr("%1 to %2. 0 is the family's average.")
                          .arg(FormatInspectorNumber(control.Minimum), FormatInspectorNumber(control.Maximum));
        if (control.Measurement.View().empty() == false)
        {
            tip += tr(" The recipe's %1 sets this; a change here replaces it.")
                       .arg(GetHumanChoiceName(ToQString(control.Measurement.View())).toLower());
        }
        field->setToolTip(tip);
        connect(field, &QLineEdit::editingFinished, this, [this, part, control, field, shown]() {
            applyControl(part, control, *field, shown);
        });
        QWidget* row = MakeSliderRow(*field,
                                     MakeSliderMapping(control.Minimum, control.Maximum, CONTROL_STEP, false),
                                     &section->GetFields());
        BoundedSlider* slider = row->findChild<BoundedSlider*>();
        slider->setObjectName(QStringLiteral("humanSlider-") + id);
        QTimer* settle = new QTimer(slider);
        settle->setObjectName(SETTLE_NAME);
        settle->setSingleShot(true);
        settle->setInterval(SLIDER_SETTLE_MILLISECONDS);
        connect(settle, &QTimer::timeout, this, [this, part, control, field, shown]() {
            applyControl(part, control, *field, shown);
        });
        connect(slider, &QSlider::sliderReleased, this, [this, part, control, field, shown]() {
            applyControl(part, control, *field, shown);
        });
        connect(slider, &QSlider::valueChanged, this, [slider, settle]() {
            if (slider->isSliderDown() == false && slider->hasFocus() == true)
            {
                settle->start();
            }
        });
        rows->addRow(name, row);
    }
    inoutRows.addRow(section);
}

void WorldHumanPanel::applyControl(HumanShapePart part,
                                   const content::procedural::HumanShapeControl& control,
                                   QLineEdit& inoutField,
                                   const QString& shown)
{
    const QString text = inoutField.text();
    if (text == shown)
    {
        return;
    }
    bool isNumber = false;
    const float64 value = text.toDouble(&isNumber);
    const HumanProposal proposal = isNumber == true
                                       ? ProposeHumanControl(mShape, mRecipe, part, ToQString(control.Id.View()), value)
                                       : HumanProposal{};
    if (isNumber == true && proposal.Problem.isEmpty() == true)
    {
        request(proposal.Recipe);
        return;
    }
    inoutField.setText(shown);
    if (isNumber == false)
    {
        ShowError(tr("“%1” is not a number. Enter %2 to %3 for %4.")
                      .arg(text,
                           FormatInspectorNumber(control.Minimum),
                           FormatInspectorNumber(control.Maximum),
                           GetHumanChoiceName(ToQString(control.Id.View())).toLower()));
        return;
    }
    static_cast<void>(AskHumanConflict(*this, proposal, [this](const HumanRecipe& recipe) { request(recipe); }));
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

QWidget* WorldHumanPanel::makeLock(QWidget& inoutParent,
                                   const QString& part,
                                   const QString& name,
                                   bool isLocked,
                                   const std::function<void(HumanRecipe&, bool)>& store)
{
    QToolButton* lock = new QToolButton(&inoutParent);
    lock->setObjectName(QStringLiteral("humanLock") + part);
    lock->setAccessibleName(tr("Lock %1").arg(name));
    lock->setIcon(GetEditorIcon(isLocked == true ? EditorIcon::Locked : EditorIcon::Unlocked));
    lock->setCheckable(true);
    lock->setChecked(isLocked);
    lock->setToolTip(isLocked == true ? tr("%1 is locked: no other choice changes it.").arg(name)
                                      : tr("Lock %1 so that no other choice changes it.").arg(name));
    connect(lock, &QToolButton::toggled, this, [this, store](bool isNowLocked) {
        HumanRecipe recipe = mRecipe;
        store(recipe, isNowLocked);
        request(recipe);
    });
    return lock;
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
        const HumanProposal proposal = ProposeHumanStyle(mLibrary, mRecipe, region, id);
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

    QWidget* lock =
        makeLock(*field, REGION_NAMES[index], name, pick.IsLocked, [index](HumanRecipe& outRecipe, bool isLocked) {
            outRecipe.Hair[index].IsLocked = isLocked;
        });
    lock->setEnabled(pick.Style.isEmpty() == false);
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
        const HumanProposal proposal = RerollHumanHair(mLibrary, mRecipe, mPerson);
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

void WorldHumanPanel::addStoredProblems(QFormLayout& inoutRows)
{
    HumanProposal shape;
    content::procedural::HumanShapeControls ignoredControls;
    if (mShapeProblem.isEmpty() == true)
    {
        static_cast<void>(mShape.Resolve(mRecipe, ignoredControls, shape));
    }
    const HumanProposal hair = InspectHumanHair(mLibrary, mRecipe);
    mHasStoredProblem =
        mShapeProblem.isEmpty() == false || shape.Problem.isEmpty() == false || hair.Problem.isEmpty() == false;
    QStringList problems{mShapeProblem, shape.Problem, hair.Problem, mRosterProblem};
    problems.removeAll(QString());
    ShowMessage(*mMessage, problems.join(QLatin1Char('\n')));
    addStoredRepairs(inoutRows, shape);
    addStoredRepairs(inoutRows, hair);
}

void WorldHumanPanel::addStoredRepairs(QFormLayout& inoutRows, const HumanProposal& stored)
{
    for (const HumanRepair& entry : stored.Repairs)
    {
        inoutRows.addRow(
            makeRepair(*this, QStringLiteral("humanStoredRepair%1").arg(mStoredRepairCount), mRecipe, entry));
        ++mStoredRepairCount;
    }
}

QPushButton* WorldHumanPanel::makeRepair(QWidget& inoutParent,
                                         const QString& name,
                                         const HumanRecipe& base,
                                         const HumanRepair& repair)
{
    QPushButton* button = new QPushButton(repair.Action, &inoutParent);
    button->setObjectName(name);
    connect(button, &QPushButton::clicked, this, [this, base, repair]() {
        if (MakeHumanComponent(base) != MakeHumanComponent(mRecipe))
        {
            // The same click ended another edit. The panel that shows it looks for new repairs.
            return;
        }
        HumanProposal question;
        question.Problem = tr("%1?\n\nThis replaces:\n%2\n\nUndo brings the earlier values back.")
                               .arg(repair.Action, DescribeHumanChanges(base, repair.Recipe));
        question.Repairs.append(repair);
        static_cast<void>(AskHumanConflict(*this, question, [this](const HumanRecipe& recipe) { request(recipe); }));
    });
    return button;
}

void WorldHumanPanel::apply(const HumanProposal& proposal, QComboBox& inoutChoice, int previousIndex)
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
    mRecipe = recipe;
    Q_EMIT HumanRequested(MakeHumanComponent(recipe));
}
} // namespace ludus::editor
