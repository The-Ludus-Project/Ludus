#include "internal/render_graph_pass_bindings.h"
#include "internal/render_graph_document.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>

namespace ludus::editor
{
namespace
{
constexpr foundation::int32 OUTPUT_ROLE = Qt::UserRole + 1;

QJsonObject FindPass(const RenderGraphDocument& document, const RenderGraphShaderTarget& target)
{
    QJsonObject graph;
    if (document.GetGraph(target.Graph, graph) == true)
    {
        for (const QJsonValueConstRef configuration : graph.value(QStringLiteral("configurations")).toArray())
        {
            if (configuration.toObject().value(QStringLiteral("id")) == target.Configuration)
            {
                for (const QJsonValueConstRef node : configuration.toObject().value(QStringLiteral("nodes")).toArray())
                {
                    if (node.toObject().value(QStringLiteral("id")) == target.Node)
                    {
                        return node.toObject();
                    }
                }
            }
        }
    }
    return {};
}

// The compiler capitalizes the input's first letter. A duplicated member must
// never link to whichever spelling happened to appear first.
QString FindMember(const QJsonArray& inputs, const QString& input, const QJsonArray& resources, const QString& program)
{
    if (input.isEmpty() == true)
    {
        return {};
    }
    const auto member = [](QString name) {
        if (name.isEmpty() == false)
        {
            name[0] = name.at(0).toUpper();
        }
        return name;
    };
    const QString name = member(input);
    for (const QJsonValueConstRef port : inputs)
    {
        const QString identity = port.toObject().value(QStringLiteral("id")).toString();
        if (identity != input && member(identity) == name)
        {
            return {};
        }
    }
    for (const QJsonValueConstRef resource : resources)
    {
        if (resource.toObject().value(QStringLiteral("program")) == program)
        {
            for (const QJsonValueConstRef field : resource.toObject().value(QStringLiteral("fields")).toArray())
            {
                if (field.toObject().value(QStringLiteral("name")) == name)
                {
                    return QStringLiteral("resources.%1 · ").arg(name);
                }
            }
        }
    }
    return {};
}
} // namespace

RenderGraphPassBindings::RenderGraphPassBindings(QWidget* parent)
    : QWidget(parent), mPorts(new QComboBox(this)), mDescription(new QLabel(this))
{
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    mDescription->setTextFormat(Qt::PlainText);
    mDescription->setWordWrap(true);
    mDescription->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(mDescription);
    QHBoxLayout* row = new QHBoxLayout;
    mPorts->setObjectName(QStringLiteral("shaderApiBindings"));
    mPorts->setAccessibleName(QStringLiteral("Draft pass bindings"));
    mPorts->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    row->addWidget(mPorts, 1);
    QPushButton* show = new QPushButton(QStringLiteral("Show Port"), this);
    show->setObjectName(QStringLiteral("shaderApiShowPort"));
    row->addWidget(show);
    layout->addLayout(row);
    connect(mPorts, &QComboBox::currentTextChanged, mPorts, &QWidget::setToolTip);
    connect(show, &QPushButton::clicked, this, [this]() {
        Q_EMIT PortRequested(mTarget,
                             mRevision,
                             mPorts->currentData().toString(),
                             mPorts->currentData(OUTPUT_ROLE).toBool());
    });
    hide();
}

void RenderGraphPassBindings::Refresh(const RenderGraphDocument& document,
                                      const RenderGraphShaderTarget& target,
                                      const QJsonArray& resources,
                                      bool hasCurrentContext)
{
    const QSignalBlocker blocker(mPorts);
    const QString previous = mTarget == target ? mPorts->currentData().toString() : QString{};
    const bool wasOutput = mPorts->currentData(OUTPUT_ROLE).toBool();
    mPorts->clear();
    mTarget = target;
    mRevision = document.GetRevision();
    QString reason;
    if ((target.Stage != QStringLiteral("compute") && target.Stage != QStringLiteral("ray_generation")) ||
        ResolveRenderGraphShaderTarget(document, target, reason) != RenderGraphShaderTargetState::Current)
    {
        hide();
        return;
    }
    const QJsonObject node = FindPass(document, target);
    const QJsonArray inputs = node.value(QStringLiteral("inputs")).toArray();
    const QJsonArray outputs = node.value(QStringLiteral("outputs")).toArray();
    for (const bool isOutput : {false, true})
    {
        for (const QJsonValueConstRef entry : isOutput == true ? outputs : inputs)
        {
            const QJsonObject port = entry.toObject();
            const QString identity = port.value(QStringLiteral("id")).toString();
            const QString input = isOutput == true ? port.value(QStringLiteral("target")).toString() : identity;
            const QString endpoint = target.Node + QLatin1Char('.') + identity;
            const QString label = FindMember(inputs, input, resources, target.Program) +
                                  (isOutput == true ? QStringLiteral("Output ") : QStringLiteral("Input ")) + endpoint +
                                  QStringLiteral(" · ") + port.value(QStringLiteral("type")).toString();
            mPorts->addItem(label, endpoint);
            mPorts->setItemData(mPorts->count() - 1, isOutput, OUTPUT_ROLE);
            mPorts->setItemData(mPorts->count() - 1, label, Qt::ToolTipRole);
        }
    }
    mDescription->setText(QStringLiteral("%1 · %2 · draft r%3%4")
                              .arg(DescribeRenderGraphShaderTargetInstance(target), target.Program)
                              .arg(mRevision)
                              .arg(hasCurrentContext == true ? QString() : QStringLiteral(" · analysis not current")));
    mDescription->setToolTip(target.Graph + QLatin1Char('#') + target.Configuration);
    static_cast<void>(Select(previous, wasOutput));
    mPorts->setToolTip(mPorts->currentText());
    setVisible(mPorts->count() > 0);
}

bool RenderGraphPassBindings::Select(const QString& endpoint, bool isOutput)
{
    for (foundation::int32 index = 0; index < mPorts->count(); ++index)
    {
        if (mPorts->itemData(index).toString() == endpoint && mPorts->itemData(index, OUTPUT_ROLE).toBool() == isOutput)
        {
            mPorts->setCurrentIndex(index);
            return true;
        }
    }
    return false;
}

void RenderGraphPassBindings::ShowProblem(const QString& reason)
{
    mDescription->setText(reason);
}
} // namespace ludus::editor
