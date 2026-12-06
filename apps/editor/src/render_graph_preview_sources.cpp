#include "internal/render_graph_preview_sources.h"

#include <ludus/foundation/base/core.h>

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
using namespace foundation;
constexpr int32 RESULT_ROLE = Qt::UserRole;
constexpr int32 NO_RESULT = -1;

QString DescribeCount(qsizetype count, const QString& singular, const QString& plural)
{
    return QStringLiteral("%1 %2").arg(count).arg(count == 1 ? singular : plural);
}

QString DescribePreview(const RenderGraphPreviewIdentity& preview)
{
    return QStringLiteral("generation %1 of %2 · %3")
        .arg(preview.Generation)
        .arg(preview.RootFile.isEmpty() == true ? QStringLiteral("the engine default") : preview.RootFile,
             preview.Configuration.isEmpty() == true ? QStringLiteral("its default configuration")
                                                     : preview.Configuration);
}
} // namespace

RenderGraphPreviewSources::RenderGraphPreviewSources(RenderGraphPreviewSourceHost& inoutHost,
                                                     QObject& inoutHostLifetime,
                                                     QWidget* parentOrNull)
    : QWidget(parentOrNull), mHost(inoutHost), mHostLifetime(&inoutHostLifetime), mSummary(new QLabel(this)),
      mResults(new QTreeWidget(this)), mStatus(new QLabel(this)),
      mOpen(new QPushButton(QStringLiteral("Open Source"), this)),
      mShowNode(new QPushButton(QStringLiteral("Show Node"), this)),
      mBuild(new QPushButton(QStringLiteral("Build && Preview"), this))
{
    setObjectName(QStringLiteral("renderGraphPreviewSources"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QLabel* heading = new QLabel(QStringLiteral("Shader sources"), this);
    heading->setObjectName(QStringLiteral("renderGraphPreviewSourcesHeading"));
    heading->setBuddy(mResults);
    layout->addWidget(heading);
    mSummary->setObjectName(QStringLiteral("renderGraphPreviewSourcesSummary"));
    mSummary->setWordWrap(true);
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mSummary->setProperty("visualRole", QStringLiteral("secondary"));
    mSummary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(mSummary);
    mResults->setObjectName(QStringLiteral("renderGraphPreviewSourcesResults"));
    mResults->setAccessibleName(QStringLiteral("Shader sources of the preview"));
    mResults->setHeaderHidden(true);
    mResults->setRootIsDecorated(false);
    mResults->setUniformRowHeights(true);
    mResults->setTextElideMode(Qt::ElideMiddle);
    layout->addWidget(mResults);
    mStatus->setObjectName(QStringLiteral("renderGraphPreviewSourcesStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    mStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    mStatus->hide();
    layout->addWidget(mStatus);
    QHBoxLayout* buttons = new QHBoxLayout;
    mOpen->setObjectName(QStringLiteral("renderGraphPreviewSourcesOpen"));
    mOpen->setToolTip(QStringLiteral("Open the selected program's source at its entry function."));
    mShowNode->setObjectName(QStringLiteral("renderGraphPreviewSourcesShowNode"));
    mShowNode->setToolTip(QStringLiteral("Select the node that runs the selected program on the graph canvas."));
    mBuild->setObjectName(QStringLiteral("renderGraphPreviewSourcesBuild"));
    mBuild->setToolTip(QStringLiteral("Build and preview the current draft, so its shader sources can be linked."));
    buttons->addWidget(mOpen);
    buttons->addWidget(mShowNode);
    buttons->addWidget(mBuild);
    buttons->addStretch();
    layout->addLayout(buttons);
    connect(mResults, &QTreeWidget::itemActivated, this, [this](const QTreeWidgetItem* item, int32) {
        const int32 index = item == nullptr ? NO_RESULT : item->data(0, RESULT_ROLE).toInt();
        if (index != NO_RESULT)
        {
            static_cast<void>(OpenSource(index));
        }
    });
    connect(mResults, &QTreeWidget::currentItemChanged, this, [this]() { updateButtons(); });
    connect(mOpen, &QPushButton::clicked, this, [this]() { static_cast<void>(OpenSource(getCurrentIndex())); });
    connect(mShowNode, &QPushButton::clicked, this, [this]() { static_cast<void>(ShowNode(getCurrentIndex())); });
    connect(mBuild, &QPushButton::clicked, this, [this]() {
        if (mHostLifetime.isNull() == false)
        {
            mHost.RequestPreviewBuild();
        }
    });
    rebuild({}, 0);
}

void RenderGraphPreviewSources::Refresh()
{
    if (mHostLifetime.isNull() == true)
    {
        return;
    }
    const RenderGraphPreviewIdentity preview = mHost.GetPresentedPreview();
    const uint64 revision = mHost.GetDraftRevision();
    if (mHasRefreshed == true && preview == mPreview && revision == mRevision)
    {
        return;
    }
    mHasRefreshed = true;
    rebuild(preview, revision);
}

void RenderGraphPreviewSources::rebuild(const RenderGraphPreviewIdentity& preview, uint64 revision)
{
    mPreview = preview;
    mRevision = revision;
    mPrograms = {};
    mResults->clear();
    mStatus->clear();
    mStatus->hide();
    if (preview.Generation == 0 || mHostLifetime.isNull() == true)
    {
        mState = RenderGraphPreviewSourcesState::NoPreview;
        mSummary->setText(QStringLiteral("No graph frame is presented, or a new generation is still preparing. After "
                                         "Build & Preview the programs the "
                                         "presented preview runs are listed here."));
    }
    else if (preview.InputIdentity.isEmpty() == true)
    {
        mState = RenderGraphPreviewSourcesState::Unverified;
        mSummary->setText(QStringLiteral("The preview (%1) recorded no build inputs, so the programs it runs are "
                                         "not known. Build & Preview links them to their sources.")
                              .arg(DescribePreview(preview)));
    }
    else if (mHost.IsPreviewCurrent(preview) == false)
    {
        mState = RenderGraphPreviewSourcesState::Stale;
        mSummary->setText(QStringLiteral("The preview (%1) was built from draft revision %2. The draft has changed "
                                         "since, so its programs may differ and are not linked. Build & Preview "
                                         "links the current draft.")
                              .arg(DescribePreview(preview))
                              .arg(preview.SourceRevision));
    }
    else
    {
        mState = RenderGraphPreviewSourcesState::Linked;
        mPrograms = mHost.FindPreviewPrograms(preview);
        for (qsizetype index = 0; index < mPrograms.Programs.size(); ++index)
        {
            const RenderGraphPreviewProgram& program = mPrograms.Programs.at(index);
            const RenderGraphShaderUse& use = program.Use;
            QTreeWidgetItem* row = new QTreeWidgetItem(mResults, {DescribeRenderGraphPreviewProgram(program)});
            row->setData(0, RESULT_ROLE, static_cast<int32>(index));
            row->setToolTip(0,
                            QStringLiteral("Node %1 in %2 · %3\nProgram %4 in %5\nSource %6\nActivate to open the "
                                           "source at %7; Show Node selects the node.")
                                .arg(use.Node, use.Graph, use.Configuration, use.Program, use.Manifest, use.Source)
                                .arg(use.Function.isEmpty() == true ? QStringLiteral("its first line") : use.Function));
        }
        QString summary = QStringLiteral("%1 in the preview (%2), draft revision %3.")
                              .arg(DescribeCount(mPrograms.Programs.size(),
                                                 QStringLiteral("package program"),
                                                 QStringLiteral("package programs")),
                                   DescribePreview(preview))
                              .arg(preview.SourceRevision);
        if (mPrograms.EngineProgramCount > 0)
        {
            summary += QStringLiteral(" %1 engine programs, which have no package source.")
                           .arg(DescribeCount(mPrograms.EngineProgramCount,
                                              QStringLiteral("slot runs"),
                                              QStringLiteral("slots run")));
        }
        mSummary->setText(summary);
        if (mPrograms.Message.isEmpty() == false)
        {
            report(mPrograms.Message);
        }
        if (mResults->topLevelItemCount() > 0)
        {
            mResults->setCurrentItem(mResults->topLevelItem(0));
        }
    }
    mResults->setVisible(mState == RenderGraphPreviewSourcesState::Linked);
    updateButtons();
}

bool RenderGraphPreviewSources::checkRow(int32 index)
{
    if (mHostLifetime.isNull() == true)
    {
        report(QStringLiteral("The render-graph package of this preview has closed. Open it and Build & Preview."));
        return false;
    }
    if (mState != RenderGraphPreviewSourcesState::Linked || index < 0 || index >= mPrograms.Programs.size())
    {
        return false;
    }
    const RenderGraphPreviewIdentity preview = mHost.GetPresentedPreview();
    if (preview != mPreview)
    {
        const uint64 shown = mPreview.Generation;
        Refresh();
        report(QStringLiteral("The preview changed from generation %1 to %2 after this list was made, so the row was "
                              "not opened. The list now describes the presented preview.")
                   .arg(shown)
                   .arg(preview.Generation));
        return false;
    }
    if (mHost.IsPreviewCurrent(preview) == false)
    {
        rebuild(preview, mHost.GetDraftRevision());
        report(QStringLiteral("The draft changed after this preview was built, so the row was not opened. Build & "
                              "Preview links the current draft."));
        return false;
    }
    const RenderGraphPreviewProgram& program = mPrograms.Programs.at(index);
    if (mHost.IsPreviewProgramCurrent(mPrograms, program) == false)
    {
        const QString description = DescribeRenderGraphPreviewProgram(program);
        rebuild(preview, mHost.GetDraftRevision());
        report(QStringLiteral("%1 changed after this list was made: its node, option or program was renamed or "
                              "removed. The list now shows the current programs.")
                   .arg(description));
        return false;
    }
    return true;
}

bool RenderGraphPreviewSources::OpenSource(int32 index)
{
    if (checkRow(index) == false)
    {
        return false;
    }
    const RenderGraphPreviewProgram program = mPrograms.Programs.at(index);
    bool hasEntryLine = false;
    if (mHost.OpenPreviewSource(program, hasEntryLine) == false)
    {
        report(QStringLiteral("Cannot open %1: it is not a source of this package.").arg(program.Use.Source));
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    if (hasEntryLine == false)
    {
        report(QStringLiteral("%1 does not declare %2 on one line, so it opened at its first line.")
                   .arg(program.Use.Source,
                        program.Use.Function.isEmpty() == true ? QStringLiteral("an entry function")
                                                               : program.Use.Function));
    }
    return true;
}

bool RenderGraphPreviewSources::ShowNode(int32 index)
{
    if (checkRow(index) == false)
    {
        return false;
    }
    const RenderGraphPreviewProgram program = mPrograms.Programs.at(index);
    if (mHost.ShowPreviewNode(program) == false)
    {
        report(QStringLiteral("Cannot show node %1 in %2.").arg(program.Use.Node, program.Use.Graph));
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    return true;
}

QString RenderGraphPreviewSources::GetSummary() const
{
    return mSummary->text();
}

QString RenderGraphPreviewSources::GetStatus() const
{
    return mStatus->text();
}

void RenderGraphPreviewSources::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->show();
}

int32 RenderGraphPreviewSources::getCurrentIndex() const
{
    const QTreeWidgetItem* item = mResults->currentItem();
    return item == nullptr ? NO_RESULT : item->data(0, RESULT_ROLE).toInt();
}

void RenderGraphPreviewSources::updateButtons()
{
    const bool isLinked = mState == RenderGraphPreviewSourcesState::Linked;
    mOpen->setVisible(isLinked);
    mShowNode->setVisible(isLinked);
    mOpen->setEnabled(isLinked == true && getCurrentIndex() != NO_RESULT);
    mShowNode->setEnabled(mOpen->isEnabled());
    mBuild->setVisible(isLinked == false);
}
} // namespace ludus::editor
