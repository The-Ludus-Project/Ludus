#include "internal/render_graph_stage_bar.h"

#include "design_tokens.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QToolButton>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
/// Widest the failure message grows before it wraps, in device-independent pixels.
constexpr foundation::int32 MESSAGE_MAXIMUM_WIDTH = 360;
} // namespace

QString DescribeRenderGraphStageAction(const RenderGraphNodeStage& stage)
{
    if (stage.Problem.isEmpty() == false)
    {
        return QStringLiteral("%1 cannot open: %2").arg(stage.Label, stage.Problem);
    }
    QString text = QStringLiteral("Open %1: %2 › %3\nProgram %4 in %5")
                       .arg(stage.Label,
                            stage.Source,
                            stage.Function.isEmpty() == true ? QStringLiteral("(no entry)") : stage.Function,
                            stage.Program,
                            stage.Manifest);
    if (stage.Variant.isEmpty() == false)
    {
        text += QStringLiteral(" · %1").arg(stage.Variant);
    }
    return text;
}

RenderGraphStageBar::RenderGraphStageBar(QWidget* parentOrNull)
    : QFrame(parentOrNull), mButtons(new QHBoxLayout), mMessage(new QLabel(this))
{
    setObjectName(QStringLiteral("renderGraphStageBar"));
    setAccessibleName(QStringLiteral("Shader stages"));
    setFrameShape(QFrame::StyledPanel);
    setAutoFillBackground(true);
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL,
                               design::SPACING_SMALL);
    layout->setSpacing(design::SPACING_SMALL);
    mButtons->setContentsMargins(0, 0, 0, 0);
    mButtons->setSpacing(design::SPACING_SMALL);
    layout->addLayout(mButtons);
    mMessage->setObjectName(QStringLiteral("renderGraphStageBarMessage"));
    mMessage->setWordWrap(true);
    mMessage->setTextFormat(Qt::PlainText);
    mMessage->setTextInteractionFlags(Qt::TextSelectableByMouse);
    mMessage->setMaximumWidth(MESSAGE_MAXIMUM_WIDTH);
    mMessage->hide();
    layout->addWidget(mMessage);
    hide();
}

void RenderGraphStageBar::SetStages(const QString& node, const QList<RenderGraphNodeStage>& stages)
{
    if (node == mNode && stages == mStages)
    {
        return;
    }
    mNode = node;
    mStages = stages;
    while (QLayoutItem* item = mButtons->takeAt(0))
    {
        delete item->widget();
        delete item;
    }
    mMessage->clear();
    mMessage->hide();
    for (const RenderGraphNodeStage& stage : stages)
    {
        QToolButton* button = new QToolButton(this);
        button->setObjectName(QStringLiteral("renderGraphStageAction:") + stage.Slot);
        button->setText(stage.Problem.isEmpty() == true ? stage.Label : stage.Label + QStringLiteral(" (!)"));
        button->setToolTip(DescribeRenderGraphStageAction(stage));
        button->setAccessibleName(button->toolTip().section(QLatin1Char('\n'), 0, 0));
        button->setFocusPolicy(Qt::StrongFocus);
        button->setAutoRaise(true);
        const QString slot = stage.Slot;
        connect(button, &QToolButton::clicked, this, [this, slot]() { Q_EMIT StageRequested(mNode, slot); });
        mButtons->addWidget(button);
    }
    adjustSize();
}

void RenderGraphStageBar::ShowMessage(const QString& message)
{
    mMessage->setText(message);
    mMessage->setVisible(message.isEmpty() == false);
    adjustSize();
}

QString RenderGraphStageBar::GetMessage() const
{
    return mMessage->text();
}
} // namespace ludus::editor
