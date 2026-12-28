#include "internal/world_data_pages.h"

#include "internal/world_data_world.h"
#include "internal/world_document.h"

#include <ludus/foundation/base/core.h>

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
namespace world_data = runtime::world_data;
using content::identity_records::WorldQueryEnabled;
using content::identity_records::WorldQuerySource;
using foundation::int32;
using foundation::usize;

constexpr int32 MAX_RECORD_CAPACITY = 65536;
constexpr int32 MAX_ELEMENT_BOUND = 1048576;
constexpr int32 LANE_ROLE = Qt::UserRole + 1;
constexpr usize COMPARISON_COUNT = 6;
/// Unit separator, which no provider or operation ID contains.
constexpr char16_t ID_SEPARATOR = u'\x1f';

void SetChoice(QComboBox& inoutBox, const QString& data)
{
    const int32 index = inoutBox.findData(data);
    if (index < 0 && data.isEmpty() == false)
    {
        // Keep a value that the World or graph no longer offers visible instead of silently choosing another.
        inoutBox.addItem(QStringLiteral("%1 (missing)").arg(data), data);
    }
    inoutBox.setCurrentIndex(index < 0 ? inoutBox.findData(data) : index);
}

[[nodiscard]] QLabel* MakeSummary(const QString& name, QWidget* parent)
{
    QLabel* label = new QLabel(parent);
    label->setObjectName(name);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setWordWrap(true);
    return label;
}

[[nodiscard]] QTreeWidget* MakeTable(const QString& name, const QStringList& columns, QWidget* parent)
{
    QTreeWidget* table = new QTreeWidget(parent);
    table->setObjectName(name);
    table->setRootIsDecorated(false);
    table->setUniformRowHeights(true);
    table->setAlternatingRowColors(true);
    table->setHeaderLabels(columns);
    table->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    return table;
}

[[nodiscard]] QString DescribeCounts(const WorldDataSnapshot& snapshot)
{
    return QStringLiteral("Matched sources %1  →  Extracted elements %2  →  Active records %3  →  Capacity %4")
        .arg(snapshot.MatchedCount)
        .arg(snapshot.ExtractedCount)
        .arg(snapshot.ActiveCount)
        .arg(snapshot.Capacity);
}

[[nodiscard]] QString ReadText(foundation::BorrowedView<const char> text)
{
    const QByteArray bytes(text.GetDataOrNull(), static_cast<qsizetype>(text.GetSize()));
    return QString::fromUtf8(bytes.constData());
}

[[nodiscard]] QString ToText(std::string_view text)
{
    return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
}
} // namespace

bool ConfirmWorldDataChange(QWidget& inoutParent, const QString& change, const QString& action)
{
    QMessageBox box(QMessageBox::Question, QStringLiteral("World Data"), change, QMessageBox::Cancel, &inoutParent);
    box.setObjectName(QStringLiteral("worldDataConfirmation"));
    box.setTextFormat(Qt::PlainText);
    QPushButton* apply = box.addButton(action, QMessageBox::AcceptRole);
    apply->setObjectName(QStringLiteral("worldDataConfirmationApply"));
    box.setDefaultButton(QMessageBox::Cancel);
    box.setEscapeButton(QMessageBox::Cancel);
    static_cast<void>(box.exec());
    return box.clickedButton() == apply;
}

void ConnectWorldDataReturn(QWidget& inoutView, const std::function<void()>& action)
{
    for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Enter})
    {
        QShortcut* shortcut = new QShortcut(key, &inoutView);
        shortcut->setContext(Qt::WidgetShortcut);
        QObject::connect(shortcut, &QShortcut::activated, &inoutView, action);
    }
}

