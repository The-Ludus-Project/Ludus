#include "internal/render_graph_shader_explorer_window.h"

#include "design_tokens.h"
#include "internal/empty_search_notice.h"

#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QTreeWidgetItemIterator>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
enum Column : foundation::uint8
{
    NAME_COLUMN = 0,
    PROGRAM_COLUMN = 1,
    MARKS_COLUMN = 2,
    COLUMN_COUNT = 3,
};

[[nodiscard]] QString DescribeStageRow(const RenderGraphShaderTarget& target)
{
    return QStringLiteral("%1 · %2 › %3")
        .arg(target.Label,
             target.Source.isEmpty() == true ? QStringLiteral("(no source)") : target.Source,
             target.Function.isEmpty() == true ? QStringLiteral("(no entry)") : target.Function);
}

void SetMarks(QTreeWidgetItem& inoutItem, foundation::uint8 marks, const QString& note)
{
    inoutItem.setText(MARKS_COLUMN, DescribeRenderGraphShaderMarks(marks));
    if (note.isEmpty() == false)
    {
        for (foundation::int32 column = 0; column < COLUMN_COUNT; ++column)
        {
            inoutItem.setToolTip(column, note);
        }
    }
    if ((marks & static_cast<foundation::uint8>(RenderGraphShaderMark::Inactive)) != 0 ||
        (marks & static_cast<foundation::uint8>(RenderGraphShaderMark::Unavailable)) != 0)
    {
        inoutItem.setForeground(NAME_COLUMN, inoutItem.foreground(NAME_COLUMN).color().darker());
    }
}

[[nodiscard]] QString MakeRowKey(const QTreeWidgetItem* itemOrNull)
{
    QStringList parts;
    for (const QTreeWidgetItem* item = itemOrNull; item != nullptr; item = item->parent())
    {
        parts.prepend(item->text(NAME_COLUMN));
    }
    return parts.join(QLatin1Char('\n'));
}
} // namespace

