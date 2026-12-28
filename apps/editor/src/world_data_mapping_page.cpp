#include "internal/world_data_pages.h"

#include <ludus/foundation/base/core.h>
#include <ludus/foundation/math/scalar.hpp>

#include <QAction>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPushButton>
#include <QShortcut>
#include <QSplitter>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using foundation::float64;
using foundation::int32;

enum FieldColumn : int32
{
    FieldName,
    FieldType,
    FieldSource,
    FieldUnit,
    FieldSpace,
    FieldState,
};
constexpr int32 SOURCE_STRETCH = 2;
constexpr int32 FIELD_STRETCH = 3;

[[nodiscard]] QString GetSourceMimeType()
{
    return QStringLiteral("application/x-ludus-world-data-source");
}

[[nodiscard]] QString DescribeMeaning(const QString& text)
{
    return text.isEmpty() == true ? QStringLiteral("–") : text;
}

[[nodiscard]] runtime::render_script_staging::ValueType GetValueType(runtime::render_script_staging::HostType type)
{
    using runtime::render_script_staging::HostType;
    using runtime::render_script_staging::ValueType;
    return type == HostType::Int32    ? ValueType::Int32
           : type == HostType::UInt32 ? ValueType::UInt32
                                      : ValueType::Float32;
}

/// Sources that can be dragged onto a field.
class SourceTree final : public QTreeWidget
{
public:
    explicit SourceTree(QWidget* parentOrNull) : QTreeWidget(parentOrNull)
    {
        setDragEnabled(true);
        setDragDropMode(QAbstractItemView::DragOnly);
    }

protected:
    [[nodiscard]] QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override
    {
        return items.isEmpty() == true
                   ? nullptr
                   : WorldDataFieldTree::MakeSourceData(items.first()->data(0, Qt::UserRole).toString());
    }
};

/// Proposals with a check box each. Accept maps only the checked ones.
class SuggestionDialog final : public QDialog
{
public:
    SuggestionDialog(const QList<WorldDataSuggestion>& suggestions, QWidget& inoutParent)
        : QDialog(&inoutParent), mSuggestions(suggestions), mRows(new QTreeWidget(this))
    {
        setObjectName(QStringLiteral("worldDataAutoMap"));
        setWindowTitle(QStringLiteral("Review Auto Map"));
        mRows->setObjectName(QStringLiteral("worldDataSuggestions"));
        mRows->setRootIsDecorated(false);
        mRows->setHeaderLabels({QStringLiteral("Field"), QStringLiteral("Source"), QStringLiteral("Reason")});
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->addWidget(
            new QLabel(QStringLiteral("Check the sources to map. Nothing changes until you accept."), this));
        layout->addWidget(mRows, 1);
        for (const WorldDataSuggestion& suggestion : mSuggestions)
        {
            QTreeWidgetItem* row =
                new QTreeWidgetItem(mRows,
                                    {suggestion.Destination, DescribeMeaning(suggestion.Source), suggestion.Reason});
            const bool canMap = suggestion.Source.isEmpty() == false;
            row->setFlags(canMap == true ? row->flags() | Qt::ItemIsUserCheckable : Qt::ItemFlags(Qt::ItemIsEnabled));
            if (canMap == true)
            {
                row->setCheckState(0, suggestion.IsMatch == true ? Qt::Checked : Qt::Unchecked);
            }
        }
        mRows->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
        QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        QPushButton* accept = buttons->addButton(QStringLiteral("Map Checked"), QDialogButtonBox::AcceptRole);
        accept->setObjectName(QStringLiteral("worldDataAcceptSuggestions"));
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        layout->addWidget(buttons);
        constexpr int32 WIDTH = 720;
        constexpr int32 HEIGHT = 320;
        resize(WIDTH, HEIGHT);
    }