WorldDataSelectionPage::WorldDataSelectionPage(WorldDataPageOwner& inoutOwner)
    : mOwner(inoutOwner), mSource(new QComboBox(this)), mComponent(new QComboBox(this)), mTag(new QComboBox(this)),
      mKind(new QComboBox(this)), mEnabled(new QComboBox(this)),
      mExactlyOne(new QCheckBox(QStringLiteral("Exactly one"), this)), mCapacity(new QSpinBox(this)),
      mUseSelection(new QPushButton(QStringLiteral("Use World Selection"), this)),
      mLocate(new QPushButton(QStringLiteral("Locate"), this)),
      mHighlight(new QPushButton(QStringLiteral("Highlight All"), this)),
      mSummary(MakeSummary(QStringLiteral("worldDataMatches"), this)),
      mMembers(MakeTable(QStringLiteral("worldDataMembers"),
                         {QStringLiteral("Matched entity"), QStringLiteral("Stable key")},
                         this))
{
    setObjectName(QStringLiteral("worldDataSelectionPage"));
    mSource->setObjectName(QStringLiteral("worldDataSource"));
    mSource->addItem(QStringLiteral("Every entity with a component"));
    mSource->addItem(QStringLiteral("Listed entities"));
    mComponent->setObjectName(QStringLiteral("worldDataComponent"));
    mTag->setObjectName(QStringLiteral("worldDataTag"));
    mKind->setObjectName(QStringLiteral("worldDataKind"));
    mEnabled->setObjectName(QStringLiteral("worldDataEnabled"));
    mEnabled->addItems({QStringLiteral("Any"), QStringLiteral("Enabled"), QStringLiteral("Disabled")});
    mExactlyOne->setObjectName(QStringLiteral("worldDataExactlyOne"));
    mCapacity->setObjectName(QStringLiteral("worldDataSelectionLimit"));
    mCapacity->setRange(1, static_cast<int32>(WorldDocument::MAX_ENTITIES));
    mCapacity->setKeyboardTracking(false);
    mUseSelection->setObjectName(QStringLiteral("worldDataUseSelection"));
    mUseSelection->setToolTip(QStringLiteral("List the entities selected in the World"));
    mLocate->setObjectName(QStringLiteral("worldDataLocateMember"));
    mHighlight->setObjectName(QStringLiteral("worldDataHighlight"));

    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* form = new QFormLayout;
    layout->addLayout(form);
    QHBoxLayout* source = new QHBoxLayout;
    source->addWidget(mSource, 1);
    source->addWidget(mUseSelection);
    form->addRow(QStringLiteral("Sources"), source);
    form->addRow(QStringLiteral("Component"), mComponent);
    form->addRow(QStringLiteral("Required tag"), mTag);
    form->addRow(QStringLiteral("Kind or shape"), mKind);
    form->addRow(QStringLiteral("State"), mEnabled);
    QHBoxLayout* limit = new QHBoxLayout;
    limit->addWidget(mCapacity);
    limit->addWidget(mExactlyOne);
    limit->addStretch(1);
    form->addRow(QStringLiteral("At most"), limit);
    layout->addWidget(mSummary);
    layout->addWidget(mMembers, 1);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->addWidget(mLocate);
    actions->addWidget(mHighlight);
    actions->addStretch(1);
    layout->addLayout(actions);

    for (QComboBox* box : {mSource, mComponent, mTag, mKind, mEnabled})
    {
        connect(box, &QComboBox::activated, this, [this]() { commit("Edit World Data Selection"); });
    }
    connect(mExactlyOne, &QCheckBox::clicked, this, [this]() { commit("Edit World Data Selection"); });
    connect(mCapacity, &QSpinBox::valueChanged, this, [this]() { commit("Edit World Data Selection"); });
    connect(mUseSelection, &QPushButton::clicked, this, [this]() {
        WorldDataCandidate candidate = mOwner.GetCandidate();
        candidate.Entry.Selection.Source = WorldQuerySource::Entities;
        candidate.Entry.Selection.Entities = mOwner.GetHost().GetSelectedEntities();
        mOwner.CommitCandidate(candidate, "List World Data Entities");
    });
    const auto locate = [this]() {
        QStringList entities;
        for (const QTreeWidgetItem* row : mMembers->selectedItems())
        {
            entities.append(row->data(0, Qt::UserRole).toString());
        }
        mOwner.LocateEntities(entities);
    };
    connect(mLocate, &QPushButton::clicked, this, locate);
    connect(mMembers, &QTreeWidget::itemDoubleClicked, this, locate);
    ConnectWorldDataReturn(*mMembers, locate);
    connect(mHighlight, &QPushButton::clicked, this, [this]() {
        QStringList entities;
        for (int32 row = 0; row < mMembers->topLevelItemCount(); ++row)
        {
            entities.append(mMembers->topLevelItem(row)->data(0, Qt::UserRole).toString());
        }
        mOwner.LocateEntities(entities);
    });
    connect(mMembers, &QTreeWidget::itemSelectionChanged, this, [this]() {
        mLocate->setEnabled(mMembers->selectedItems().isEmpty() == false);
    });
}

void WorldDataSelectionPage::commit(const char* name)
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    WorldDataSelection& selection = candidate.Entry.Selection;
    selection.Source = mSource->currentIndex() == 0 ? WorldQuerySource::Component : WorldQuerySource::Entities;
    const QString component = mComponent->currentData().toString();
    if (component != selection.Component)
    {
        // Kinds belong to their component.
        selection.Kind.clear();
    }
    else
    {
        selection.Kind = mKind->currentData().toString();
    }
    selection.Component = component;
    selection.Tag = mTag->currentData().toString();
    selection.Enabled = static_cast<WorldQueryEnabled>(mEnabled->currentIndex());
    selection.IsExactlyOne = mExactlyOne->isChecked();
    selection.Capacity = mCapacity->value();
    mOwner.CommitCandidate(candidate, name);
}