RenderGraphShaderExplorerWindow::RenderGraphShaderExplorerWindow(QWidget* parentOrNull)
    : QWidget(parentOrNull), mFilter(new QLineEdit(this)), mSummary(new QLabel(this)),
      mNoMatches(new EmptySearchNotice(QStringLiteral("passes, stages or sources"), QStringLiteral("row"), this)),
      mStatus(new QLabel(this)), mOpen(new QPushButton(QStringLiteral("Open"), this)),
      mShowNode(new QPushButton(QStringLiteral("Show Node"), this)),
      mCopyProgram(new QPushButton(QStringLiteral("Copy Program ID"), this)), mTree(new QTreeWidget(this))
{
    setObjectName(QStringLiteral("renderGraphShaderExplorer"));
    setAccessibleName(QStringLiteral("Shader Explorer"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL);
    layout->setSpacing(design::SPACING_SMALL);
    mFilter->setObjectName(QStringLiteral("renderGraphShaderExplorerFilter"));
    mFilter->setPlaceholderText(QStringLiteral("Filter passes, stages, entries, programs and includes"));
    mFilter->setClearButtonEnabled(true);
    layout->addWidget(mFilter);
    mSummary->setObjectName(QStringLiteral("renderGraphShaderExplorerSummary"));
    mSummary->setWordWrap(true);
    mSummary->setTextFormat(Qt::PlainText);
    layout->addWidget(mSummary);
    mNoMatches->setObjectName(QStringLiteral("renderGraphShaderExplorerNoMatches"));
    layout->addWidget(mNoMatches);
    mTree->setObjectName(QStringLiteral("renderGraphShaderExplorerTree"));
    mTree->setColumnCount(COLUMN_COUNT);
    mTree->setHeaderLabels(
        {QStringLiteral("Pass, stage or source"), QStringLiteral("Program ID"), QStringLiteral("Marks")});
    mTree->header()->setStretchLastSection(true);
    mTree->setUniformRowHeights(true);
    mTree->setAllColumnsShowFocus(true);
    layout->addWidget(mTree, 1);
    QHBoxLayout* actions = new QHBoxLayout;
    actions->setContentsMargins(0, 0, 0, 0);
    mOpen->setObjectName(QStringLiteral("renderGraphShaderExplorerOpen"));
    mOpen->setToolTip(QStringLiteral("Open the stage's source at its entry in its program context, or the source"));
    mShowNode->setObjectName(QStringLiteral("renderGraphShaderExplorerShowNode"));
    mShowNode->setToolTip(QStringLiteral("Select the stage's node on the canvas through its pass path"));
    mCopyProgram->setObjectName(QStringLiteral("renderGraphShaderExplorerCopyProgram"));
    mCopyProgram->setToolTip(QStringLiteral("Copy the full package-wide program ID"));
    actions->addWidget(mOpen);
    actions->addWidget(mShowNode);
    actions->addWidget(mCopyProgram);
    actions->addStretch(1);
    QPushButton* refresh = new QPushButton(QStringLiteral("Refresh"), this);
    refresh->setObjectName(QStringLiteral("renderGraphShaderExplorerRefresh"));
    actions->addWidget(refresh);
    layout->addLayout(actions);
    mStatus->setObjectName(QStringLiteral("renderGraphShaderExplorerStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextFormat(Qt::PlainText);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->hide();
    layout->addWidget(mStatus);
    connect(mFilter, &QLineEdit::textChanged, this, &RenderGraphShaderExplorerWindow::SetFilter);
    connect(mTree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int) {
        static_cast<void>(activateItem(item));
    });
    connect(mTree, &QTreeWidget::currentItemChanged, this, &RenderGraphShaderExplorerWindow::updateActions);
    connect(mOpen, &QPushButton::clicked, this, [this]() { static_cast<void>(OpenCurrent()); });
    connect(mShowNode, &QPushButton::clicked, this, [this]() { static_cast<void>(ShowCurrentNode()); });
    connect(mCopyProgram, &QPushButton::clicked, this, [this]() { static_cast<void>(CopyCurrentProgram()); });
    connect(refresh, &QPushButton::clicked, this, &RenderGraphShaderExplorerWindow::Refresh);
    populate();
}

void RenderGraphShaderExplorerWindow::Attach(RenderGraphShaderExplorerHost& inoutHost, QObject& inoutHostLifetime)
{
    mHostOrNull = &inoutHost;
    mHostLifetime = &inoutHostLifetime;
    Refresh();
}

RenderGraphShaderExplorerHost* RenderGraphShaderExplorerWindow::hostOrNull() const
{
    return mHostLifetime.isNull() == true ? nullptr : mHostOrNull;
}

void RenderGraphShaderExplorerWindow::Refresh()
{
    RenderGraphShaderExplorerHost* host = hostOrNull();
    mExplorer = host == nullptr ? RenderGraphShaderExplorer{} : host->BuildShaderExplorer();
    if (host == nullptr)
    {
        mExplorer.Message = QStringLiteral("Open a render graph in the Renderer to explore its shaders.");
    }
    report({});
    populate();
}

void RenderGraphShaderExplorerWindow::populate()
{
    const QString selected = MakeRowKey(mTree->currentItem());
    mTree->clear();
    if (mExplorer.Message.isEmpty() == false)
    {
        mSummary->setText(mExplorer.Message);
        SetFilter(mFilter->text());
        updateActions();
        return;
    }
    QTreeWidgetItem* passes = new QTreeWidgetItem(mTree, {QStringLiteral("Passes")});
    passes->setData(NAME_COLUMN, STAGE_ROLE, -1);
    QMap<QString, QTreeWidgetItem*> configurations;
    QMap<QString, QTreeWidgetItem*> instances;
    for (qsizetype index = 0; index < mExplorer.Stages.size(); ++index)
    {
        const RenderGraphShaderExplorerStage& stage = mExplorer.Stages.at(index);
        QTreeWidgetItem*& configuration = configurations[stage.RootConfiguration];
        if (configuration == nullptr)
        {
            const bool isActive = stage.RootConfiguration == mExplorer.ActiveConfiguration;
            configuration = new QTreeWidgetItem(
                passes,
                {stage.RootConfiguration + (isActive == true ? QStringLiteral(" (World builds this)") : QString())});
            configuration->setData(NAME_COLUMN, STAGE_ROLE, -1);
            configuration->setToolTip(
                NAME_COLUMN,
                QStringLiteral("Configuration %1 of %2").arg(stage.RootConfiguration, mExplorer.RootFile));
            configuration->setExpanded(isActive);
        }
        const QString instanceText = DescribeRenderGraphShaderTargetInstance(stage.Target);
        QTreeWidgetItem*& instance = instances[stage.RootConfiguration + QLatin1Char('\n') + instanceText];
        if (instance == nullptr)
        {
            instance = new QTreeWidgetItem(configuration, {instanceText});
            instance->setData(NAME_COLUMN, STAGE_ROLE, -1);
            instance->setToolTip(
                NAME_COLUMN,
                QStringLiteral("%1 node %2 in %3 · %4")
                    .arg(stage.Kind, stage.Target.Node, stage.Target.Graph, stage.Target.Configuration));
            instance->setExpanded(configuration->isExpanded());
        }
        QTreeWidgetItem* row = new QTreeWidgetItem(instance, {DescribeStageRow(stage.Target), stage.Target.Program});
        row->setData(NAME_COLUMN, STAGE_ROLE, static_cast<foundation::int32>(index));
        row->setData(NAME_COLUMN, FILE_ROLE, stage.Target.Source);
        const QString identity = stage.Target.Program.isEmpty() == true
                                     ? QString()
                                     : QStringLiteral("Program ID: %1\nManifest: %2\nIDs are package-wide; graph node "
                                                      "IDs do not scope them.")
                                           .arg(stage.Target.Program, stage.Target.Manifest);
        SetMarks(*row,
                 stage.Marks,
                 stage.Note.isEmpty() == true ? identity : stage.Note + QStringLiteral("\n") + identity);
    }
    QTreeWidgetItem* sources = new QTreeWidgetItem(mTree, {QStringLiteral("Sources")});
    sources->setData(NAME_COLUMN, STAGE_ROLE, -1);
    for (const RenderGraphShaderExplorerSource& source : mExplorer.Sources)
    {
        QTreeWidgetItem* row = new QTreeWidgetItem(sources, {source.File, source.Programs.join(QStringLiteral(", "))});
        row->setData(NAME_COLUMN, STAGE_ROLE, -1);
        row->setData(NAME_COLUMN, FILE_ROLE, source.File);
        SetMarks(*row, source.Marks, source.Note);
        for (const QString& includer : source.IncludedBy)
        {
            QTreeWidgetItem* child = new QTreeWidgetItem(row, {QStringLiteral("Included by %1").arg(includer)});
            child->setData(NAME_COLUMN, STAGE_ROLE, -1);
            child->setData(NAME_COLUMN, FILE_ROLE, includer);
        }
        for (const RenderGraphShaderInclude& include : source.Includes)
        {
            QTreeWidgetItem* child = new QTreeWidgetItem(row, {QStringLiteral("Includes %1").arg(include.Name)});
            child->setData(NAME_COLUMN, STAGE_ROLE, -1);
            child->setData(NAME_COLUMN,
                           FILE_ROLE,
                           include.Kind == RenderGraphShaderIncludeKind::Package ? include.File : QString());
            if (include.Kind == RenderGraphShaderIncludeKind::Provided)
            {
                SetMarks(*child,
                         static_cast<foundation::uint8>(RenderGraphShaderMark::Generated),
                         QStringLiteral("Generated by the render-graph build for each program; it has no package "
                                        "source to open."));
            }
            else if (include.Kind == RenderGraphShaderIncludeKind::Unavailable)
            {
                SetMarks(*child,
                         static_cast<foundation::uint8>(RenderGraphShaderMark::Unavailable),
                         QStringLiteral("Not a package file. Add it to the package or correct the #include."));
            }
        }
    }
    passes->setExpanded(true);
    mSummary->setText(QStringLiteral("%1 · %2 stages · %3 sources · draft r%4")
                          .arg(mExplorer.RootFile)
                          .arg(mExplorer.Stages.size())
                          .arg(mExplorer.Sources.size())
                          .arg(mExplorer.Revision));
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        if (selected.isEmpty() == false && MakeRowKey(*item) == selected)
        {
            mTree->setCurrentItem(*item);
            break;
        }
    }
    SetFilter(mFilter->text());
    updateActions();
}

void RenderGraphShaderExplorerWindow::SetFilter(const QString& filter)
{
    if (mFilter->text() != filter)
    {
        const QSignalBlocker blocker(mFilter);
        mFilter->setText(filter);
    }
    const QString search = filter.trimmed();
    bool hasMatch = false;
    // Children before parents: a parent stays when any descendant matches.
    QList<QTreeWidgetItem*> items;
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        items.append(*item);
    }
    for (qsizetype index = items.size() - 1; index >= 0; --index)
    {
        QTreeWidgetItem* item = items.at(index);
        bool isShown = search.isEmpty() == true;
        for (foundation::int32 column = 0; column < COLUMN_COUNT && isShown == false; ++column)
        {
            isShown = item->text(column).contains(search, Qt::CaseInsensitive);
        }
        for (foundation::int32 child = 0; child < item->childCount() && isShown == false; ++child)
        {
            isShown = item->child(child)->isHidden() == false;
        }
        item->setHidden(isShown == false);
        hasMatch = hasMatch == true || isShown == true;
        if (search.isEmpty() == false && isShown == true && item->childCount() > 0)
        {
            item->setExpanded(true);
        }
    }
    // Without a package there is nothing to search, and the summary says why.
    mNoMatches->SetResult(search, items.isEmpty() == true || hasMatch == true);
}