    [[nodiscard]] QList<WorldDataSuggestion> GetChecked() const
    {
        QList<WorldDataSuggestion> checked;
        for (qsizetype i = 0; i < mSuggestions.size(); ++i)
        {
            if (mSuggestions[i].Source.isEmpty() == false &&
                mRows->topLevelItem(static_cast<int32>(i))->checkState(0) == Qt::Checked)
            {
                checked.append(mSuggestions[i]);
            }
        }
        return checked;
    }

private:
    QList<WorldDataSuggestion> mSuggestions;
    QTreeWidget* mRows;
};
} // namespace

WorldDataFieldTree::WorldDataFieldTree(QWidget* parentOrNull) : QTreeWidget(parentOrNull)
{
    setAcceptDrops(true);
    viewport()->setAcceptDrops(true);
    setDragDropMode(QAbstractItemView::DropOnly);
}

QMimeData* WorldDataFieldTree::MakeSourceData(const QString& source)
{
    QMimeData* data = new QMimeData;
    data->setData(GetSourceMimeType(), source.toUtf8());
    return data;
}

QString WorldDataFieldTree::findDestination(const QDropEvent& event) const
{
    const QTreeWidgetItem* itemOrNull = itemAt(event.position().toPoint());
    return itemOrNull == nullptr || event.mimeData()->hasFormat(GetSourceMimeType()) == false
               ? QString()
               : itemOrNull->data(0, Qt::UserRole).toString();
}

void WorldDataFieldTree::dragEnterEvent(QDragEnterEvent* event)
{
    if (event->mimeData()->hasFormat(GetSourceMimeType()) == true)
    {
        event->acceptProposedAction();
    }
}

void WorldDataFieldTree::dragMoveEvent(QDragMoveEvent* event)
{
    const QTreeWidgetItem* itemOrNull = itemAt(event->position().toPoint());
    if (findDestination(*event).isEmpty() == true)
    {
        event->ignore();
        return;
    }
    setCurrentItem(const_cast<QTreeWidgetItem*>(itemOrNull));
    event->acceptProposedAction();
}

void WorldDataFieldTree::dropEvent(QDropEvent* event)
{
    const QString destination = findDestination(*event);
    if (destination.isEmpty() == true)
    {
        event->ignore();
        return;
    }
    event->acceptProposedAction();
    Q_EMIT SourceDropped(destination, QString::fromUtf8(event->mimeData()->data(GetSourceMimeType())));
}