void WorldDataSelectionPage::Render(const WorldDataView& view)
{
    const WorldDataSelection& selection = view.Candidate.Entry.Selection;
    const bool isList = selection.Source == WorldQuerySource::Entities;
    const QSignalBlocker blockCapacity(mCapacity);
    mSource->setCurrentIndex(isList == true ? 1 : 0);
    mComponent->clear();
    mTag->clear();
    mKind->clear();
    mComponent->addItem(isList == true ? QStringLiteral("Any component") : QStringLiteral("Choose a component"),
                        QString());
    mTag->addItem(QStringLiteral("None"), QString());
    mKind->addItem(QStringLiteral("Any"), QString());
    bool hasEnabled = false;
    const QJsonArray components = view.WorldOrNull == nullptr
                                      ? QJsonArray()
                                      : view.WorldOrNull->GetSchema().value(QStringLiteral("components")).toArray();
    for (const QJsonValue value : components)
    {
        const QJsonObject component = value.toObject();
        const QString id = component.value(QStringLiteral("id")).toString();
        const QString label = component.value(QStringLiteral("label")).toString(id);
        const QJsonArray properties = component.value(QStringLiteral("properties")).toArray();
        // A component without fields is a tag. It can also be the only thing that identifies a source.
        if (properties.isEmpty() == true)
        {
            mTag->addItem(label, id);
        }
        mComponent->addItem(label, id);
        for (const QJsonValue entry : properties)
        {
            const QJsonObject property = entry.toObject();
            const QString name = property.value(QStringLiteral("id")).toString();
            if (id != selection.Component)
            {
                continue;
            }
            hasEnabled = hasEnabled == true || name == QStringLiteral("enabled");
            if (name != QStringLiteral("kind") && name != QStringLiteral("shape"))
            {
                continue;
            }
            for (const QJsonValue choice : property.value(QStringLiteral("choices")).toArray())
            {
                mKind->addItem(choice.toString(), choice.toString());
            }
        }
    }
    SetChoice(*mComponent, selection.Component);
    SetChoice(*mTag, selection.Tag);
    SetChoice(*mKind, selection.Kind);
    mKind->setEnabled(mKind->count() > 1);
    mEnabled->setCurrentIndex(static_cast<int32>(selection.Enabled));
    mEnabled->setEnabled(hasEnabled == true || selection.Enabled != WorldQueryEnabled::Any);
    mExactlyOne->setChecked(selection.IsExactlyOne);
    mCapacity->setValue(selection.Capacity);
    mCapacity->setEnabled(selection.IsExactlyOne == false);

    const WorldDataSnapshot& snapshot = view.Preview.GetSnapshot();
    const bool hasProblem = snapshot.Place == WorldDataProblemPlace::Selection && snapshot.Problem.isEmpty() == false;
    mSummary->setText(
        hasProblem == true ? snapshot.Problem
        : isList == true
            ? QStringLiteral("%1 listed · %2 matched").arg(selection.Entities.size()).arg(snapshot.Matches.size())
            : QStringLiteral("%1 matched").arg(snapshot.Matches.size()));
    mMembers->clear();
    // An explicit list stays visible when an entity in it is missing, so the author can see which one.
    const QStringList members = isList == true && hasProblem == true ? selection.Entities : snapshot.Matches;
    for (const QString& key : members)
    {
        const QString name = view.WorldOrNull == nullptr ? QString() : view.WorldOrNull->GetEntityName(key);
        QTreeWidgetItem* row =
            new QTreeWidgetItem(mMembers, {name.isEmpty() == true ? QStringLiteral("Missing entity") : name, key});
        row->setData(0, Qt::UserRole, key);
    }
    mLocate->setEnabled(false);
    mHighlight->setEnabled(members.isEmpty() == false);
}