const RenderGraphShaderExplorerStage* RenderGraphShaderExplorerWindow::currentStageOrNull() const
{
    const QTreeWidgetItem* itemOrNull = mTree->currentItem();
    const foundation::int32 stage = itemOrNull == nullptr ? -1 : itemOrNull->data(NAME_COLUMN, STAGE_ROLE).toInt();
    return stage < 0 || stage >= mExplorer.Stages.size() ? nullptr : &mExplorer.Stages.at(stage);
}

void RenderGraphShaderExplorerWindow::updateActions()
{
    const QTreeWidgetItem* itemOrNull = mTree->currentItem();
    const RenderGraphShaderExplorerStage* stageOrNull = currentStageOrNull();
    mOpen->setEnabled(
        stageOrNull != nullptr ||
        (itemOrNull != nullptr && itemOrNull->data(NAME_COLUMN, FILE_ROLE).toString().isEmpty() == false));
    mShowNode->setEnabled(stageOrNull != nullptr);
    mCopyProgram->setEnabled(itemOrNull != nullptr && itemOrNull->text(PROGRAM_COLUMN).isEmpty() == false);
}

bool RenderGraphShaderExplorerWindow::activateItem(const QTreeWidgetItem* itemOrNull)
{
    if (itemOrNull == nullptr)
    {
        return false;
    }
    RenderGraphShaderExplorerHost* host = hostOrNull();
    if (host == nullptr)
    {
        report(QStringLiteral("The render graph closed. Open it in the Renderer, then Refresh."));
        return false;
    }
    const foundation::int32 stage = itemOrNull->data(NAME_COLUMN, STAGE_ROLE).toInt();
    QString reason;
    bool isOpened = false;
    if (stage >= 0 && stage < mExplorer.Stages.size())
    {
        const RenderGraphShaderExplorerStage& row = mExplorer.Stages.at(stage);
        if ((row.Marks & static_cast<foundation::uint8>(RenderGraphShaderMark::Unavailable)) != 0)
        {
            report(QStringLiteral("%1 cannot open: %2").arg(row.Target.Label, row.Note));
            return false;
        }
        isOpened = host->OpenShaderExplorerStage(row.Target, reason);
    }
    else
    {
        const QString file = itemOrNull->data(NAME_COLUMN, FILE_ROLE).toString();
        if (file.isEmpty() == true)
        {
            return false;
        }
        isOpened = host->OpenShaderExplorerSource(file, reason);
    }
    report(isOpened == true ? QString() : reason);
    return isOpened;
}