WorldDataMappingPage::WorldDataMappingPage(WorldDataPageOwner& inoutOwner)
    : mOwner(inoutOwner), mSourceTree(new SourceTree(this)), mFieldTree(new WorldDataFieldTree(this)),
      mMap(new QPushButton(QStringLiteral("Map"), this)), mConstant(new QPushButton(QStringLiteral("Constant…"), this)),
      mClear(new QPushButton(QStringLiteral("Clear"), this)),
      mAutoMap(new QPushButton(QStringLiteral("Auto Map…"), this)), mRepair(new QPushButton(this)),
      mProblem(new QLabel(this))
{
    setObjectName(QStringLiteral("worldDataMappingPage"));
    mSourceTree->setObjectName(QStringLiteral("worldDataSources"));
    mSourceTree->setRootIsDecorated(false);
    mSourceTree->setUniformRowHeights(true);
    mSourceTree->setHeaderLabels(
        {QStringLiteral("World source"), QStringLiteral("Type"), QStringLiteral("Unit"), QStringLiteral("Space")});
    mSourceTree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mFieldTree->setObjectName(QStringLiteral("worldDataFields"));
    mFieldTree->setRootIsDecorated(false);
    mFieldTree->setUniformRowHeights(true);
    mFieldTree->setHeaderLabels({QStringLiteral("Shader field"),
                                 QStringLiteral("Type"),
                                 QStringLiteral("Source"),
                                 QStringLiteral("Unit"),
                                 QStringLiteral("Space"),
                                 QStringLiteral("State")});
    mFieldTree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    mFieldTree->setContextMenuPolicy(Qt::CustomContextMenu);
    mMap->setObjectName(QStringLiteral("worldDataMap"));
    mMap->setToolTip(QStringLiteral("Fill the selected field from the selected source (Return)"));
    mConstant->setObjectName(QStringLiteral("worldDataConstant"));
    mClear->setObjectName(QStringLiteral("worldDataClear"));
    mClear->setToolTip(QStringLiteral("Remove the selected field's source (Delete)"));
    mAutoMap->setObjectName(QStringLiteral("worldDataAutoMapButton"));
    mRepair->setObjectName(QStringLiteral("worldDataRepair"));
    mProblem->setObjectName(QStringLiteral("worldDataMappingProblem"));
    mProblem->setTextFormat(Qt::PlainText);
    mProblem->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mProblem->setWordWrap(true);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(new QLabel(QStringLiteral("Drag a source onto a field, or select both and choose Map."), this));
    QSplitter* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->addWidget(mSourceTree);
    splitter->addWidget(mFieldTree);
    splitter->setStretchFactor(0, SOURCE_STRETCH);
    splitter->setStretchFactor(1, FIELD_STRETCH);
    layout->addWidget(splitter, 1);
    QHBoxLayout* actions = new QHBoxLayout;
    for (QPushButton* button : {mMap, mConstant, mClear, mAutoMap})
    {
        actions->addWidget(button);
    }
    actions->addStretch(1);
    layout->addLayout(actions);
    QHBoxLayout* problem = new QHBoxLayout;
    problem->addWidget(mProblem, 1);
    problem->addWidget(mRepair);
    layout->addLayout(problem);

    const auto mapSelected = [this]() { MapSource(getSelectedField(), getSelectedSource()); };
    connect(mMap, &QPushButton::clicked, this, mapSelected);
    connect(mSourceTree, &QTreeWidget::itemDoubleClicked, this, mapSelected);
    ConnectWorldDataReturn(*mSourceTree, mapSelected);
    ConnectWorldDataReturn(*mFieldTree, mapSelected);
    connect(mFieldTree, &WorldDataFieldTree::SourceDropped, this, &WorldDataMappingPage::MapSource);
    connect(mFieldTree, &QTreeWidget::customContextMenuRequested, this, &WorldDataMappingPage::showFieldMenu);
    connect(mConstant, &QPushButton::clicked, this, &WorldDataMappingPage::enterConstant);
    connect(mClear, &QPushButton::clicked, this, &WorldDataMappingPage::clearField);
    connect(mAutoMap, &QPushButton::clicked, this, &WorldDataMappingPage::reviewSuggestions);
    connect(mRepair, &QPushButton::clicked, this, &WorldDataMappingPage::repairField);
    connect(mSourceTree, &QTreeWidget::itemSelectionChanged, this, &WorldDataMappingPage::updateActions);
    connect(mFieldTree, &QTreeWidget::itemSelectionChanged, this, &WorldDataMappingPage::updateActions);
    QShortcut* clear = new QShortcut(QKeySequence::Delete, mFieldTree);
    clear->setContext(Qt::WidgetShortcut);
    connect(clear, &QShortcut::activated, this, &WorldDataMappingPage::clearField);
}

QString WorldDataMappingPage::getSelectedField() const
{
    const QList<QTreeWidgetItem*> selected = mFieldTree->selectedItems();
    return selected.isEmpty() == true ? QString() : selected.first()->data(0, Qt::UserRole).toString();
}

QString WorldDataMappingPage::getSelectedSource() const
{
    const QList<QTreeWidgetItem*> selected = mSourceTree->selectedItems();
    return selected.isEmpty() == true ? QString() : selected.first()->data(0, Qt::UserRole).toString();
}

void WorldDataMappingPage::commitMapping(const QString& destination, const WorldDataMapping& mapping, const char* name)
{
    WorldDataCandidate candidate = mOwner.GetCandidate();
    SetWorldDataMapping(candidate.Entry.Mappings, destination, mapping);
    mOwner.CommitCandidate(candidate, name);
}