WorldDataExtractionPage::WorldDataExtractionPage(WorldDataPageOwner& inoutOwner)
    : mOwner(inoutOwner), mOperation(new QComboBox(this)),
      mCapability(MakeSummary(QStringLiteral("worldDataCapability"), this)), mSpace(new QComboBox(this)),
      mCoverage(new QComboBox(this)), mExactlyOne(new QCheckBox(QStringLiteral("Exactly one element"), this)),
      mMaxElements(new QSpinBox(this)), mElementControls(new QWidget(this)),
      mPredicates(MakeTable(QStringLiteral("worldDataPredicates"),
                            {QStringLiteral("Field"), QStringLiteral("Comparison"), QStringLiteral("Value")},
                            this)),
      mPredicateField(new QComboBox(this)), mPredicateComparison(new QComboBox(this)),
      mPredicateValue(new QLineEdit(this)), mAddPredicate(new QPushButton(QStringLiteral("Add Condition"), this)),
      mRemovePredicate(new QPushButton(QStringLiteral("Remove Condition"), this)),
      mCounts(MakeSummary(QStringLiteral("worldDataCounts"), this))
{
    setObjectName(QStringLiteral("worldDataExtractionPage"));
    mOperation->setObjectName(QStringLiteral("worldDataOperation"));
    mSpace->setObjectName(QStringLiteral("worldDataSpace"));
    mSpace->addItem(QStringLiteral("Local to the source"));
    mSpace->addItem(QStringLiteral("World"));
    mCoverage->setObjectName(QStringLiteral("worldDataCoverage"));
    mCoverage->addItem(QStringLiteral("Complete, or fail"));
    mCoverage->addItem(QStringLiteral("Partial, and count omissions"));
    mExactlyOne->setObjectName(QStringLiteral("worldDataExactlyOneElement"));
    mMaxElements->setObjectName(QStringLiteral("worldDataMaxElements"));
    mMaxElements->setRange(1, MAX_ELEMENT_BOUND);
    mMaxElements->setKeyboardTracking(false);
    mPredicateField->setObjectName(QStringLiteral("worldDataPredicateField"));
    mPredicateComparison->setObjectName(QStringLiteral("worldDataPredicateComparison"));
    for (usize i = 0; i < COMPARISON_COUNT; ++i)
    {
        mPredicateComparison->addItem(DescribeWorldDataComparison(static_cast<world_data::WorldElementComparison>(i)));
    }
    mPredicateValue->setObjectName(QStringLiteral("worldDataPredicateValue"));
    mPredicateValue->setPlaceholderText(QStringLiteral("Number"));
    mAddPredicate->setObjectName(QStringLiteral("worldDataAddPredicate"));
    mRemovePredicate->setObjectName(QStringLiteral("worldDataRemovePredicate"));

    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* operation = new QFormLayout;
    operation->addRow(QStringLiteral("Operation"), mOperation);
    layout->addLayout(operation);
    layout->addWidget(mCapability);
    QVBoxLayout* controls = new QVBoxLayout(mElementControls);
    controls->setContentsMargins(0, 0, 0, 0);
    QFormLayout* form = new QFormLayout;
    form->addRow(QStringLiteral("Target space"), mSpace);
    form->addRow(QStringLiteral("Coverage"), mCoverage);
    QHBoxLayout* bound = new QHBoxLayout;
    bound->addWidget(mMaxElements);
    bound->addWidget(mExactlyOne);
    bound->addStretch(1);
    form->addRow(QStringLiteral("Extract at most"), bound);
    controls->addLayout(form);
    controls->addWidget(new QLabel(QStringLiteral("Keep elements that meet every condition"), mElementControls));
    controls->addWidget(mPredicates, 1);
    QHBoxLayout* predicate = new QHBoxLayout;
    predicate->addWidget(mPredicateField, 1);
    predicate->addWidget(mPredicateComparison);
    predicate->addWidget(mPredicateValue, 1);
    predicate->addWidget(mAddPredicate);
    predicate->addWidget(mRemovePredicate);
    controls->addLayout(predicate);
    layout->addWidget(mElementControls, 1);
    layout->addWidget(mCounts);
    layout->addStretch(0);

    connect(mOperation, &QComboBox::activated, this, [this]() { chooseOperation(); });
    connect(mSpace, &QComboBox::activated, this, [this]() { commit("Change World Data Element Space"); });
    connect(mCoverage, &QComboBox::activated, this, [this]() { commit("Change World Data Coverage"); });
    connect(mExactlyOne, &QCheckBox::clicked, this, [this]() { commit("Change World Data Element Count"); });
    connect(mMaxElements, &QSpinBox::valueChanged, this, [this]() { commit("Change World Data Element Limit"); });
    connect(mAddPredicate, &QPushButton::clicked, this, [this]() { addPredicate(); });
    connect(mPredicateValue, &QLineEdit::returnPressed, this, [this]() { addPredicate(); });
    connect(mRemovePredicate, &QPushButton::clicked, this, [this]() { removePredicate(); });
    connect(mPredicates, &QTreeWidget::itemSelectionChanged, this, [this]() {
        mRemovePredicate->setEnabled(mPredicates->selectedItems().isEmpty() == false);
    });
}