bool RenderGraphShaderExplorerWindow::OpenCurrent()
{
    return activateItem(mTree->currentItem());
}

bool RenderGraphShaderExplorerWindow::ShowCurrentNode()
{
    const RenderGraphShaderExplorerStage* stageOrNull = currentStageOrNull();
    RenderGraphShaderExplorerHost* host = hostOrNull();
    if (stageOrNull == nullptr || host == nullptr)
    {
        report(host == nullptr ? QStringLiteral("The render graph closed. Open it in the Renderer, then Refresh.")
                               : QStringLiteral("Select a stage row to show its node."));
        return false;
    }
    QString reason;
    const bool isShown = host->ShowShaderExplorerNode(stageOrNull->Target, reason);
    report(isShown == true ? QString() : reason);
    return isShown;
}

bool RenderGraphShaderExplorerWindow::CopyCurrentProgram()
{
    const QTreeWidgetItem* itemOrNull = mTree->currentItem();
    const QString program = itemOrNull == nullptr ? QString() : itemOrNull->text(PROGRAM_COLUMN);
    if (program.isEmpty() == true)
    {
        return false;
    }
    QApplication::clipboard()->setText(program);
    report({});
    return true;
}

bool RenderGraphShaderExplorerWindow::SelectStage(foundation::int32 stage)
{
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        if ((*item)->data(NAME_COLUMN, STAGE_ROLE).toInt() == stage && stage >= 0 && (*item)->isHidden() == false)
        {
            mTree->setCurrentItem(*item);
            mTree->scrollToItem(*item);
            return true;
        }
    }
    return false;
}