void WorldDataMappingPage::MapSource(const QString& destination, const QString& source)
{
    const qsizetype index = FindWorldDataSource(mSources, source);
    if (destination.isEmpty() == true || index < 0)
    {
        mProblem->setText(QStringLiteral("Select one World source and one shader field, then choose Map."));
        return;
    }
    commitMapping(destination, MakeWorldDataSourceMapping(destination, mSources[index]), "Map World Data Field");
}

void WorldDataMappingPage::SelectField(const QString& destination)
{
    for (int32 row = 0; row < mFieldTree->topLevelItemCount(); ++row)
    {
        QTreeWidgetItem* item = mFieldTree->topLevelItem(row);
        if (item->data(0, Qt::UserRole).toString() == destination)
        {
            mFieldTree->setCurrentItem(item);
        }
    }
}

void WorldDataMappingPage::showFieldMenu(const QPoint& position)
{
    QTreeWidgetItem* itemOrNull = mFieldTree->itemAt(position);
    if (itemOrNull == nullptr)
    {
        return;
    }
    mFieldTree->setCurrentItem(itemOrNull);
    const QString destination = itemOrNull->data(0, Qt::UserRole).toString();
    QMenu* menu = new QMenu(this);
    menu->setObjectName(QStringLiteral("worldDataFieldMenu"));
    menu->setAttribute(Qt::WA_DeleteOnClose);
    QMenu* sources = menu->addMenu(QStringLiteral("Map From"));
    for (const WorldDataSourceField& source : mSources)
    {
        QAction* action = sources->addAction(source.Label);
        action->setObjectName(QStringLiteral("worldDataMapFrom:") + source.Id);
        connect(action, &QAction::triggered, this, [this, destination, id = source.Id]() {
            MapSource(destination, id);
        });
    }
    connect(menu->addAction(mConstant->text()), &QAction::triggered, this, &WorldDataMappingPage::enterConstant);
    QAction* clear = menu->addAction(mClear->text());
    clear->setEnabled(mClear->isEnabled());
    connect(clear, &QAction::triggered, this, &WorldDataMappingPage::clearField);
    if (mRepair->isHidden() == false)
    {
        connect(menu->addAction(mRepair->text()), &QAction::triggered, this, &WorldDataMappingPage::repairField);
    }
    menu->popup(mFieldTree->viewport()->mapToGlobal(position));
}

void WorldDataMappingPage::enterConstant()
{
    const QString destination = getSelectedField();
    const WorldDataField* fieldOrNull = nullptr;
    for (const WorldDataField& field : mLayout.Fields)
    {
        fieldOrNull = field.Name == destination ? &field : fieldOrNull;
    }
    if (fieldOrNull == nullptr)
    {
        mProblem->setText(QStringLiteral("Select a field of the shader struct before entering a constant."));
        return;
    }
    QList<float64> lanes(fieldOrNull->Lanes, 0.0);
    for (const WorldDataMapping& mapping : mOwner.GetCandidate().Entry.Mappings)
    {
        if (mapping.Destination == destination && mapping.Constant.size() == fieldOrNull->Lanes)
        {
            lanes = mapping.Constant;
        }
    }
    QDialog dialog(this);
    dialog.setObjectName(QStringLiteral("worldDataConstantDialog"));
    dialog.setWindowTitle(QStringLiteral("Constant for %1").arg(destination));
    QVBoxLayout* layout = new QVBoxLayout(&dialog);
    QFormLayout* form = new QFormLayout;
    layout->addLayout(form);
    QList<QLineEdit*> edits;
    for (int32 lane = 0; lane < fieldOrNull->Lanes; ++lane)
    {
        constexpr const char* LANE_NAMES = "xyzw";
        QLineEdit* edit = new QLineEdit(QString::number(lanes[lane]), &dialog);
        edit->setObjectName(QStringLiteral("worldDataConstantLane%1").arg(lane));
        form->addRow(fieldOrNull->Lanes == 1 ? QStringLiteral("Value") : QString(QLatin1Char(LANE_NAMES[lane])), edit);
        edits.append(edit);
    }
    QLabel* problem = new QLabel(&dialog);
    problem->setObjectName(QStringLiteral("worldDataConstantProblem"));
    problem->setWordWrap(true);
    layout->addWidget(problem);
    QDialogButtonBox* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    layout->addWidget(buttons);
    WorldDataMapping mapping;
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&]() {
        mapping = { .Destination = destination, .Source = {}, .Constant = {}, .Unit = {}, .Space = {} };
        bool isValid = true;
        for (const QLineEdit* edit : edits)
        {
            bool isNumber = false;
            const float64 value = edit->text().toDouble(&isNumber);
            isValid = isValid == true && isNumber == true && foundation::math::IsFinite(value) == true;
            mapping.Constant.append(value);
        }
        WorldDataLayout single = mLayout;
        single.Fields = {*fieldOrNull};
        // A constant alone maps no World source, which matters for the record but not for this field.
        for (const WorldDataIssue& issue : FindWorldDataIssues(single, mSources, {mapping}))
        {
            isValid = isValid == true && issue.Kind == WorldDataIssueKind::Missing;
        }
        if (isValid == false)
        {
            problem->setText(QStringLiteral("Enter values that fit %1.")
                                 .arg(DescribeWorldDataType(fieldOrNull->Type, fieldOrNull->Lanes)));
            return;
        }
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted)
    {
        commitMapping(destination, mapping, "Set World Data Constant");
    }
}