void WorldDataExtractionPage::chooseOperation()
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    const QStringList identity = mOperation->currentData().toString().split(QChar(ID_SEPARATOR));
    WorldDataExtraction extraction;
    for (const WorldDataProvider& provider : mOwner.GetHost().GetProviders())
    {
        for (const world_data::WorldElementOperation& operation : provider.ProviderOrNull->GetOperations())
        {
            if (identity.size() == 2 && provider.Id == identity.first() && ToText(operation.Id) == identity.last())
            {
                extraction.Provider = provider.Id;
                extraction.Operation = ToText(operation.Id);
                extraction.InputDomain = ToText(operation.InputDomain);
                extraction.ElementType = ToText(operation.ElementType);
                extraction.MaxElements =
                    static_cast<int32>(qMin<usize>(operation.MaxElements, static_cast<usize>(MAX_ELEMENT_BOUND)));
                extraction.Coverage = operation.CanProveCoverage == true ? world_data::WorldElementCoverage::Complete
                                                                         : world_data::WorldElementCoverage::Partial;
            }
        }
    }
    candidate.Entry.Extraction = foundation::Move(extraction);
    mOwner.CommitCandidate(candidate, "Choose World Data Operation");
}

void WorldDataExtractionPage::commit(const char* name)
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    WorldDataExtraction& extraction = candidate.Entry.Extraction;
    if (extraction.IsReadComponent() == true)
    {
        return;
    }
    const world_data::WorldElementSpace space =
        mSpace->currentIndex() == 0 ? world_data::WorldElementSpace::Local : world_data::WorldElementSpace::World;
    extraction.Space = space;
    extraction.Coverage = mCoverage->currentIndex() == 0 ? world_data::WorldElementCoverage::Complete
                                                         : world_data::WorldElementCoverage::Partial;
    extraction.IsExactlyOne = mExactlyOne->isChecked();
    extraction.MaxElements = mMaxElements->value();
    mOwner.CommitCandidate(candidate, name);
}

void WorldDataExtractionPage::addPredicate()
{
    bool isNumber = false;
    const foundation::float64 value = mPredicateValue->text().toDouble(&isNumber);
    if (isNumber == false || mPredicateField->currentIndex() < 0)
    {
        mCounts->setText(QStringLiteral("Enter a number to compare with %1.").arg(mPredicateField->currentText()));
        mPredicateValue->setFocus();
        return;
    }
    WorldDataCandidate candidate = mOwner.GetCandidate();
    if (candidate.Entry.Extraction.Predicates.size() >= static_cast<qsizetype>(world_data::MAX_ELEMENT_PREDICATES))
    {
        mCounts->setText(QStringLiteral("Remove a condition first. A filter holds at most %1.")
                             .arg(world_data::MAX_ELEMENT_PREDICATES));
        return;
    }
    candidate.Entry.Extraction.Predicates.append(
    {
        .Field = mPredicateField->currentData().toString(),
        .Lane = mPredicateField->currentData(LANE_ROLE).toInt(),
        .Comparison = static_cast<world_data::WorldElementComparison>(mPredicateComparison->currentIndex()),
        .Value = value,
    });
    mPredicateValue->clear();
    mOwner.CommitCandidate(candidate, "Add World Data Condition");
}

void WorldDataExtractionPage::removePredicate()
{
    const qsizetype row = mPredicates->indexOfTopLevelItem(mPredicates->currentItem());
    WorldDataCandidate candidate = mOwner.GetCandidate();
    if (row < 0 || row >= candidate.Entry.Extraction.Predicates.size())
    {
        return;
    }
    candidate.Entry.Extraction.Predicates.removeAt(row);
    mOwner.CommitCandidate(candidate, "Remove World Data Condition");
}

