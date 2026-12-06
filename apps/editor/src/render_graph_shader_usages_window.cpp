#include "internal/render_graph_shader_usages_window.h"

#include <ludus/foundation/base/core.h>

#include "internal/code_editor.h"
#include "internal/code_navigation.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QTextDocument>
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
} // namespace

RenderGraphShaderUsagesWindow::RenderGraphShaderUsagesWindow(QWidget* parentOrNull)
    : QWidget(parentOrNull), mSummary(new QLabel(this)), mStatus(new QLabel(this)),
      mReturn(new QPushButton(QStringLiteral("Return to Source"), this)),
      mFindAgain(new QPushButton(QStringLiteral("Find Again"), this)), mResults(new QTreeWidget(this))
{
    setObjectName(QStringLiteral("shaderUsagesWindow"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* header = new QHBoxLayout;
    mSummary->setObjectName(QStringLiteral("shaderUsagesSummary"));
    mSummary->setText(
        QStringLiteral("Run Used By in a package shader to list the graphs and programs that compile it here."));
    mSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mSummary->setWordWrap(true);
    header->addWidget(mSummary, 1);
    mReturn->setObjectName(QStringLiteral("shaderUsagesReturn"));
    mReturn->setToolTip(QStringLiteral("Go back to the shader and caret where Used By ran."));
    mReturn->setEnabled(false);
    header->addWidget(mReturn);
    mFindAgain->setObjectName(QStringLiteral("shaderUsagesFindAgain"));
    mFindAgain->setToolTip(QStringLiteral("List the current uses of the same shader source again."));
    mFindAgain->setEnabled(false);
    header->addWidget(mFindAgain);
    layout->addLayout(header);
    mStatus->setObjectName(QStringLiteral("shaderUsagesStatus"));
    mStatus->setWordWrap(true);
    mStatus->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mStatus->hide();
    layout->addWidget(mStatus);
    mResults->setObjectName(QStringLiteral("shaderUsagesResults"));
    mResults->setHeaderHidden(true);
    mResults->setRootIsDecorated(true);
    mResults->setUniformRowHeights(true);
    mResults->setAccessibleName(QStringLiteral("Used By"));
    layout->addWidget(mResults, 1);
    connect(mReturn, &QPushButton::clicked, this, [this]() { static_cast<void>(ReturnToSource()); });
    connect(mFindAgain, &QPushButton::clicked, this, [this]() { static_cast<void>(FindAgain()); });
    connect(mResults, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* item, int32) { activateItem(item); });
}

void RenderGraphShaderUsagesWindow::Show(RenderGraphShaderUsageHost& inoutHost,
                                         QObject& inoutHostLifetime,
                                         CodeNavigation& inoutOrigin,
                                         const RenderGraphShaderUsages& usages)
{
    mHostOrNull = &inoutHost;
    mHostLifetime = &inoutHostLifetime;
    mOrigin = &inoutOrigin;
    CodeEditor& editor = inoutOrigin.GetEditor();
    mOriginCursor = QTextCursor(editor.document());
    mOriginCursor.setPosition(editor.textCursor().position());
    mReturn->setEnabled(true);
    showUsages(usages);
    Q_EMIT ResultsShown();
}

void RenderGraphShaderUsagesWindow::showUsages(const RenderGraphShaderUsages& usages)
{
    mUsages = usages;
    mStatus->clear();
    mStatus->hide();
    mResults->clear();
    QSet<QString> programs;
    QTreeWidgetItem* groupOrNull = nullptr;
    QString group;
    for (qsizetype index = 0; index < usages.Uses.size(); ++index)
    {
        const RenderGraphShaderUse& use = usages.Uses.at(index);
        programs.insert(use.Program);
        const QString owner = use.Kind == RenderGraphShaderUseKind::Registration
                                  ? QStringLiteral("Registered only (no graph node uses these programs)")
                                  : use.Graph;
        if (groupOrNull == nullptr || owner != group)
        {
            group = owner;
            groupOrNull = new QTreeWidgetItem(mResults, {owner});
            groupOrNull->setData(0, RESULT_ROLE, NO_RESULT);
            groupOrNull->setExpanded(true);
        }
        QTreeWidgetItem* row = new QTreeWidgetItem(groupOrNull, {DescribeRenderGraphShaderUse(use)});
        row->setData(0, RESULT_ROLE, static_cast<int32>(index));
        row->setToolTip(0,
                        QStringLiteral("Program %1 in %2\nSource %3\nActivate to open this use; Return to Source "
                                       "goes back.")
                            .arg(use.Program, use.Manifest, use.Source));
    }
    if (usages.Uses.isEmpty() == true)
    {
        mSummary->setText(QStringLiteral("No program in this package compiles %1.").arg(usages.Source));
    }
    else
    {
        mSummary->setText(
            QStringLiteral("%1 of %2 through %3")
                .arg(DescribeCount(usages.Uses.size(), QStringLiteral("use"), QStringLiteral("uses")),
                     usages.Source,
                     DescribeCount(programs.size(), QStringLiteral("program"), QStringLiteral("programs"))));
    }
    mFindAgain->setEnabled(mHostOrNull != nullptr && mHostLifetime.isNull() == false);
    if (usages.Message.isEmpty() == false)
    {
        report(usages.Message);
    }
    if (mResults->topLevelItemCount() > 0 && mResults->topLevelItem(0)->childCount() > 0)
    {
        mResults->setCurrentItem(mResults->topLevelItem(0)->child(0));
    }
}

bool RenderGraphShaderUsagesWindow::ActivateResult(int32 index)
{
    if (index < 0 || index >= GetResultCount())
    {
        return false;
    }
    if (mHostOrNull == nullptr || mHostLifetime.isNull() == true)
    {
        report(QStringLiteral("The render-graph package of this result has closed. Open it and run Used By again."));
        return false;
    }
    const RenderGraphShaderUse use = mUsages.Uses.at(index);
    if (mHostOrNull->IsShaderUseCurrent(mUsages, use) == false)
    {
        report(QStringLiteral("This use changed after Used By ran: its node, option or program was renamed or "
                              "removed. Find Again lists the current uses."));
        return false;
    }
    if (mHostOrNull->OpenShaderUse(use) == false)
    {
        report(QStringLiteral("Cannot open %1. Find Again lists the current uses.")
                   .arg(DescribeRenderGraphShaderUse(use)));
        return false;
    }
    mStatus->clear();
    mStatus->hide();
    return true;
}

bool RenderGraphShaderUsagesWindow::ReturnToSource()
{
    if (mOrigin.isNull() == true)
    {
        report(QStringLiteral("The shader tab Used By ran from has closed. Open the shader again."));
        return false;
    }
    CodeNavigation& origin = *mOrigin;
    if (origin.RevealView() == false)
    {
        report(QStringLiteral("Cannot show the shader tab Used By ran from. Open the shader again."));
        return false;
    }
    CodeEditor& editor = origin.GetEditor();
    QTextCursor cursor(editor.document());
    // A replaced document (reload or package switch) no longer holds the anchored caret.
    if (mOriginCursor.document() == editor.document())
    {
        cursor.setPosition(mOriginCursor.position());
    }
    editor.setTextCursor(cursor);
    editor.ensureCursorVisible();
    editor.setFocus(Qt::OtherFocusReason);
    mStatus->clear();
    mStatus->hide();
    return true;
}

bool RenderGraphShaderUsagesWindow::FindAgain()
{
    if (mHostOrNull == nullptr || mHostLifetime.isNull() == true)
    {
        report(QStringLiteral("The render-graph package of this result has closed. Open it and run Used By again."));
        return false;
    }
    showUsages(mHostOrNull->FindShaderUsages(mUsages.Source));
    return true;
}

QString RenderGraphShaderUsagesWindow::GetSummary() const
{
    return mSummary->text();
}

QString RenderGraphShaderUsagesWindow::GetStatus() const
{
    return mStatus->text();
}

void RenderGraphShaderUsagesWindow::report(const QString& message)
{
    mStatus->setText(message);
    mStatus->show();
}

void RenderGraphShaderUsagesWindow::activateItem(const QTreeWidgetItem* item)
{
    const int32 index = item == nullptr ? NO_RESULT : item->data(0, RESULT_ROLE).toInt();
    if (index != NO_RESULT)
    {
        static_cast<void>(ActivateResult(index));
    }
}
} // namespace ludus::editor