void WorldDataMappingPage::clearField()
{
    const QString destination = getSelectedField();
    if (destination.isEmpty() == false)
    {
        commitMapping(destination, {}, "Clear World Data Field");
    }
}

void WorldDataMappingPage::reviewSuggestions()
{
    const QList<WorldDataSuggestion> suggestions =
        SuggestWorldDataMappings(mLayout, mSources, mOwner.GetCandidate().Entry.Mappings);
    if (suggestions.isEmpty() == true)
    {
        mProblem->setText(QStringLiteral("Every field already has a source or constant."));
        return;
    }
    SuggestionDialog dialog(suggestions, *this);
    if (dialog.exec() != QDialog::Accepted)
    {
        return;
    }
    WorldDataCandidate candidate = mOwner.GetCandidate();
    for (const WorldDataSuggestion& suggestion : dialog.GetChecked())
    {
        const qsizetype index = FindWorldDataSource(mSources, suggestion.Source);
        if (index >= 0)
        {
            SetWorldDataMapping(candidate.Entry.Mappings,
                                suggestion.Destination,
                                MakeWorldDataSourceMapping(suggestion.Destination, mSources[index]));
        }
    }
    mOwner.CommitCandidate(candidate, "Auto Map World Data");
}

void WorldDataMappingPage::repairField()
{
    const QString destination = getSelectedField();
    for (const WorldDataIssue& issue : mIssues)
    {
        if (issue.Destination != destination || issue.Repair.isEmpty() == true)
        {
            continue;
        }
        const WorldDataIssue repair = issue;
        if (ConfirmWorldDataChange(*this, repair.Change, repair.Repair) == true)
        {
            commitMapping(destination, repair.Replacement, "Repair World Data Mapping");
        }
        return;
    }
}