void WorldDataExtractionPage::Render(const WorldDataView& view)
{
    const WorldDataExtraction& extraction = view.Candidate.Entry.Extraction;
    const bool isExpanded = extraction.IsReadComponent() == false;
    const QSignalBlocker blockBound(mMaxElements);
    mOperation->clear();
    mOperation->addItem(QStringLiteral("Read Component · one record for each source"), QString());
    for (const WorldDataProvider& provider : view.Providers)
    {
        for (const world_data::WorldElementOperation& operation : provider.ProviderOrNull->GetOperations())
        {
            mOperation->addItem(QStringLiteral("%1 · %2 → %3")
                                    .arg(provider.Label, ToText(operation.InputDomain), ToText(operation.ElementType)),
                                provider.Id + QChar(ID_SEPARATOR) + ToText(operation.Id));
        }
    }
    const QString selected =
        isExpanded == true ? extraction.Provider + QChar(ID_SEPARATOR) + extraction.Operation : QString();
    const int32 index = mOperation->findData(selected);
    if (index < 0)
    {
        mOperation->addItem(QStringLiteral("%1 · %2 (disconnected)").arg(extraction.Provider, extraction.Operation),
                            selected);
    }
    mOperation->setCurrentIndex(index < 0 ? mOperation->count() - 1 : index);

    mElementControls->setVisible(isExpanded);
    mPredicateField->clear();
    if (view.OperationOrNull != nullptr)
    {
        const world_data::WorldElementOperation& operation = *view.OperationOrNull;
        QStringList fields;
        for (const world_data::WorldElementField& field : operation.Fields)
        {
            const QString name = ReadText(field.Input.Name);
            fields.append(name);
            for (usize lane = 0; lane < field.Input.Lanes; ++lane)
            {
                constexpr const char* LANE_NAMES = "xyzw";
                const QString label =
                    field.Input.Lanes == 1 ? name : name + QLatin1Char('.') + QLatin1Char(LANE_NAMES[lane]);
                mPredicateField->addItem(label, name);
                mPredicateField->setItemData(mPredicateField->count() - 1, static_cast<int32>(lane), LANE_ROLE);
            }
        }
        mCapability->setText(QStringLiteral("Each %1 yields up to %2 %3 elements with %4. %5")
                                 .arg(ToText(operation.InputDomain))
                                 .arg(operation.MaxElements)
                                 .arg(ToText(operation.ElementType), fields.join(QStringLiteral(", ")))
                                 .arg(operation.CanProveCoverage == true
                                          ? QStringLiteral("It can prove complete coverage.")
                                          : QStringLiteral("It cannot prove complete coverage, so accept partial "
                                                           "coverage.")));
    }
    else
    {
        mCapability->setText(
            isExpanded == true ? QStringLiteral("%1 is not connected. Connect it, or choose another operation.")
                                     .arg(extraction.Provider)
            : view.Providers.isEmpty() == true
                ? QStringLiteral("No element provider is connected, so each source gives one record.")
                : QStringLiteral("Each source gives one record. Choose a provider operation to read several elements "
                                 "from one source."));
    }
    mSpace->setCurrentIndex(extraction.Space == world_data::WorldElementSpace::Local ? 0 : 1);
    mCoverage->setCurrentIndex(extraction.Coverage == world_data::WorldElementCoverage::Complete ? 0 : 1);
    mExactlyOne->setChecked(extraction.IsExactlyOne);
    mMaxElements->setValue(qMax(extraction.MaxElements, 1));
    mPredicates->clear();
    for (const WorldDataPredicate& predicate : extraction.Predicates)
    {
        int32 choice = 0;
        while (choice < mPredicateField->count() &&
               (mPredicateField->itemData(choice).toString() != predicate.Field ||
                mPredicateField->itemData(choice, LANE_ROLE).toInt() != predicate.Lane))
        {
            ++choice;
        }
        new QTreeWidgetItem(mPredicates,
                            {choice < mPredicateField->count()
                                 ? mPredicateField->itemText(choice)
                                 : QStringLiteral("%1[%2] (missing)").arg(predicate.Field).arg(predicate.Lane),
                             DescribeWorldDataComparison(predicate.Comparison),
                             QString::number(predicate.Value)});
    }
    mRemovePredicate->setEnabled(false);
    const WorldDataSnapshot& snapshot = view.Preview.GetSnapshot();
    QString counts = DescribeCounts(snapshot);
    if (snapshot.OmittedCount != 0)
    {
        counts += QStringLiteral("\n%1 parts of the sources have no element.").arg(snapshot.OmittedCount);
    }
    if (snapshot.Place == WorldDataProblemPlace::Extraction && snapshot.Problem.isEmpty() == false)
    {
        counts += QLatin1Char('\n') + snapshot.Problem;
    }
    mCounts->setText(counts);
}