bool RenderGraphShaderExplorerWindow::RevealFile(const QString& file)
{
    Refresh();
    SetFilter({});
    QTreeWidgetItem* sourceOrNull = nullptr;
    for (QTreeWidgetItemIterator item(mTree); *item != nullptr; ++item)
    {
        QTreeWidgetItem* row = *item;
        const bool isSourceRow = row->parent() != nullptr && row->parent()->parent() == nullptr &&
                                 row->parent()->text(NAME_COLUMN) == QStringLiteral("Sources");
        if (isSourceRow == true && row->data(NAME_COLUMN, FILE_ROLE).toString() == file)
        {
            sourceOrNull = row;
        }
        // Expand every pass that compiles the file, so its stages are one step away.
        if (row->data(NAME_COLUMN, STAGE_ROLE).toInt() >= 0 && row->data(NAME_COLUMN, FILE_ROLE).toString() == file)
        {
            for (QTreeWidgetItem* parent = row->parent(); parent != nullptr; parent = parent->parent())
            {
                parent->setExpanded(true);
            }
        }
    }
    if (sourceOrNull == nullptr)
    {
        report(QStringLiteral("%1 is not a shader source of this render graph package.").arg(file));
        return false;
    }
    sourceOrNull->parent()->setExpanded(true);
    sourceOrNull->setExpanded(true);
    mTree->setCurrentItem(sourceOrNull);
    mTree->scrollToItem(sourceOrNull);
    Q_EMIT RevealRequested();
    return true;
}

void RenderGraphShaderExplorerWindow::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->setVisible(message.isEmpty() == false);
}

QString RenderGraphShaderExplorerWindow::GetStatus() const
{
    return mStatus->text();
}
} // namespace ludus::editor