void WorldDataMappingPage::updateActions()
{
    const QString destination = getSelectedField();
    bool isMapped = false;
    for (const WorldDataMapping& mapping : mOwner.GetCandidate().Entry.Mappings)
    {
        isMapped = isMapped == true || mapping.Destination == destination;
    }
    mMap->setEnabled(destination.isEmpty() == false && getSelectedSource().isEmpty() == false);
    mConstant->setEnabled(destination.isEmpty() == false);
    mClear->setEnabled(isMapped);
    mRepair->hide();
    if (mIssues.isEmpty() == true)
    {
        mProblem->setText(mLayout.IsReady() == true ? QStringLiteral("Every field has one compatible source.")
                                                    : QStringLiteral("Choose the record struct in Output Layout."));
        return;
    }
    // The selected field's problem comes first; otherwise name the first one so it is never hidden.
    const WorldDataIssue* shownOrNull = nullptr;
    for (const WorldDataIssue& issue : mIssues)
    {
        shownOrNull = shownOrNull == nullptr && issue.Destination == destination ? &issue : shownOrNull;
    }
    const WorldDataIssue& shown = shownOrNull == nullptr ? mIssues.first() : *shownOrNull;
    mProblem->setText(shown.Message);
    mRepair->setText(shown.Repair);
    mRepair->setVisible(shownOrNull != nullptr && shown.Repair.isEmpty() == false);
}

void WorldDataMappingPage::Render(const WorldDataView& view)
{
    const QString selectedSource = getSelectedSource();
    const QString selectedField = getSelectedField();
    mSources = view.Sources;
    mIssues = view.Issues;
    mLayout = view.Layout;
    mSourceTree->clear();
    for (const WorldDataSourceField& source : mSources)
    {
        QTreeWidgetItem* row = new QTreeWidgetItem(mSourceTree,
                                                   {source.Label,
                                                    DescribeWorldDataType(GetValueType(source.Type), source.Lanes),
                                                    DescribeMeaning(source.Unit),
                                                    DescribeMeaning(source.Space)});
        row->setData(0, Qt::UserRole, source.Id);
        row->setToolTip(0, source.Id);
        if (source.Id == selectedSource)
        {
            mSourceTree->setCurrentItem(row);
        }
    }
    mFieldTree->clear();
    QStringList names;
    for (const WorldDataField& field : mLayout.Fields)
    {
        names.append(field.Name);
    }
    // A mapping whose field is gone stays visible until it is moved or removed.
    for (const WorldDataMapping& mapping : view.Candidate.Entry.Mappings)
    {
        if (mLayout.IsReady() == false && names.contains(mapping.Destination) == false)
        {
            names.append(mapping.Destination);
        }
    }
    for (const WorldDataIssue& issue : mIssues)
    {
        if (names.contains(issue.Destination) == false)
        {
            names.append(issue.Destination);
        }
    }
    for (const QString& name : names)
    {
        QTreeWidgetItem* row = new QTreeWidgetItem(mFieldTree);
        row->setData(0, Qt::UserRole, name);
        row->setText(FieldName, name);
        row->setText(FieldType, QStringLiteral("–"));
        for (const WorldDataField& field : mLayout.Fields)
        {
            if (field.Name == name)
            {
                row->setText(FieldType, DescribeWorldDataType(field.Type, field.Lanes));
            }
        }
        row->setText(FieldSource, QStringLiteral("Not mapped"));
        for (const WorldDataMapping& mapping : view.Candidate.Entry.Mappings)
        {
            if (mapping.Destination != name)
            {
                continue;
            }
            QStringList lanes;
            for (const float64 lane : mapping.Constant)
            {
                lanes.append(QString::number(lane));
            }
            row->setText(FieldSource,
                         mapping.Source.isEmpty() == true
                             ? QStringLiteral("Constant (%1)").arg(lanes.join(QStringLiteral(", ")))
                             : mapping.Source);
            row->setText(FieldUnit, DescribeMeaning(mapping.Unit));
            row->setText(FieldSpace, DescribeMeaning(mapping.Space));
        }
        row->setText(FieldState, mLayout.IsReady() == true ? QStringLiteral("Ready") : QStringLiteral("No layout"));
        for (const WorldDataIssue& issue : mIssues)
        {
            if (issue.Destination == name)
            {
                row->setText(FieldState, QStringLiteral("⚠ Needs repair"));
                row->setToolTip(FieldState, issue.Message);
            }
        }
        if (name == selectedField)
        {
            mFieldTree->setCurrentItem(row);
        }
    }
    updateActions();
}
} // namespace ludus::editor