WorldDataLayoutPage::WorldDataLayoutPage(WorldDataPageOwner& inoutOwner)
    : mOwner(inoutOwner), mInput(new QComboBox(this)), mType(new QComboBox(this)), mCapacity(new QSpinBox(this)),
      mOpenType(new QPushButton(QStringLiteral("Open Declaration"), this)),
      mRebuild(new QPushButton(QStringLiteral("Build && Preview Graph"), this)),
      mSummary(MakeSummary(QStringLiteral("worldDataLayout"), this)),
      mFields(MakeTable(
          QStringLiteral("worldDataLayoutFields"),
          {QStringLiteral("Offset"), QStringLiteral("Field"), QStringLiteral("Type"), QStringLiteral("Bytes")},
          this))
{
    setObjectName(QStringLiteral("worldDataLayoutPage"));
    mInput->setObjectName(QStringLiteral("worldDataInput"));
    mType->setObjectName(QStringLiteral("worldDataType"));
    mCapacity->setObjectName(QStringLiteral("worldDataCapacity"));
    mCapacity->setRange(1, MAX_RECORD_CAPACITY);
    mCapacity->setKeyboardTracking(false);
    mOpenType->setObjectName(QStringLiteral("worldDataOpenType"));
    mRebuild->setObjectName(QStringLiteral("worldDataRebuild"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* form = new QFormLayout;
    form->addRow(QStringLiteral("Graph input"), mInput);
    QHBoxLayout* type = new QHBoxLayout;
    type->addWidget(mType, 1);
    type->addWidget(mOpenType);
    form->addRow(QStringLiteral("Array of"), type);
    form->addRow(QStringLiteral("Capacity"), mCapacity);
    layout->addLayout(form);
    layout->addWidget(mFields, 1);
    layout->addWidget(mSummary);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->addWidget(mRebuild);
    actions->addStretch(1);
    layout->addLayout(actions);
    connect(mInput, &QComboBox::activated, this, [this]() { chooseInput(); });
    connect(mType, &QComboBox::activated, this, [this]() { commit("Choose World Data Struct"); });
    connect(mCapacity, &QSpinBox::valueChanged, this, [this]() { commit("Change World Data Capacity"); });
    connect(mOpenType, &QPushButton::clicked, this, [this]() {
        const WorldDataInput& input = mOwner.GetCandidate().Input;
        mOwner.GetHost().OpenRecordType({ .Source = input.Source, .Type = input.Type });
    });
    connect(mRebuild, &QPushButton::clicked, this, [this]() { mOwner.GetHost().RebuildGraph(); });
}

namespace
{
/// Without elements each source is one record, so the source limit follows the capacity it equalled or exceeded.
void SetInputCapacity(WorldDataCandidate& inoutCandidate, int32 previousCapacity)
{
    WorldDataEntry& entry = inoutCandidate.Entry;
    const int32 capacity = inoutCandidate.Input.Capacity;
    if (entry.Extraction.IsReadComponent() == true &&
        (entry.Selection.Capacity == previousCapacity || entry.Selection.Capacity > capacity))
    {
        entry.Selection.Capacity = capacity;
    }
}
} // namespace

void WorldDataLayoutPage::chooseInput()
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    const int32 previousCapacity = candidate.Input.Capacity;
    const QString name = mInput->currentData().toString();
    if (name.isEmpty() == true)
    {
        candidate.Input.Name = mOwner.GetHost().MakeInputName(candidate.Entry.Name);
    }
    for (const WorldDataInput& input : mOwner.GetHost().ListInputs())
    {
        if (input.Name == name)
        {
            candidate.Input = input;
        }
    }
    candidate.Entry.Graph = mOwner.GetHost().GetGraph();
    candidate.Entry.Input = candidate.Input.Name;
    SetInputCapacity(candidate, previousCapacity);
    mOwner.CommitCandidate(candidate, "Choose World Data Input");
}

void WorldDataLayoutPage::commit(const char* name)
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    const QStringList type = mType->currentData().toString().split(QChar(ID_SEPARATOR));
    if (type.size() == 2)
    {
        candidate.Input.Source = type.first();
        candidate.Input.Type = type.last();
    }
    const int32 previousCapacity = candidate.Input.Capacity;
    candidate.Input.Capacity = mCapacity->value();
    SetInputCapacity(candidate, previousCapacity);
    mOwner.CommitCandidate(candidate, name);
}

void WorldDataLayoutPage::Render(const WorldDataView& view, const WorldDataRenderState& render)
{
    const WorldDataInput& input = view.Candidate.Input;
    const QSignalBlocker blockCapacity(mCapacity);
    mInput->clear();
    bool isExisting = false;
    for (const WorldDataInput& existing : mOwner.GetHost().ListInputs())
    {
        isExisting = isExisting == true || existing.Name == input.Name;
        mInput->addItem(existing.Name, existing.Name);
    }
    mInput->addItem(isExisting == true || input.Name.isEmpty() == true
                        ? QStringLiteral("New input…")
                        : QStringLiteral("%1 (created by Apply)").arg(input.Name),
                    QString());
    mInput->setCurrentIndex(isExisting == true ? mInput->findData(input.Name) : mInput->count() - 1);
    mType->clear();
    mType->addItem(QStringLiteral("Choose a shader struct"), QString());
    for (const WorldDataRecordType& type : mOwner.GetHost().ListRecordTypes())
    {
        mType->addItem(QStringLiteral("%1 · %2").arg(type.Type, type.Source),
                       type.Source + QChar(ID_SEPARATOR) + type.Type);
    }
    if (input.Type.isEmpty() == true)
    {
        mType->setCurrentIndex(0);
    }
    else
    {
        const QString key = input.Source + QChar(ID_SEPARATOR) + input.Type;
        if (mType->findData(key) < 0)
        {
            mType->addItem(QStringLiteral("%1 · %2 (missing)").arg(input.Type, input.Source), key);
        }
        mType->setCurrentIndex(mType->findData(key));
    }
    mCapacity->setValue(input.Capacity);
    mOpenType->setEnabled(input.Type.isEmpty() == false);

    mFields->clear();
    for (const WorldDataField& field : view.Layout.Fields)
    {
        new QTreeWidgetItem(mFields,
                            {QString::number(field.Offset),
                             field.Name,
                             DescribeWorldDataType(field.Type, field.Lanes),
                             QString::number(field.Lanes * static_cast<int32>(sizeof(foundation::uint32)))});
    }
    const WorldDataSnapshot& snapshot = view.Preview.GetSnapshot();
    QString summary;
    if (view.Layout.IsReady() == true)
    {
        summary = QStringLiteral("Stride %L1 bytes · %L2 active bytes · %L3 bytes of capacity")
                      .arg(view.Layout.Stride)
                      .arg(snapshot.ActiveCount * view.Layout.Stride)
                      .arg(view.Layout.Stride * input.Capacity);
    }
    else if (view.Layout.Problem.isEmpty() == false)
    {
        summary = view.Layout.Problem;
    }
    else
    {
        summary = input.Type.isEmpty() == true
                      ? QStringLiteral("Declare the record struct in a shared .luslh file of this graph, then choose "
                                       "it here.")
                      : QStringLiteral("Reading the layout of %1…").arg(input.Type);
    }
    if (render.Problem.isEmpty() == false)
    {
        summary += QLatin1Char('\n') + render.Problem;
    }
    mSummary->setText(summary);
    mRebuild->setEnabled(render.ShouldBuild);
    mRebuild->setToolTip(render.ShouldBuild == true ? QStringLiteral("Cook the graph with this record layout")
                                                    : QStringLiteral("The drawn graph already uses this layout"));
}

WorldDataSchedulingPage::WorldDataSchedulingPage()
    : mDependencies(MakeTable(QStringLiteral("worldDataDependencies"),
                              {QStringLiteral("Input"), QStringLiteral("Repacks when")},
                              this)),
      mSummary(MakeSummary(QStringLiteral("worldDataSchedule"), this))
{
    setObjectName(QStringLiteral("worldDataSchedulingPage"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    QFormLayout* form = new QFormLayout;
    form->addRow(QStringLiteral("Scope"), new QLabel(QStringLiteral("World · one version shared by every view"), this));
    form->addRow(QStringLiteral("Trigger"),
                 new QLabel(QStringLiteral("Inputs Changed · after parents and poses are resolved"), this));
    layout->addLayout(form);
    layout->addWidget(mDependencies, 1);
    layout->addWidget(mSummary);
}

void WorldDataSchedulingPage::Render(const WorldDataView& view, const WorldDataRenderState& render)
{
    const WorldDataEntry& entry = view.Candidate.Entry;
    mDependencies->clear();
    const auto add = [this](const QString& input, const QString& condition) {
        new QTreeWidgetItem(mDependencies, {input, condition});
    };
    add(entry.Selection.Source == WorldQuerySource::Entities ? QStringLiteral("Listed entities")
                                                             : entry.Selection.Component,
        QStringLiteral("an entity joins or leaves the selection"));
    if (entry.Selection.Tag.isEmpty() == false)
    {
        add(entry.Selection.Tag, QStringLiteral("the tag is added or removed"));
    }
    bool hasPose = false;
    QStringList components;
    for (const WorldDataMapping& mapping : entry.Mappings)
    {
        const qsizetype index = FindWorldDataSource(view.Sources, mapping.Source);
        if (index < 0)
        {
            continue;
        }
        const WorldDataSourceField& source = view.Sources[index];
        hasPose = hasPose == true || source.Space == QStringLiteral("World");
        if (source.Component.isEmpty() == false && components.contains(source.Id) == false)
        {
            components.append(source.Id);
        }
    }
    if (hasPose == true)
    {
        add(QStringLiteral("World transforms"), QStringLiteral("the source or one of its parents moves"));
    }
    for (const QString& component : components)
    {
        add(component, QStringLiteral("its value changes"));
    }
    if (entry.Extraction.IsReadComponent() == false)
    {
        add(QStringLiteral("%1 · %2").arg(entry.Extraction.Provider, entry.Extraction.Operation),
            QStringLiteral("the provider reports another element revision"));
    }
    add(QStringLiteral("%1 layout").arg(view.Candidate.Input.Type), QStringLiteral("the shader struct is edited"));
    const WorldDataSnapshot& snapshot = view.Preview.GetSnapshot();
    mSummary->setText(snapshot.HasRecords == false ? QStringLiteral("Nothing is packed yet.")
                                                   : QStringLiteral("Preview version %1: %2.\nLast upload: %L3 bytes.")
                                                         .arg(snapshot.Version)
                                                         .arg(snapshot.Reason)
                                                         .arg(render.UploadBytes));
}
} // namespace ludus::editor
